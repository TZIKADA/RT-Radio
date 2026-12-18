// Keep all types before the free-function sections: Arduino generates
// prototypes before compiling the sketch.

// ----------------------------------------------------------------------------
// A. Platform and configuration
// ----------------------------------------------------------------------------

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr unsigned long SERIAL_BAUD = 115200;

constexpr const char *WIFI_SSID = "";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;

constexpr const char *SUPABASE_URL = "";
constexpr const char *SUPABASE_API_KEY = "";
constexpr const char *SUPABASE_AUTH_TOKEN = "";

constexpr unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;

struct InterfaceHardwareConfig {
  const char *name;
  int pin_cs;
  int pin_dio0;
  int pin_rst;
  int pin_dio1;
};

constexpr InterfaceHardwareConfig INTERFACE_HARDWARE_CONFIGS[] = {
  { "radio_a", 21, 22, 25, 26 },
  { "radio_b", 27, 32, 33, 35 },
};
constexpr std::size_t INTERFACE_COUNT = std::size(INTERFACE_HARDWARE_CONFIGS);

using InterfaceSoftwareConfig = ConfigLoRa_t;

constexpr InterfaceSoftwareConfig SHARED_INTERFACE_SOFTWARE_CONFIG = {
  .bandwidth = 125000,
  .spreadingFactor = 7,
  .codingRate = 5,
  .syncWord = RADIOLIB_LORA_SYNC_WORD_PRIVATE,
  .power = 14,
  .preambleLength = 8,
};

constexpr std::chrono::milliseconds MESSAGE_TIMEOUT{ 5000 };
constexpr unsigned int LOAD_SMOOTHING_FACTOR = 10;
constexpr unsigned int MAX_FAILED_COUNT = 3;

constexpr unsigned int COMMUNICATION_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t COMMUNICATION_TASK_PRIORITY = 2;
constexpr BaseType_t COMMUNICATION_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int COMMUNICATION_LOOP_DELAY_MS = 10;

constexpr unsigned int DATA_CONTROL_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t DATA_CONTROL_TASK_PRIORITY = 1;
constexpr BaseType_t DATA_CONTROL_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int DATA_CONTROL_LOOP_DELAY_MS = 10;

// ----------------------------------------------------------------------------
// B. Core services
// ----------------------------------------------------------------------------

enum class LogLevel {
  Info,
  Warn,
  Error,
};
constexpr LogLevel LOG_LEVEL = LogLevel::Info;
constexpr std::size_t LOG_BUFFER_SIZE = 256;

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
    char buffer[LOG_BUFFER_SIZE];
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    Serial.printf("[%s] %s\n", tag, buffer);
  }
};

enum class Health {
  Up,
  Down,
};

// Tracks the timing, smoothed load and failure state of one entity.
class Status {
public:
  void timer_start() {
    start_time_ = std::chrono::steady_clock::now();
  }

  std::chrono::milliseconds timer_passed() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start_time_);
  }

  std::chrono::milliseconds load() const {
    return load_;
  }

  void update_load() {
    load_ = (load_ * LOAD_SMOOTHING_FACTOR + timer_passed())
            / (LOAD_SMOOTHING_FACTOR + 1);
  }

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
  std::chrono::steady_clock::time_point start_time_{};
  std::chrono::milliseconds load_{};
  unsigned int failed_count_ = 0;
};

// ----------------------------------------------------------------------------
// C. Domain model
// ----------------------------------------------------------------------------

enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

// Device and User are immutable. Their runtime state lives in the status
// store (section D); each entity keeps a fixed pointer to its own Status.
class Device {
public:
  Device(long long id, Protocol protocol, std::string name, Status &status)
    : id_(id),
      name_(std::move(name)),
      protocol_(protocol),
      status_(&status) {}

  long long id() const {
    return id_;
  }

  const std::string &name() const {
    return name_;
  }

  Protocol protocol() const {
    return protocol_;
  }

  // The status is external mutable state, so this is const on the device.
  Status &status() const;

private:
  const long long id_;
  const std::string name_;
  const Protocol protocol_;
  Status *const status_;
};

// A user owns its devices.
class User {
public:
  User(long long id, std::string name, std::vector<Device> devices,
       Status &status)
    : id_(id),
      name_(std::move(name)),
      devices_(std::move(devices)),
      shared_protocol_(find_shared_protocol(devices_)),
      status_(&status) {}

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
    return devices_.size();
  }

  const Device &device_at(std::size_t index) const {
    return devices_[index];
  }

  Status &status() const;

  Health devices_health() const;

private:
  static std::optional<Protocol> find_shared_protocol(
    const std::vector<Device> &devices) {
    // Invariant: every User owns at least one supported Device.
    const Protocol first = devices[0].protocol();
    for (std::size_t i = 1; i < devices.size(); ++i) {
      if (devices[i].protocol() != first) {
        return std::nullopt;
      }
    }
    return first;
  }

  const long long id_;
  const std::string name_;
  const std::vector<Device> devices_;
  const std::optional<Protocol> shared_protocol_;
  Status *const status_;
};

class Message;

class Interface {
public:
  struct SoftwareOverride {
    uint32_t frequency_hz = 0;

    void apply_to(InterfaceSoftwareConfig &config) const {
      config.frequency = frequency_hz;
    }
  };

  // `allocation_index` is this interface's row in allocation::table.
  // The Status reference points into the fixed interface status store.
  Interface(const InterfaceHardwareConfig &config,
            std::size_t allocation_index, Status &status)
    : name_(config.name),
      module_(config.pin_cs, config.pin_dio0, config.pin_rst, config.pin_dio1),
      radio_(&module_),
      allocation_index_(allocation_index),
      status_(&status) {}

  Interface(const Interface &) = delete;
  Interface &operator=(const Interface &) = delete;
  Interface(Interface &&) = delete;
  Interface &operator=(Interface &&) = delete;

  const std::string &name() const {
    return name_;
  }

  int16_t init_radio() {
    return radio_.begin(effective_software_config());
  }

  int16_t send(const Message &message);

  // The users served by this interface, as allocated in allocation::table.
  std::size_t user_count() const;
  const User &user_at(std::size_t index) const;

  SoftwareOverride &software_override() {
    return software_override_;
  }
  const SoftwareOverride &software_override() const {
    return software_override_;
  }

  InterfaceSoftwareConfig effective_software_config() const {
    InterfaceSoftwareConfig config = SHARED_INTERFACE_SOFTWARE_CONFIG;
    software_override_.apply_to(config);
    return config;
  }

  Status &status() const;

  bool message_timed_out() const {
    const auto elapsed = status().timer_passed();
    if (elapsed <= MESSAGE_TIMEOUT) {
      return false;
    }
    Log::warn("%s: message timed out (%ld ms elapsed, limit %ld ms)",
              name_.c_str(), (long)elapsed.count(),
              (long)MESSAGE_TIMEOUT.count());
    return true;
  }

private:
  const std::string name_;
  Module module_;
  SX1276 radio_;
  const std::size_t allocation_index_;
  Status *const status_;
  SoftwareOverride software_override_{};
};

// Result of balancing: which users each interface serves.
// table[i] holds the user indices (positions in active_users()) allocated to
// interface i (its position in hardware::interfaces). Every user belongs to
// exactly one interface. The single instance is allocation::table.
//   write: allocation::table[interface_index].push_back(user_index);
//   read:  through Interface::user_count() / Interface::user_at().
using AllocationTable = std::array<std::vector<std::size_t>, INTERFACE_COUNT>;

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
  void compose_news(
    unsigned int frequency_hz, long long monitor_device_id,
    const std::vector<long long> &ordered_device_ids) {
    payload_.clear();

    payload_.reserve(1 + 4 + 8 * (1 + ordered_device_ids.size()));
    payload_.push_back(static_cast<unsigned char>(MessageType::News));
    append_u32_be(payload_, frequency_hz);
    append_i64_be(payload_, monitor_device_id);
    for (long long device_id : ordered_device_ids) {
      append_i64_be(payload_, device_id);
    }
  }

  // Wakes all of a user's devices. When they share one protocol a single
  // user-addressed message is enough; otherwise each device is addressed.
  void compose_wakeup(const User &user) {
    const bool address_user = user.shared_protocol().has_value();

    payload_.clear();
    payload_.reserve(2 + 8 * (address_user ? 1 : user.device_count()));
    payload_.push_back(static_cast<unsigned char>(MessageType::Wakeup));
    if (address_user) {
      payload_.push_back(static_cast<unsigned char>(WakeupTarget::User));
      append_i64_be(payload_, user.id());
    } else {
      payload_.push_back(static_cast<unsigned char>(WakeupTarget::Devices));
      for (std::size_t i = 0; i < user.device_count(); ++i) {
        append_i64_be(payload_, user.device_at(i).id());
      }
    }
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
    const unsigned long long bits = static_cast<unsigned long long>(value);
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<unsigned char>(bits >> shift));
    }
  }


  std::vector<unsigned char> payload_{};
};

int16_t Interface::send(const Message &message) {
  const std::vector<unsigned char> &payload = message.payload();
  const int16_t result = radio_.transmit(payload.data(), payload.size());
  if (result == RADIOLIB_ERR_NONE) {
    status().timer_start();
    status().success();
    Log::info("%s: transmitted %u bytes", name_.c_str(),
              (unsigned)payload.size());
  } else {
    status().failed();
    Log::error("%s: transmission failed (%d)", name_.c_str(),
               result);
  }
  return result;
}

// ----------------------------------------------------------------------------
// D. Global runtime data
// ----------------------------------------------------------------------------

// Defined in section E.
std::vector<User> fetch_active_users_with_devices();

// The users (and their devices) are fetched on the first call. That call must
// happen after Wi-Fi is connected (init_active_users() does it). The object is
// a true const.
const std::vector<User> &active_users() {
  static const std::vector<User> instance = fetch_active_users_with_devices();
  return instance;
}

// Runs the one-time Supabase fetch. Call once from setup(), after Wi-Fi is
// connected.
void init_active_users() {
  active_users();
}

// Status objects live separately from the immutable domain objects. User and
// device storage is sized exactly once, before entities are constructed; it
// must never be resized afterward because entities retain pointers into it.
namespace statuses {
// All runtime status storage is centralized here. User/device storage is sized
// once during backend initialization; interface storage has a compile-time size.
std::vector<Status> user_store;
std::vector<Status> device_store;
std::array<Status, INTERFACE_COUNT> interface_store;

void initialize(std::size_t user_count, std::size_t device_count) {
  user_store.resize(user_count);
  device_store.resize(device_count);
}

Status &user_at(std::size_t index) {
  return user_store[index];
}

Status &device_at(std::size_t index) {
  return device_store[index];
}

Status &interface_at(std::size_t index) {
  return interface_store[index];
}
}  // namespace statuses

Status &Interface::status() const {
  return *status_;
}

Status &Device::status() const {
  return *status_;
}

Status &User::status() const {
  return *status_;
}

Health User::devices_health() const {
  for (std::size_t i = 0; i < device_count(); ++i) {
    if (device_at(i).status().health() == Health::Up) {
      return Health::Up;
    }
  }
  return Health::Down;
}

// The current allocation of users to interfaces. Starts empty; the balancer
// rewrites it.
namespace allocation {
AllocationTable table;
}  // namespace allocation

std::size_t Interface::user_count() const {
  return allocation::table[allocation_index_].size();
}

const User &Interface::user_at(std::size_t index) const {
  return active_users()[allocation::table[allocation_index_][index]];
}

namespace hardware {
// Interface is neither copyable nor movable, so each element is constructed
// in place, one per config entry.
template<std::size_t... Is>
std::array<Interface, sizeof...(Is)> make_interfaces(
  std::index_sequence<Is...>) {
  return { { Interface(INTERFACE_HARDWARE_CONFIGS[Is], Is,
                       statuses::interface_at(Is))... } };
}

std::array<Interface, INTERFACE_COUNT> interfaces =
  make_interfaces(std::make_index_sequence<INTERFACE_COUNT>{});
}  // namespace hardware

namespace network {
WiFiClientSecure ssl_client;
}  // namespace network

// ----------------------------------------------------------------------------
// E. Supabase backend
// ----------------------------------------------------------------------------

bool supabase_fetch_json_array(const char *table, const String &query,
                               JsonDocument &response) {
  const String endpoint =
    String(SUPABASE_URL) + "/rest/v1/" + table + "?" + query;

  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(network::ssl_client, endpoint)) {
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

Protocol parse_protocol(const char *raw) {
  std::string protocol(raw);
  std::transform(protocol.begin(), protocol.end(), protocol.begin(),
                 [](unsigned char c) {
                   return static_cast<char>(std::tolower(c));
                 });

  if (protocol == "mistry") {
    return Protocol::Mistry;
  }
  if (protocol == "radiohead") {
    return Protocol::RadioHead;
  }
  return Protocol::RadioLib;
}

// Runs inside active_users()'s initializer. It initializes the status backing
// stores before constructing entities, so it must not call active_users().
// A failed fetch returns no users (reboot to retry).
std::vector<User> fetch_active_users_with_devices() {
  JsonDocument response;
  if (!supabase_fetch_json_array(
        "users",
        "select=id,name,devices(id,protocol,name)&active=eq.true&order=id&devices.order=id",
        response)) {
    Log::error("Failed to load users/devices from Supabase");
    return {};
  }

  const JsonArray rows = response.as<JsonArray>();

  // Count every device so status storage can be allocated at its final size
  // before any Device stores a pointer into it.
  std::size_t device_total = 0;
  for (JsonObject row : rows) {
    device_total += row["devices"].as<JsonArray>().size();
  }

  // These vectors must not be resized after pointers are handed to entities.
  statuses::initialize(rows.size(), device_total);

  std::vector<User> result;
  result.reserve(rows.size());
  std::size_t next_device_status = 0;

  for (JsonObject row : rows) {
    const long long user_id = row["id"] | 0LL;

    std::vector<Device> devices;
    for (JsonObject device_row : row["devices"].as<JsonArray>()) {
      const long long device_id = device_row["id"] | 0LL;

      const Protocol protocol = parse_protocol(device_row["protocol"] | "");

      devices.emplace_back(device_id, protocol,
                           std::string(device_row["name"] | ""),
                           statuses::device_at(next_device_status++));
    }

    result.emplace_back(user_id, std::string(row["name"] | ""),
                        std::move(devices), statuses::user_at(result.size()));
  }

  Log::info("Fetched %u active users with %u devices",
            (unsigned)result.size(), (unsigned)device_total);
  for (const User &user : result) {
    Log::info("User %lld (%s): %u device(s)",
              user.id(), user.name().c_str(),
              (unsigned)user.device_count());
  }
  return result;
}

// ----------------------------------------------------------------------------
// F. Tasks and Arduino entry points
// ----------------------------------------------------------------------------

void communication_task(void *) {
  for (;;) {
    // TODO: state logging and LoRa activation.
    vTaskDelay(pdMS_TO_TICKS(COMMUNICATION_LOOP_DELAY_MS));
  }
}

void data_control_task(void *) {
  for (;;) {
    // TODO: load balancing, queuing and device settings.
    vTaskDelay(pdMS_TO_TICKS(DATA_CONTROL_LOOP_DELAY_MS));
  }
}

void start_background_tasks() {
  if (xTaskCreatePinnedToCore(communication_task, "communication",
                              COMMUNICATION_TASK_STACK_BYTES, nullptr,
                              COMMUNICATION_TASK_PRIORITY, nullptr,
                              COMMUNICATION_TASK_CORE)
      != pdPASS) {
    Log::error("Failed to start communication task");
  }

  if (xTaskCreatePinnedToCore(data_control_task, "data_control",
                              DATA_CONTROL_TASK_STACK_BYTES, nullptr,
                              DATA_CONTROL_TASK_PRIORITY, nullptr,
                              DATA_CONTROL_TASK_CORE)
      != pdPASS) {
    Log::error("Failed to start data control task");
  }
}

void setup() {
  Serial.begin(SERIAL_BAUD);

  Log::info("Configured %u LoRa interface(s)",
            (unsigned)hardware::interfaces.size());

  Log::info("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_POLL_MS);
  }
  Log::info("Wi-Fi connected");

  network::ssl_client.setInsecure();
  network::ssl_client.setTimeout(HTTP_TIMEOUT_MS);
  network::ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  init_active_users();

  start_background_tasks();
}

void loop() {
  vTaskDelete(nullptr);
}