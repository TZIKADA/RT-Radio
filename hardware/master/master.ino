#include "Iterator.h"
#include "Store.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

// ========
// Services
// ========

enum class LogLevel {
  Info,
  Warn,
  Error,
};
constexpr LogLevel LOG_LEVEL = LogLevel::Info;
constexpr std::size_t LOG_BUFFER_SIZE = 256;

class Log {
private:
  template <typename... Args>
  static void write(LogLevel level, const char *tag, const char *fmt,
                    Args... args) {
    if (level < LOG_LEVEL) {
      return;
    }
    char buffer[LOG_BUFFER_SIZE];
    snprintf(buffer, sizeof(buffer), fmt, args...);
    Serial.printf("[%s] %s\n", tag, buffer);
  }

public:
  template <typename... Args> static void info(const char *fmt, Args... args) {
    write(LogLevel::Info, "INFO", fmt, args...);
  }

  template <typename... Args> static void warn(const char *fmt, Args... args) {
    write(LogLevel::Warn, "WARN", fmt, args...);
  }

  template <typename... Args> static void error(const char *fmt, Args... args) {
    write(LogLevel::Error, "ERROR", fmt, args...);
  }
};

// =====
// Timer
// =====

class Timer {
private:
  std::chrono::steady_clock::time_point start_time_{};

public:
  void start() { start_time_ = std::chrono::steady_clock::now(); }

  std::chrono::steady_clock::duration elapsed() const {
    return std::chrono::steady_clock::now() - start_time_;
  }

  std::chrono::milliseconds elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed());
  }
};

constexpr unsigned int MAX_FAILED_COUNT = 3;
constexpr unsigned int LOAD_SMOOTHING_FACTOR = 15;

class Status {
private:
  Timer timer_{};
  std::chrono::milliseconds load_{};
  unsigned int failed_count_ = 0;

public:
  const Timer &timer() const { return timer_; }
  Timer &timer() { return timer_; }

  std::chrono::milliseconds load() const { return load_; }
  void update_load() {
    load_ = (load_ * LOAD_SMOOTHING_FACTOR + timer_.elapsed_ms()) /
            (LOAD_SMOOTHING_FACTOR + 1);
  }

  void add_fail() { ++failed_count_; }
  void reset_fails() { failed_count_ = 0; }
  bool is_up() const { return failed_count_ < MAX_FAILED_COUNT; }
};

// ======
// Device
// ======

class Device {
private:
  std::uint64_t id_;
  std::string name_;

public:
  Device(std::uint64_t id, std::string name)
      : id_(id), name_(std::move(name)) {}

  std::uint64_t id() const { return id_; }

  const std::string &name() const { return name_; }
};

// ====
// User
// ====

enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};
class User {
private:
  std::uint64_t id_;
  std::string name_;
  Protocol protocol_;
  std::vector<Device> devices_;
  Status status_;

public:
  User(std::uint64_t id, std::string name, Protocol protocol,
       std::vector<Device> devices)
      : id_(id), name_(std::move(name)), protocol_(protocol),
        devices_(std::move(devices)) {}

  std::uint64_t id() const { return id_; }

  const std::string &name() const { return name_; }

  Protocol protocol() const { return protocol_; }

  const std::vector<Device> &devices() const { return devices_; }

  const Status &status() const { return status_; }
  Status &status() { return status_; }
};

// =======
// Message
// =======
//  News:   [type][frequency][user ids]
//  Wakeup: [type][user id]

enum class MessageType {
  News,
  Wakeup,
};
class Message {
private:
  template <typename T>
  static void append_bytes(std::vector<std::uint8_t> &out, const T &value) {
    const auto bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
    for (std::byte b : bytes) {
      out.push_back(static_cast<std::uint8_t>(b));
    }
  }

  template <typename T>
  static T read_bytes(const std::vector<std::uint8_t> &in, std::size_t offset) {
    std::array<std::byte, sizeof(T)> bytes;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
      bytes[i] = static_cast<std::byte>(in[offset + i]);
    }
    return std::bit_cast<T>(bytes);
  }

  static std::size_t header_size(MessageType type) {
    return type == MessageType::News ? 1 + sizeof(std::uint32_t) : 1;
  }

  static std::vector<std::uint64_t>
  read_targets(const std::vector<std::uint8_t> &in, std::size_t offset) {
    std::vector<std::uint64_t> targets;
    for (; offset + sizeof(std::uint64_t) <= in.size();
         offset += sizeof(std::uint64_t)) {
      targets.push_back(read_bytes<std::uint64_t>(in, offset));
    }
    return targets;
  }

  MessageType type_;
  std::uint32_t frequency_;
  std::vector<std::uint64_t> targets_;

public:
  Message(MessageType type, std::uint32_t frequency,
          std::vector<std::uint64_t> targets)
      : type_(type), frequency_(frequency), targets_(std::move(targets)) {}

  Message(const std::vector<std::uint8_t> &payload)
      : type_(static_cast<MessageType>(payload[0])),
        frequency_(type_ == MessageType::News ? read_bytes<uint32_t>(payload, 1)
                                              : 0),
        targets_(read_targets(payload, header_size(type_))) {}

  std::vector<std::uint8_t> export_payload() const {
    std::vector<std::uint8_t> payload;
    payload.push_back(static_cast<std::uint8_t>(type_));

    if (type_ == MessageType::News)
      append_bytes(payload, frequency_);

    for (std::uint64_t target : targets_)
      append_bytes(payload, target);

    return payload;
  }

  static bool is_valid(const std::vector<std::uint8_t> &payload) {
    if (payload.empty() ||
        payload[0] > static_cast<std::uint8_t>(MessageType::Wakeup)) {
      return false;
    }

    const auto type = static_cast<MessageType>(payload[0]);
    const std::size_t header = header_size(type);
    if (payload.size() < header) {
      return false;
    }

    const std::size_t body = payload.size() - header;
    if (type == MessageType::Wakeup) {
      return body == sizeof(std::uint64_t);
    }
    return body % sizeof(std::uint64_t) == 0;
  }
};

// =========
// Interface
// =========

using InterfaceConfig = std::pair<const char *, SX1276>;

const InterfaceConfig ADVERTISER_INTERFACES[] = {
    {"advertiser1", SX1276(new Module(21, 22, 25, 26))},
};
const InterfaceConfig LISTENER_INTERFACES[] = {
    {"listener1", SX1276(new Module(27, 32, 33, 35))},
    {"listener2", SX1276(new Module(4, 13, 14, 34))},
};
class Interface {
private:
  std::string name_;
  SX1276 radio_;
  Status status_;

public:
  Interface(const char *name, const SX1276 &radio)
      : name_(name), radio_(radio) {}

  const std::string &name() const { return name_; }

  Status status() const { return status_; }

  bool start_listening(uint32_t frequency) {
    const ConfigLoRa_t config{.frequency = frequency};
    if (radio_.begin(config) != RADIOLIB_ERR_NONE)
      return false;
    return radio_.startReceive() == RADIOLIB_ERR_NONE;
  }

  std::optional<Message> read() {
    std::vector<unsigned char> payload(RADIOLIB_SX127X_MAX_PACKET_LENGTH);
    payload.resize(std::min(radio_.getPacketLength(), payload.size()));

    const int16_t state = radio_.readData(payload.data(), payload.size());

    radio_.startReceive();

    if (state != RADIOLIB_ERR_NONE) {
      if (state != RADIOLIB_ERR_RX_TIMEOUT) {
        Log::warn("%s: receive failed (%d)", name_.c_str(), state);
      }
      return std::nullopt;
    }

    if (!Message::is_valid(payload)) {
      Log::warn("%s: dropped malformed message (%u bytes)", name_.c_str(),
                (unsigned)payload.size());
      return std::nullopt;
    }
    return Message(payload);
  }
};

// ========
// Supabase
// ========

constexpr const char *SUPABASE_URL = "";
constexpr const char *SUPABASE_API_KEY = "";
constexpr const char *SUPABASE_AUTH_TOKEN = "";

constexpr const unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr const int SSL_HANDSHAKE_TIMEOUT_S = 5;
constexpr const char *USERS_TABLE = "users";
constexpr const char *USERS_QUERY =
    "select=id,name,protocol,devices!inner(id,name)&"
    "active=eq.true&order=id&devices.order=id";
class SupabaseFetcher {
private:
  static String build_endpoint(const char *table, const char *query) {
    return String(SUPABASE_URL) + "/rest/v1/" + table + "?" + query;
  }

  static void add_headers(HTTPClient &http) {
    http.addHeader("apikey", SUPABASE_API_KEY);
    if (SUPABASE_AUTH_TOKEN[0] != '\0') {
      http.addHeader("Authorization", String("Bearer ") + SUPABASE_AUTH_TOKEN);
    }
    http.addHeader("Accept", "application/json");
  }

  bool open_request(HTTPClient &http, WiFiClientSecure &client,
                    const String &endpoint) {
    http.useHTTP10(true);
    http.setTimeout(HTTP_TIMEOUT_MS);
    if (!http.begin(client, endpoint)) {
      Log::error("Supabase: could not open %s", endpoint.c_str());
      return false;
    }
    add_headers(http);
    return true;
  }

  static bool send_get(HTTPClient &http, const char *table) {
    const int code = http.GET();
    if (code == HTTP_CODE_OK) {
      return true;
    }
    Log::error("Supabase GET %s failed (%d): %s", table, code,
               http.getString().c_str());
    return false;
  }

  static bool read_body(HTTPClient &http, const char *table,
                        JsonDocument &out) {
    const DeserializationError error = deserializeJson(out, http.getStream());
    if (error) {
      Log::error("Supabase returned invalid JSON for %s: %s", table,
                 error.c_str());
      return false;
    }
    return true;
  }

  bool get_json(WiFiClientSecure &client, const char *table, const char *query,
                JsonDocument &out) {
    HTTPClient http;
    if (!open_request(http, client, build_endpoint(table, query))) {
      return false;
    }
    const bool ok = send_get(http, table) && read_body(http, table, out);
    http.end();
    return ok;
  }

  static Protocol parse_protocol(const char *raw) {
    if (strcasecmp(raw, "radiolib") == 0)
      return Protocol::RadioLib;
    if (strcasecmp(raw, "radiohead") == 0)
      return Protocol::RadioHead;
    return Protocol::Mistry;
  }

  static Device parse_device(JsonObject row) {
    return Device(row["id"] | 0LL, std::string(row["name"] | ""));
  }

  static std::vector<Device> parse_devices(JsonArray rows) {
    std::vector<Device> devices;
    devices.reserve(rows.size());
    for (JsonObject row : rows) {
      devices.push_back(parse_device(row));
    }
    return devices;
  }

  static User parse_user(JsonObject row) {
    return User(row["id"] | 0LL, std::string(row["name"] | ""),
                parse_protocol(row["protocol"] | ""),
                parse_devices(row["devices"].as<JsonArray>()));
  }

  static void parse_users(JsonArray rows, std::vector<User> &out) {
    out.reserve(rows.size());
    for (JsonObject row : rows) {
      out.push_back(parse_user(row));
    }
  }

  static std::size_t count_devices(const std::vector<User> &users) {
    std::size_t total = 0;
    for (const User &user : users) {
      total += user.devices().size();
    }
    return total;
  }

  static void log_users(const std::vector<User> &users) {
    Log::info("Fetched %u users with %u devices", (unsigned)users.size(),
              (unsigned)count_devices(users));
    for (const User &user : users) {
      Log::info("User %lld (%s): %u device(s)", user.id(), user.name().c_str(),
                (unsigned)user.devices().size());
    }
  }

public:
  bool fetch_users(WiFiClientSecure &client, std::vector<User> &out) {
    out.clear();

    JsonDocument response;
    if (!get_json(client, USERS_TABLE, USERS_QUERY, response)) {
      return false;
    }

    parse_users(response.as<JsonArray>(), out);
    log_users(out);
    return true;
  }
};

// ==============
// Interface List
// ==============

class InterfaceList {
private:
  std::vector<Interface> interfaces_;
  std::size_t current_ = 0;

public:
  void load(std::span<const InterfaceConfig> config) {
    interfaces_.clear();
    for (const auto &[name, radio] : config) {
      interfaces_.emplace_back(name, radio);
    }
  }

  std::vector<Interface> &all() { return interfaces_; }

  Interface *current() {
    return interfaces_.empty() ? nullptr : &interfaces_[current_];
  }

  Interface *next() {
    if (!interfaces_.empty()) {
      current_ = (current_ + 1) % interfaces_.size();
    }
    return current();
  }
};

// =========
// User List
// =========

class UserList {
private:
  std::vector<User> users_;
  std::size_t current_ = 0;

public:
  bool load(SupabaseFetcher &supabase, WiFiClientSecure &client) {
    if (!supabase.fetch_users(client, users_)) {
      Log::error("Failed to load users/devices from Supabase");
      return false;
    }
    return true;
  }

  std::vector<User> &all() { return users_; }

  User *current() { return users_.empty() ? nullptr : &users_[current_]; }

  User *next() {
    if (!users_.empty()) {
      current_ = (current_ + 1) % users_.size();
    }
    return current();
  }
};

// ====
// WiFi
// ====

constexpr const char *WIFI_SSID = "Kinneret College";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;
constexpr unsigned long WIFI_TIMEOUT_MS = 15000;

class Wifi {
public:
  bool connect() {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    const unsigned long start = millis();
    while (!is_connected()) {
      if (millis() - start >= WIFI_TIMEOUT_MS) {
        Log::error("WiFi: could not connect to %s", WIFI_SSID);
        return false;
      }
      delay(WIFI_POLL_MS);
    }
    return true;
  }

  bool is_connected() const { return WiFi.status() == WL_CONNECTED; }
};

// =============
// Message queue
// =============

constexpr std::size_t MESSAGE_QUEUE_LENGTH = 15;

class MessageQueue {
public:
  using Item = std::pair<std::uint32_t, Message>;

  MessageQueue()
      : handle_(xQueueCreate(MESSAGE_QUEUE_LENGTH, sizeof(Item *))) {}
  MessageQueue(const MessageQueue &) = delete;
  MessageQueue &operator=(const MessageQueue &) = delete;

  bool enqueue(std::uint32_t frequency, Message message,
               TickType_t timeout = portMAX_DELAY) {
    auto item = std::make_unique<Item>(frequency, std::move(message));
    Item *raw = item.get();
    if (xQueueSend(handle_, &raw, timeout) != pdPASS) {
      return false;
    }
    item.release();
    return true;
  }

  std::unique_ptr<Item> dequeue(TickType_t timeout = portMAX_DELAY) {
    Item *raw = nullptr;
    if (xQueueReceive(handle_, &raw, timeout) != pdPASS) {
      return nullptr;
    }
    return std::unique_ptr<Item>(raw);
  }

private:
  QueueHandle_t handle_;
};

// =======
// Runtime
// =======

namespace runtime {

SupabaseFetcher supabase;
Wifi wifi;

InterfaceList advertisers;
InterfaceList listeners;

UserList users;
MessageQueue messages;

std::array<std::vector<std::size_t>, std::size(LISTENER_INTERFACES)>
    listeners_to_users;
std::array<std::uint32_t, std::size(LISTENER_INTERFACES)>
    listeners_to_frequencies;

void start_listeners() {
  auto &list = listeners.all();
  for (std::size_t i = 0; i < list.size(); ++i) {
    if (!list[i].start_listening(listeners_to_frequencies[i])) {
      Log::error("%s: could not start listening", list[i].name().c_str());
    }
  }
}

} // namespace runtime

constexpr unsigned long SERIAL_BAUD = 115200;

constexpr std::uint32_t LISTENERS_FREQUENCY_POOL[] = {
    913600000, 913800000, 914000000, 914200000, 914400000,
    914600000, 914800000, 915000000, 915200000, 915400000,
};
constexpr std::uint32_t ADVERTISERS_FREQUENCY_POOL[] = {
    915600000, 915800000, 916000000, 916200000, 916400000,
};

void setup() {
  Serial.begin(SERIAL_BAUD);

  runtime::advertisers.load(ADVERTISER_INTERFACES);
  runtime::listeners.load(LISTENER_INTERFACES);

  if (runtime::wifi.connect()) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(HTTP_TIMEOUT_MS);
    client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);
    runtime::users.load(runtime::supabase, client);
  }

  runtime::start_listeners();
}

void loop() { vTaskDelete(nullptr); }
