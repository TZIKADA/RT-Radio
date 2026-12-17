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

constexpr std::array<InterfaceHardwareConfig, 2> INTERFACE_HARDWARE_CONFIGS{ {
  { "radio_a", 21, 22, 25, 26 },
  { "radio_b", 27, 32, 33, 35 },
} };
constexpr std::size_t INTERFACE_COUNT = INTERFACE_HARDWARE_CONFIGS.size();

using InterfaceSoftwareConfig = ConfigLoRa_t;

constexpr InterfaceSoftwareConfig SHARED_INTERFACE_SOFTWARE_CONFIG = {
  .bandwidth = 125000,
  .spreadingFactor = 7,
  .codingRate = 5,
  .syncWord = RADIOLIB_LORA_SYNC_WORD_PRIVATE,
  .power = 14,
  .preambleLength = 8,
};

constexpr std::chrono::milliseconds MSG_TIMEOUT{ 5000 };
constexpr unsigned int MAX_FAILED_COUNT = 3;

constexpr unsigned int COMM_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t COMM_TASK_PRIORITY = 2;
constexpr BaseType_t COMM_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int COMM_LOOP_DELAY_MS = 10;

constexpr unsigned int DATA_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t DATA_TASK_PRIORITY = 1;
constexpr BaseType_t DATA_TASK_CORE = tskNO_AFFINITY;
constexpr unsigned int DATA_LOOP_DELAY_MS = 10;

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
// C. Domain model
// ----------------------------------------------------------------------------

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

class User {
public:
  explicit User(long long id, std::string name = {},
                std::vector<std::size_t> device_indices = {});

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

  Device &device_at(std::size_t index);
  const Device &device_at(std::size_t index) const;

  Timer &timer() {
    return timer_;
  }
  const Timer &timer() const {
    return timer_;
  }

  Health devices_health() const;

private:
  std::optional<Protocol> find_shared_protocol() const;

  const long long id_;
  const std::string name_;
  const std::vector<std::size_t> device_indices_;
  const std::optional<Protocol> shared_protocol_;
  Timer timer_{};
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

  explicit Interface(const InterfaceHardwareConfig &config)
    : name_(config.name),
      module_(config.pin_cs, config.pin_dio0, config.pin_rst, config.pin_dio1),
      radio_(&module_) {}

  Interface(const Interface &) = delete;
  Interface &operator=(const Interface &) = delete;
  Interface(Interface &&) = delete;
  Interface &operator=(Interface &&) = delete;

  const std::string &name() const {
    return name_;
  }

  int16_t begin() {
    return radio_.begin(software_config());
  }

  int16_t send(const Message &message);

  void set_users(std::vector<std::size_t> user_indices) {
    users_ = std::move(user_indices);
  }

  std::size_t user_count() const {
    return users_.size();
  }

  User &user_at(std::size_t index);
  const User &user_at(std::size_t index) const;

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
              name_.c_str(), (long)elapsed.count(),
              (long)MSG_TIMEOUT.count());
    return true;
  }

private:
  const std::string name_;
  Module module_;
  SX1276 radio_;
  std::vector<std::size_t> users_{};
  SoftwareOverride software_override_{};
  Timer timer_{};
  Status status_{};
};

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

  bool compose_device_wakeup(const std::vector<long long> &device_ids) {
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
    const unsigned long long bits = static_cast<unsigned long long>(value);
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<unsigned char>(bits >> shift));
    }
  }

  static bool valid_device_ids(const std::vector<long long> &device_ids,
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

int16_t Interface::send(const Message &message) {
  const std::vector<unsigned char> &payload = message.payload();
  if (payload.empty()) {
    return RADIOLIB_ERR_INVALID_PAYLOAD;
  }

  const int16_t result = radio_.transmit(payload.data(), payload.size());
  if (result == RADIOLIB_ERR_NONE) {
    timer_.start();
    status_.success();
    Log::info("%s: transmitted %u bytes", name_.c_str(),
              (unsigned)payload.size());
  } else {
    status_.failed();
    Log::error("%s: transmission failed (%d)", name_.c_str(),
               result);
  }
  return result;
}

// ----------------------------------------------------------------------------
// D. Global runtime data
// ----------------------------------------------------------------------------

namespace data {
std::array<Interface, INTERFACE_COUNT> interfaces{ {
  Interface(INTERFACE_HARDWARE_CONFIGS[0]),
  Interface(INTERFACE_HARDWARE_CONFIGS[1]),
} };
std::vector<Device> devices;
std::vector<User> users;
}  // namespace data

namespace network {
WiFiClientSecure ssl_client;
}  // namespace network

User::User(long long id, std::string name,
           std::vector<std::size_t> device_indices)
  : id_(id),
    name_(std::move(name)),
    device_indices_(std::move(device_indices)),
    shared_protocol_(find_shared_protocol()) {}

Device &User::device_at(std::size_t index) {
  return data::devices[device_indices_[index]];
}

const Device &User::device_at(std::size_t index) const {
  return data::devices[device_indices_[index]];
}

std::optional<Protocol> User::find_shared_protocol() const {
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

Health User::devices_health() const {
  if (device_count() == 0) {
    return Health::Up;
  }
  for (std::size_t i = 0; i < device_count(); ++i) {
    if (device_at(i).status().health() == Health::Up) {
      return Health::Up;
    }
  }
  return Health::Down;
}

User &Interface::user_at(std::size_t index) {
  return data::users[users_[index]];
}

const User &Interface::user_at(std::size_t index) const {
  return data::users[users_[index]];
}

// ----------------------------------------------------------------------------
// E. Supabase backend
// ----------------------------------------------------------------------------

bool supabase_get_json(const char *table, const String &query,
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

bool parse_protocol(const char *raw, Protocol &out) {
  std::string protocol(raw);
  std::transform(protocol.begin(), protocol.end(), protocol.begin(),
                 [](unsigned char c) {
                   return static_cast<char>(std::tolower(c));
                 });

  if (protocol == "mistry") {
    out = Protocol::Mistry;
  } else if (protocol == "radiohead") {
    out = Protocol::RadioHead;
  } else if (protocol == "radiolib") {
    out = Protocol::RadioLib;
  } else {
    return false;
  }
  return true;
}

bool load_from_supabase() {
  JsonDocument response;
  if (!supabase_get_json(
        "users",
        "select=id,name,devices(id,protocol,name)&active=eq.true&order=id&devices.order=id",
        response)) {
    return false;
  }

  std::vector<Device> fresh_devices;
  std::vector<long long> user_ids;
  std::vector<std::string> user_names;
  std::vector<std::vector<std::size_t>> user_device_indices;

  const JsonArray rows = response.as<JsonArray>();
  user_ids.reserve(rows.size());
  user_names.reserve(rows.size());
  user_device_indices.reserve(rows.size());

  for (JsonObject row : rows) {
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

    user_ids.push_back(user_id);
    user_names.emplace_back(row["name"] | "");
    user_device_indices.push_back(std::move(device_indices));
  }

  const std::size_t device_count = fresh_devices.size();
  data::devices = std::move(fresh_devices);

  std::vector<User> fresh_users;
  fresh_users.reserve(user_ids.size());
  for (std::size_t i = 0; i < user_ids.size(); ++i) {
    fresh_users.emplace_back(user_ids[i], std::move(user_names[i]),
                             std::move(user_device_indices[i]));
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
// F. Tasks and Arduino entry points
// ----------------------------------------------------------------------------

void communication_task(void *) {
  for (;;) {
    // TODO: state logging and LoRa activation.
    vTaskDelay(pdMS_TO_TICKS(COMM_LOOP_DELAY_MS));
  }
}

void data_control_task(void *) {
  for (;;) {
    // TODO: load balancing, queuing and device settings.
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

void setup() {
  Serial.begin(SERIAL_BAUD);

  Log::info("Configured %u LoRa interface(s)",
            (unsigned)data::interfaces.size());

  Log::info("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_POLL_MS);
  }
  Log::info("Wi-Fi connected");

  network::ssl_client.setInsecure();
  network::ssl_client.setTimeout(HTTP_TIMEOUT_MS);
  network::ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  if (!load_from_supabase()) {
    Log::error("Failed to load users/devices from Supabase");
  }

  start_tasks();
}

void loop() {
  vTaskDelete(nullptr);
}