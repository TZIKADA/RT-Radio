// Keep class and struct definitions before the free-function sections below
// so Arduino's generated prototypes can use their types.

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
#include <array>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <optional>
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
// INTERFACE_HARDWARE_CONFIGS; everything else sizes itself from it.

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
constexpr std::array<InterfaceHardwareConfig, 2> INTERFACE_HARDWARE_CONFIGS{ {
  { "radio_a", 21, 22, 25, 26, 57600 },
  { "radio_b", 27, 32, 33, 35, 57600 },
} };
constexpr std::size_t INTERFACE_COUNT = INTERFACE_HARDWARE_CONFIGS.size();

using InterfaceSoftwareConfig = ConfigLoRa_t;

// Software config shared globally by every interface. The frequency is not set
// here: it comes from each Interface's runtime override.
// NOTE: radio parameters are placeholders; adjust them to your region and
// regulations.
constexpr InterfaceSoftwareConfig SHARED_INTERFACE_SOFTWARE_CONFIG = {
  .bandwidth = 125000,
  .spreadingFactor = 7,
  .codingRate = 5,
  .syncWord = RADIOLIB_LORA_SYNC_WORD_PRIVATE,
  .power = 14,
  .preambleLength = 8,
};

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
// Users store immutable indices into the global devices table.
enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class Device {
public:
  Device(long long id, Protocol protocol, std::string name = {})
    : id_(id), name_(std::move(name)), protocol_(protocol) {}

  long long id() const {
    return id_;
  }

  const std::string &name() const {
    return name_;
  }

  Protocol protocol() const {
    return protocol_;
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
  const long long id_;
  const std::string name_;
  const Protocol protocol_;
  Timer timer_{};
  Status status_{};
};

namespace data {
extern std::vector<Device> devices;
}  // namespace data

class User {
public:
  explicit User(long long id, std::string name = {},
                std::vector<std::size_t> device_indices = {})
    : id_(id),
      name_(std::move(name)),
      device_indices_(std::move(device_indices)),
      shared_protocol_(find_shared_protocol()) {}

  long long id() const {
    return id_;
  }

  const std::string &name() const {
    return name_;
  }

  const std::optional<Protocol> &shared_protocol() const {
    return shared_protocol_;
  }

  std::size_t device_count() const {
    return device_indices_.size();
  }

  Device &device_at(std::size_t index) {
    return data::devices[device_indices_[index]];
  }
  const Device &device_at(std::size_t index) const {
    return data::devices[device_indices_[index]];
  }

  Timer &timer() {
    return timer_;
  }
  const Timer &timer() const {
    return timer_;
  }

  Health devices_health() const {
    if (device_indices_.empty()) {
      return Health::Up;
    }
    for (std::size_t i = 0; i < device_indices_.size(); ++i) {
      if (device_at(i).status().health() == Health::Up) {
        return Health::Up;
      }
    }
    return Health::Down;
  }

private:
  std::optional<Protocol> find_shared_protocol() const {
    if (device_count() == 0) {
      return std::nullopt;
    }

    const Protocol first = device_at(0).protocol();
    for (std::size_t i = 1; i < device_count(); ++i) {
      if (device_at(i).protocol() != first) {
        return std::nullopt;
      }
    }
    return first;
  }

  const long long id_;
  const std::string name_;
  const std::vector<std::size_t> device_indices_;
  const std::optional<Protocol> shared_protocol_;
  Timer timer_{};
};

namespace data {
extern std::vector<User> users;
}  // namespace data

// ----------------------------------------------------------------------------
// Part D: LoRa radio
// ----------------------------------------------------------------------------

// =========
// Interface
// =========
class Interface {
public:
  struct SoftwareOverride {
    uint32_t frequency_hz = 0;

    void apply_to(InterfaceSoftwareConfig &config) const {
      config.frequency = frequency_hz;
    }
  };

  explicit Interface(const InterfaceHardwareConfig &hardware_config)
    : hardware_config_(hardware_config) {}

  const InterfaceHardwareConfig &hardware_config() const {
    return hardware_config_;
  }

  void set_users(std::vector<std::size_t> user_indices) {
    users_ = std::move(user_indices);
  }

  std::size_t user_count() const {
    return users_.size();
  }

  User &user_at(std::size_t index) {
    return data::users[users_[index]];
  }
  const User &user_at(std::size_t index) const {
    return data::users[users_[index]];
  }

  SoftwareOverride &software_override() {
    return software_override_;
  }
  const SoftwareOverride &software_override() const {
    return software_override_;
  }

  InterfaceSoftwareConfig software_config() const {
    InterfaceSoftwareConfig config = SHARED_INTERFACE_SOFTWARE_CONFIG;
    software_override_.apply_to(config);
    return config;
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
  std::vector<std::size_t> users_{};
  SoftwareOverride software_override_{};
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

namespace data {
template<std::size_t... Indices>
std::array<Interface, sizeof...(Indices)> make_interfaces(
  std::index_sequence<Indices...>) {
  return { { Interface(INTERFACE_HARDWARE_CONFIGS[Indices])... } };
}

std::array<Interface, INTERFACE_COUNT> interfaces =
  make_interfaces(std::make_index_sequence<INTERFACE_COUNT>{});
// User device indices refer to this shared device table.
std::vector<Device> devices;
std::vector<User> users;
}  // namespace data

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

// One request: PostgREST embeds each user's devices in the same row. This needs
// a foreign key from devices.owner_id to users.uuid.
bool load_from_supabase() {
  JsonDocument response;
  if (!supabase_get_json(
        "users",
        "select=id,name,devices(id,protocol,name)&active=eq.true&order=id&devices.order=id",
        response)) {
    return false;
  }

  std::vector<Device> fresh_devices;
  std::vector<long long> fresh_user_ids;
  std::vector<std::string> fresh_user_names;
  std::vector<std::vector<std::size_t>> fresh_user_device_indices;
  fresh_user_ids.reserve(response.as<JsonArray>().size());
  fresh_user_names.reserve(response.as<JsonArray>().size());
  fresh_user_device_indices.reserve(response.as<JsonArray>().size());

  for (JsonObject row : response.as<JsonArray>()) {
    const long long user_id = row["id"] | 0LL;
    if (user_id == 0) {
      Log::warn("Skipping user with invalid id");
      continue;
    }

    std::vector<std::size_t> device_indices;
    for (JsonObject device_row : row["devices"].as<JsonArray>()) {
      const long long device_id = device_row["id"] | 0LL;
      if (device_id == 0) {
        Log::warn("Skipping device with invalid id");
        continue;
      }

      Protocol protocol;
      if (!parse_protocol(device_row["protocol"] | "", protocol)) {
        const char *device_name = device_row["name"] | "";
        Log::warn("Skipping device '%s' of user %lld: unknown protocol",
                  device_name, user_id);
        continue;
      }

      device_indices.push_back(fresh_devices.size());
      fresh_devices.emplace_back(
        device_id, protocol, std::string(device_row["name"] | ""));
    }

    fresh_user_ids.push_back(user_id);
    fresh_user_names.emplace_back(row["name"] | "");
    fresh_user_device_indices.push_back(std::move(device_indices));
  }

  const std::size_t device_count = fresh_devices.size();
  data::devices = std::move(fresh_devices);

  std::vector<User> fresh_users;
  fresh_users.reserve(fresh_user_ids.size());
  for (std::size_t i = 0; i < fresh_user_ids.size(); ++i) {
    fresh_users.emplace_back(
      fresh_user_ids[i], std::move(fresh_user_names[i]),
      std::move(fresh_user_device_indices[i]));
  }

  Log::info("Fetched %u active users with %u devices",
            (unsigned)fresh_users.size(), (unsigned)device_count);
  data::users = std::move(fresh_users);

  for (const User &user : data::users) {
    Log::info("User %lld (%s): %u device(s)",
              user.id(), user.name().c_str(),
              (unsigned)user.device_count());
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

  Log::info("Configured %u LoRa interface(s)", (unsigned)INTERFACE_COUNT);
  // TODO: initialise each radio using its hardware_config() and software_config().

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