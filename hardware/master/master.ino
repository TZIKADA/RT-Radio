// ===========
// File layout
// ===========
//   Part A  Setup
//             1. Imports
//             2. Configuration         all tunable constants
//   Part B  Core utilities
//             3. Logging               Log
//             4. Timing                Timer
//             5. Health tracking       Health, Status
//   Part C  Data model
//             6. Users and devices     Protocol, Device, User
//   Part D  LoRa radio
//             7. Interface             Interface
//             8. Messages              MessageType, WakeupTarget, Message
//   Part E  Runtime state
//             9. Global state
//            10. Initialization        init_interfaces
//   Part F  Backend (Supabase)
//            11. Supabase access       supabase_get_json
//            12. Data loading          parse_protocol, fetch_users,
//                                      fetch_devices, load_from_supabase
//   Part G  Execution
//            13. Tasks                 communication_task, data_control_task,
//                                      start_tasks
//            14. Arduino entry points  setup, loop
//
// NOTE: every class/struct is defined before the free-function sections below.
// The Arduino preprocessor inserts auto-generated function prototypes before
// the first function (init_interfaces), so a type defined after it can't be
// used in a signature. Keep all types in Parts A to D, above it.

// ----------------------------------------------------------------------------
// Part A: Setup
// ----------------------------------------------------------------------------

// =======
// Imports
// =======
#include <ArduinoJson.h>  // ArduinoJson 7
#include <HTTPClient.h>
#include <RadioLib.h>  // RadioLib >= 7.7.0 (ConfigLoRa_t)
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

// =============
// Configuration
// =============
// --- Serial ---
constexpr unsigned long SERIAL_BAUD = 115200;

// --- Logging ---
enum class LogLevel {
  Info,
  Warn,
  Error,
};
constexpr LogLevel LOG_LEVEL = LogLevel::Info;
constexpr std::size_t LOG_BUFFER_SIZE = 256;  // longer messages are truncated

// --- Wi-Fi ---
constexpr const char *WIFI_SSID = "";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;

// --- Supabase ---
constexpr const char *SUPABASE_URL = "";      // e.g. https://xxxx.supabase.co (no trailing slash)
constexpr const char *SUPABASE_API_KEY = "";  // publishable key (or legacy anon key)
// Optional user JWT, used when requests should run as an authenticated user.
// Leave empty to use the API key's anonymous access role.
constexpr const char *SUPABASE_AUTH_TOKEN = "";

// --- TLS / HTTP ---
constexpr unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;

// --- LoRa interfaces ---
// Every interface handles every protocol. Add, remove or edit entries in
// INTERFACE_HARDWARE_CONFIGS and INTERFACE_SOFTWARE_CONFIGS (same order, same length);
// everything else sizes itself from them.

// Constant physical connections, manually configured, never fetched from the
// database and never changed at runtime.
struct InterfaceHardwareConfig {
  const char *name;
  int pin_cs;
  int pin_irq;
  int pin_rst;
  int pin_busy;
  int baud;
};

// NOTE: pin numbers are placeholders; adjust them to your wiring.
constexpr InterfaceHardwareConfig INTERFACE_HARDWARE_CONFIGS[] = {
  { "radio_a", 21, 22, 25, 26, 57600 },
  { "radio_b", 27, 32, 33, 35, 57600 },
};
constexpr std::size_t INTERFACE_COUNT =
  sizeof(INTERFACE_HARDWARE_CONFIGS) / sizeof(INTERFACE_HARDWARE_CONFIGS[0]);

using InterfaceSoftwareConfig = ConfigLoRa_t;

// Default software config, copied into every Interface when it is created. The
// frequency is not set here: it comes from the override (see below).
// Fields (in ConfigLoRa_t member order): freq MHz, bandwidth kHz, SF, coding
// rate (5 = 4/5), sync word, power dBm, preamble symbols.
// NOTE: radio parameters are placeholders; adjust them to your region and
// regulations.
constexpr InterfaceSoftwareConfig SHARED_INTERFACE_SOFTWARE_CONFIG = {
  0.0f, 125.0f, 7, 5, RADIOLIB_LORA_SYNC_WORD_PRIVATE, 14, 8
};

// Runtime mask applied on top of an Interface's software config whenever it is
// read. Every field is zero when unset, which leaves the config's own value
// untouched. (ConfigLoRa_t can't serve as the mask: its defaults are non-zero
// and 0 is a valid power.) To make another setting overridable, add a field
// here and apply it in apply_to().
struct InterfaceSoftwareOverride {
  float frequency_mhz = 0.0f;  // RadioLib's ConfigLoRa_t frequency is in MHz

  void apply_to(InterfaceSoftwareConfig &config) const {
    if (frequency_mhz != 0.0f) {
      config.frequency = frequency_mhz;
    }
  }
};

// Default overrides, copied into every Interface when it is created, one entry
// per interface in the same order as INTERFACE_HARDWARE_CONFIGS.
constexpr InterfaceSoftwareOverride INTERFACE_SOFTWARE_CONFIGS[] = {
  {},
  {},
};
static_assert(sizeof(INTERFACE_SOFTWARE_CONFIGS) / sizeof(INTERFACE_SOFTWARE_CONFIGS[0])
                == INTERFACE_COUNT,
              "INTERFACE_SOFTWARE_CONFIGS must have one entry per INTERFACE_HARDWARE_CONFIGS entry");

// --- Messaging ---
constexpr std::chrono::milliseconds MSG_TIMEOUT{ 5000 };

// --- Health tracking ---
constexpr unsigned int MAX_FAILED_COUNT = 3;                      // consecutive failures before Down
constexpr std::chrono::milliseconds DOWN_RETRY_TIMEOUT{ 60000 };  // wait before re-probing a Down device

// --- Tasks ---
// tskNO_AFFINITY lets the scheduler pick a core (also works on single-core chips).
constexpr unsigned int COMM_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t COMM_TASK_PRIORITY = 2;
constexpr BaseType_t COMM_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int COMM_LOOP_DELAY_MS = 10;

constexpr unsigned int DATA_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t DATA_TASK_PRIORITY = 1;
constexpr BaseType_t DATA_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int DATA_LOOP_DELAY_MS = 10;

// ----------------------------------------------------------------------------
// Part B: Core utilities
// ----------------------------------------------------------------------------

// =======
// Logging
// =======
class Log {
public:
  static void info(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    write(LogLevel::Info, "INFO", fmt, args);
    va_end(args);
  }

  static void warn(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    write(LogLevel::Warn, "WARN", fmt, args);
    va_end(args);
  }

  static void error(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    write(LogLevel::Error, "ERROR", fmt, args);
    va_end(args);
  }

private:
  static void write(LogLevel level, const char *tag, const char *fmt,
                    va_list args) {
    if (level < LOG_LEVEL) {
      return;
    }
    char buf[LOG_BUFFER_SIZE];
    vsnprintf(buf, sizeof(buf), fmt, args);
    Serial.printf("[%s] %s\n", tag, buf);
  }
};

// ======
// Timing
// ======
// Uses the monotonic clock (immune to Wi-Fi/NTP clock jumps) and whole
// milliseconds, which is ample resolution for LoRa air times.
class Timer {
public:
  void start() {
    start_time_ = std::chrono::steady_clock::now();
  }

  std::chrono::milliseconds duration() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start_time_);
  }

private:
  std::chrono::steady_clock::time_point start_time_{};
};

// ===============
// Health tracking
// ===============
enum class Health {
  Up,
  Down,
};

class Status {
public:
  void failed() {
    ++failed_count_;
  }

  void success() {
    failed_count_ = 0;
  }

  unsigned int failed_count() const {
    return failed_count_;
  }

  Health health() const {
    return failed_count_ < MAX_FAILED_COUNT ? Health::Up : Health::Down;
  }

private:
  unsigned int failed_count_ = 0;
};

// ----------------------------------------------------------------------------
// Part C: Data model
// ----------------------------------------------------------------------------

// =================
// Users and devices
// =================
// Users and devices keep their API IDs; vector indices are local lookup
// shortcuts only.
enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class Device {
public:
  long long id() const {
    return id_;
  }
  void set_id(long long id) {
    id_ = id;
  }

  const std::string &name() const {
    return name_;
  }
  void set_name(std::string name) {
    name_ = std::move(name);
  }

  Protocol protocol() const {
    return protocol_;
  }
  void set_protocol(Protocol protocol) {
    protocol_ = protocol;
  }

  Timer &timer() {
    return timer_;
  }
  const Timer &timer() const {
    return timer_;
  }

  Status &status() {
    return status_;
  }
  const Status &status() const {
    return status_;
  }

private:
  long long id_{};
  std::string name_{};
  Protocol protocol_{};
  Timer timer_{};
  Status status_{};
};

class User {
public:
  long long id() const {
    return id_;
  }
  void set_id(long long id) {
    id_ = id;
  }

  const std::string &name() const {
    return name_;
  }
  void set_name(std::string name) {
    name_ = std::move(name);
  }

  const std::vector<Device> &devices() const {
    return devices_;
  }
  std::vector<Device> &devices() {
    return devices_;
  }

  Timer &timer() {
    return timer_;
  }
  const Timer &timer() const {
    return timer_;
  }

  // Summary derived from the user's devices, not stored: Down if every device
  // is Down, otherwise Up (also Up when the user has no devices).
  Health devices_health() const {
    if (devices_.empty()) {
      return Health::Up;
    }
    for (const Device &device : devices_) {
      if (device.status().health() == Health::Up) {
        return Health::Up;
      }
    }
    return Health::Down;
  }

private:
  long long id_{};
  std::string name_{};
  std::vector<Device> devices_{};
  Timer timer_{};
};

// ----------------------------------------------------------------------------
// Part D: LoRa radio
// ----------------------------------------------------------------------------

// =========
// Interface
// =========
class Interface {
public:
  explicit Interface(std::size_t index)
    : hardware_config_(INTERFACE_HARDWARE_CONFIGS[index]),
      software_config_(SHARED_INTERFACE_SOFTWARE_CONFIG),
      software_override_(INTERFACE_SOFTWARE_CONFIGS[index]) {}

  const InterfaceHardwareConfig &hardware_config() const {
    return hardware_config_;
  }

  InterfaceSoftwareOverride &software_override() {
    return software_override_;
  }
  const InterfaceSoftwareOverride &software_override() const {
    return software_override_;
  }

  // The software config with the current override applied.
  InterfaceSoftwareConfig software_config() const {
    InterfaceSoftwareConfig config = software_config_;
    software_override_.apply_to(config);
    return config;
  }

  // Indices into the global `users` vector; assigned at runtime, not config.
  const std::vector<std::size_t> &assigned_users() const {
    return assigned_users_;
  }
  std::vector<std::size_t> &assigned_users() {
    return assigned_users_;
  }

  // Summary derived from the assigned users, not stored: Down if every
  // assigned user is Down, otherwise Up (also Up with no assigned users).
  Health users_health(const std::vector<User> &all_users) const {
    if (assigned_users_.empty()) {
      return Health::Up;
    }
    for (std::size_t user_index : assigned_users_) {
      if (all_users[user_index].devices_health() == Health::Up) {
        return Health::Up;
      }
    }
    return Health::Down;
  }

  Timer &timer() {
    return timer_;
  }
  const Timer &timer() const {
    return timer_;
  }

  Status &status() {
    return status_;
  }
  const Status &status() const {
    return status_;
  }

  // Returns true (and logs a warning) if the current message has been in
  // flight longer than MSG_TIMEOUT. Stateless: logs on every call while over.
  bool message_timed_out() const {
    const auto elapsed = timer_.duration();
    if (elapsed <= MSG_TIMEOUT) {
      return false;
    }
    Log::warn("%s: message timed out (%ld ms elapsed, limit %ld ms)",
              hardware_config().name, (long)elapsed.count(), (long)MSG_TIMEOUT.count());
    return true;
  }

private:
  const InterfaceHardwareConfig hardware_config_;
  const InterfaceSoftwareConfig software_config_;
  InterfaceSoftwareOverride software_override_;
  std::vector<std::size_t> assigned_users_{};
  Timer timer_{};
  Status status_{};
};

// ========
// Messages
// ========
enum class MessageType : unsigned char {
  News = 0x01,
  Wakeup = 0x02,
};

enum class WakeupTarget : unsigned char {
  User = 0x01,
  Devices = 0x02,
};

class Message {
public:
  // Native C++ types are used in memory. The radio payload keeps its explicit
  // byte layout so independently built devices agree on the message format.
  // News layout:
  //   [type: 1 byte][frequency Hz: 4 bytes][monitor ID: 8 bytes][device IDs: 8 bytes each]
  // The monitor is always the stable first participant. The final listed
  // device returns to the monitor; the monitor is not repeated in the list.
  // The same bytes can be sent on either the global or local News channel.
  bool compose_news(
    unsigned int frequency_hz, long long monitor_device_id,
    const std::vector<long long> &ordered_device_ids) {
    payload_.clear();
    if (frequency_hz == 0 || monitor_device_id == 0 || !valid_device_ids(ordered_device_ids, monitor_device_id)) {
      return false;
    }

    payload_.reserve(1 + 4 + 8 * (1 + ordered_device_ids.size()));
    payload_.push_back(static_cast<unsigned char>(MessageType::News));
    append_u32_be(payload_, frequency_hz);
    append_i64_be(payload_, monitor_device_id);
    for (long long device_id : ordered_device_ids) {
      append_i64_be(payload_, device_id);
    }
    return true;
  }

  // User-wide Wakeup layout:
  //   [type: 1 byte][scope: 1 byte][user ID: 8 bytes]
  bool compose_user_wakeup(long long user_id) {
    payload_.clear();
    if (user_id == 0) {
      return false;
    }

    payload_.reserve(2 + 8);
    payload_.push_back(static_cast<unsigned char>(MessageType::Wakeup));
    payload_.push_back(static_cast<unsigned char>(WakeupTarget::User));
    append_i64_be(payload_, user_id);
    return true;
  }

  // Device-targeted Wakeup layout:
  //   [type: 1 byte][scope: 1 byte][device IDs: 8 bytes each]
  // The payload length determines the number of IDs; no count field is needed.
  bool compose_device_wakeup(
    const std::vector<long long> &device_ids) {
    payload_.clear();
    if (device_ids.empty() || !valid_device_ids(device_ids, 0)) {
      return false;
    }

    payload_.reserve(2 + 8 * device_ids.size());
    payload_.push_back(static_cast<unsigned char>(MessageType::Wakeup));
    payload_.push_back(static_cast<unsigned char>(WakeupTarget::Devices));
    for (long long device_id : device_ids) {
      append_i64_be(payload_, device_id);
    }
    return true;
  }

  const std::vector<unsigned char> &payload() const {
    return payload_;
  }

  void clear() {
    payload_.clear();
  }

private:
  static void append_u32_be(std::vector<unsigned char> &out,
                            unsigned int value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      out.push_back(static_cast<unsigned char>(value >> shift));
    }
  }

  static void append_i64_be(std::vector<unsigned char> &out,
                            long long value) {
    // Convert to unsigned to emit the signed value's 64-bit two's-complement
    // representation without shifting a negative signed integer.
    const unsigned long long bits = static_cast<unsigned long long>(value);
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<unsigned char>(bits >> shift));
    }
  }

  static bool valid_device_ids(
    const std::vector<long long> &device_ids,
    long long excluded_id) {
    for (std::size_t i = 0; i < device_ids.size(); ++i) {
      const long long id = device_ids[i];
      if (id == 0 || id == excluded_id || std::find(device_ids.begin(), device_ids.begin() + i, id) != device_ids.begin() + i) {
        return false;
      }
    }
    return true;
  }

  std::vector<unsigned char> payload_{};
};

// ----------------------------------------------------------------------------
// Part E: Runtime state
// ----------------------------------------------------------------------------

// ============
// Global state
// ============
WiFiClientSecure ssl_client;
std::vector<Interface> interfaces;
std::vector<User> users;

// ==============
// Initialization
// ==============
void init_interfaces() {
  interfaces.reserve(INTERFACE_COUNT);
  for (std::size_t i = 0; i < INTERFACE_COUNT; ++i) {
    interfaces.emplace_back(i);
  }
}

// ----------------------------------------------------------------------------
// Part F: Backend (Supabase)
// ----------------------------------------------------------------------------

// ===============
// Supabase access
// ===============
bool supabase_get_json(const char *table, const String &query,
                       JsonDocument &response) {
  const String endpoint =
    String(SUPABASE_URL) + "/rest/v1/" + table + "?" + query;

  HTTPClient http;
  http.useHTTP10(true);  // allows ArduinoJson to read the response stream directly
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(ssl_client, endpoint)) {
    Log::error("Supabase: could not open %s", endpoint.c_str());
    return false;
  }

  http.addHeader("apikey", SUPABASE_API_KEY);
  if (SUPABASE_AUTH_TOKEN[0] != '\0') {
    http.addHeader("Authorization", String("Bearer ") + SUPABASE_AUTH_TOKEN);
  }
  http.addHeader("Accept", "application/json");

  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    const String error_body = http.getString();
    Log::error("Supabase GET %s failed (%d): %s",
               table, status, error_body.c_str());
    http.end();
    return false;
  }

  const DeserializationError error =
    deserializeJson(response, http.getStream());
  http.end();
  if (error) {
    Log::error("Supabase returned invalid JSON for %s: %s",
               table, error.c_str());
    return false;
  }
  if (!response.is<JsonArray>()) {
    Log::error("Supabase response for %s was not a JSON array", table);
    return false;
  }
  return true;
}

// ============
// Data loading
// ============
static bool parse_protocol(const char *raw, Protocol &out) {
  std::string s(raw);
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) {
                   return std::tolower(c);
                 });
  if (s == "mistry") {
    out = Protocol::Mistry;
  } else if (s == "radiohead") {
    out = Protocol::RadioHead;
  } else if (s == "radiolib") {
    out = Protocol::RadioLib;
  } else {
    return false;
  }
  return true;
}

// UUID links the public users/devices rows through auth.users.id.
bool fetch_users(std::vector<User> &out,
                 std::map<std::string, std::size_t> &uuid_to_index) {
  out.clear();
  uuid_to_index.clear();

  JsonDocument response;
  if (!supabase_get_json(
        "users", "select=id,uuid,name&active=eq.true&order=id", response)) {
    return false;
  }

  for (JsonObject row : response.as<JsonArray>()) {
    const long long user_id = row["id"] | 0LL;
    if (user_id == 0) {
      Log::warn("Skipping user with invalid id");
      continue;
    }

    const char *uuid = row["uuid"] | "";
    if (uuid[0] == '\0') {
      Log::warn("Skipping user %lld with missing uuid", user_id);
      continue;
    }

    User user;
    user.set_id(user_id);
    user.set_name(row["name"] | "");
    uuid_to_index[uuid] = out.size();
    out.push_back(std::move(user));
  }

  Log::info("Fetched %u active users", (unsigned)out.size());
  return true;
}

bool fetch_devices(std::vector<User> &loaded_users,
                   const std::map<std::string, std::size_t> &uuid_to_index) {
  if (uuid_to_index.empty()) {
    Log::info("No active users; skipping device fetch");
    return true;
  }

  // UUIDs come from the database (hex digits and hyphens only), so they are
  // safe to put in the query unescaped.
  String query = "select=id,owner_id,protocol,name&owner_id=in.(";
  bool first = true;
  for (const auto &entry : uuid_to_index) {
    if (!first) {
      query += ",";
    }
    query += entry.first.c_str();
    first = false;
  }
  query += ")&order=id";

  JsonDocument response;
  if (!supabase_get_json("devices", query, response)) {
    return false;
  }

  std::size_t count = 0;
  for (JsonObject row : response.as<JsonArray>()) {
    const char *owner_uuid = row["owner_id"] | "";
    const auto owner_it = uuid_to_index.find(owner_uuid);
    if (owner_it == uuid_to_index.end()) {
      continue;
    }
    User &owner = loaded_users[owner_it->second];

    const long long device_id = row["id"] | 0LL;
    if (device_id == 0) {
      Log::warn("Skipping device with invalid id");
      continue;
    }

    Protocol protocol;
    if (!parse_protocol(row["protocol"] | "", protocol)) {
      const char *device_name = row["name"] | "";
      Log::warn("Skipping device '%s' of user %lld: unknown protocol",
                device_name, owner.id());
      continue;
    }

    Device device;
    device.set_id(device_id);
    device.set_name(row["name"] | "");
    device.set_protocol(protocol);
    owner.devices().push_back(std::move(device));
    ++count;
  }

  Log::info("Fetched %u devices for active users", (unsigned)count);
  return true;
}

bool load_from_supabase() {
  std::vector<User> fresh;
  std::map<std::string, std::size_t> uuid_to_index;

  if (!fetch_users(fresh, uuid_to_index)) {
    return false;
  }
  if (!fetch_devices(fresh, uuid_to_index)) {
    return false;
  }

  users = std::move(fresh);

  for (std::size_t i = 0; i < users.size(); ++i) {
    Log::info("User %lld (%s): %u device(s)",
              users[i].id(),
              users[i].name().c_str(), (unsigned)users[i].devices().size());
  }
  return true;
}

// ----------------------------------------------------------------------------
// Part G: Execution
// ----------------------------------------------------------------------------

// =====
// Tasks
// =====
void communication_task(void *) {
  for (;;) {
    // TODO: state logging, LoRa activation.
    vTaskDelay(pdMS_TO_TICKS(COMM_LOOP_DELAY_MS));
  }
}

void data_control_task(void *) {
  for (;;) {
    // TODO: load balancing, queuing, device settings.
    vTaskDelay(pdMS_TO_TICKS(DATA_LOOP_DELAY_MS));
  }
}

void start_tasks() {
  if (xTaskCreatePinnedToCore(communication_task, "communication",
                              COMM_TASK_STACK_BYTES, nullptr,
                              COMM_TASK_PRIORITY, nullptr,
                              COMM_TASK_CORE)
      != pdPASS) {
    Log::error("Failed to start communication task");
  }
  if (xTaskCreatePinnedToCore(data_control_task, "data_control",
                              DATA_TASK_STACK_BYTES, nullptr,
                              DATA_TASK_PRIORITY, nullptr,
                              DATA_TASK_CORE)
      != pdPASS) {
    Log::error("Failed to start data control task");
  }
}

// ====================
// Arduino entry points
// ====================
void setup() {
  Serial.begin(SERIAL_BAUD);

  init_interfaces();
  Log::info("Configured %u LoRa interface(s)", (unsigned)INTERFACE_COUNT);
  // TODO: initialise each radio here using interfaces[i].hardware_config() pins and
  // interfaces[i].software_config() parameters.

  Log::info("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_POLL_MS);
  }
  Log::info("Wi-Fi connected");

  ssl_client.setInsecure();
  ssl_client.setTimeout(HTTP_TIMEOUT_MS);
  ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  if (!load_from_supabase()) {
    Log::error("Failed to load users/devices from Supabase");
  }

  start_tasks();
}

// All work happens in the tasks; remove the Arduino loop task.
void loop() {
  vTaskDelete(nullptr);
}