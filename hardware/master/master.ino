#include "includes/Message.h"
#include "includes/Revolver.h"
#include "includes/Store.h"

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

class Timer {
private:
  unsigned long start_time_{};

public:
  void start() { start_time_ = millis(); }

  unsigned long elapsed() const { return millis() - start_time_; }
};

constexpr unsigned int LOAD_SMOOTHING_FACTOR = 15;

class Status {
private:
  Timer timer_{};
  unsigned int load_{};
  unsigned int failed_count_ = 0;

public:
  const Timer &timer() const { return timer_; }
  Timer &timer() { return timer_; }

  unsigned int load() const { return load_; }
  void update_load() {
    load_ = (load_ * LOAD_SMOOTHING_FACTOR + timer_.elapsed()) /
            (LOAD_SMOOTHING_FACTOR + 1);
  }

  void add_fail() { ++failed_count_; }
  void reset_fails() { failed_count_ = 0; }
};

// ====
// Data
// ====

class Device {
private:
  uint64_t id_;
  std::string name_;

public:
  Device(std::uint64_t id, std::string name)
      : id_(id), name_(std::move(name)) {}

  std::uint64_t id() const { return id_; }

  const std::string &name() const { return name_; }
};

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

class Interface {
private:
  std::string name_;
  RFM95 radio_;
  Status status_;

public:
  Interface(const char *name, const RFM95 &radio)
      : name_(name), radio_(radio) {}

  const std::string &name() const { return name_; }

  Status status() const { return status_; }

  RFM95 radio() { return radio_; }

  bool has_message() { return radio_.checkIrq(RADIOLIB_IRQ_RX_DONE) > 0; }

  void init(ConfigLoRa_t config) {
    radio_.begin(config);
    radio_.startReceive();
  }

  std::optional<Message> read() {
    std::vector<uint8_t> buffer(radio_.getPacketLength());
    const int16_t state = radio_.readData(buffer.data(), buffer.size());

    if (state != RADIOLIB_ERR_NONE) {
      Log::warn("%s: receive failed (%d)", name().c_str(), state);
      return std::nullopt;
    }

    Message message;
    if (!message.deserialize(buffer)) {
      Log::warn("%s: dropped malformed message (%u bytes)", name().c_str(),
                static_cast<unsigned>(buffer.size()));
      return std::nullopt;
    }
    return message;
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
    if (!http.begin(client, endpoint.c_str())) {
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
  }
}

// ========
// Supabase
// ========

constexpr const char *SUPABASE_URL = "";
constexpr const char *SUPABASE_API_KEY = "";
constexpr const char *SUPABASE_AUTH_TOKEN = "";
constexpr const char *SUPABASE_ROOT_CA = ""; // PEM certificate

constexpr unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;
constexpr const char *USERS_QUERY =
    "/rest/v1/users?select=id,name,protocol,devices!inner(id,name)&"
    "active=eq.true&order=id&devices.order=id";

class SupabaseFetcher {
public:
  bool fetch_users(std::vector<User> &out) {
    WiFiClientSecure client;
    if (SUPABASE_ROOT_CA[0] != '\0') {
      client.setCACert(SUPABASE_ROOT_CA);
    } else {
      Log::warn("Supabase: no root CA, server is NOT verified");
      client.setInsecure();
    }
    client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

    HTTPClient http;
    http.useHTTP10(true); // needed to parse straight from the stream
    http.setTimeout(HTTP_TIMEOUT_MS);
    if (!http.begin(client, String(SUPABASE_URL) + USERS_QUERY)) {
      Log::error("Supabase: could not open connection");
      return false;
    }
    add_headers(http);

    JsonDocument response;
    const bool ok = get_json(http, response);
    http.end();
    if (!ok) {
      return false;
    }

    out.clear();
    for (JsonObject row : response.as<JsonArray>()) {
      out.push_back(parse_user(row));
    }
    return true;
  }

private:
  static void add_headers(HTTPClient &http) {
    http.addHeader("apikey", SUPABASE_API_KEY);
    if (SUPABASE_AUTH_TOKEN[0] != '\0') {
      http.addHeader("Authorization", String("Bearer ") + SUPABASE_AUTH_TOKEN);
    }
    http.addHeader("Accept", "application/json");
  }

  static bool get_json(HTTPClient &http, JsonDocument &out) {
    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
      Log::error("Supabase GET failed (%d): %s", code,
                 http.getString().c_str());
      return false;
    }
    const DeserializationError error = deserializeJson(out, http.getStream());
    if (error) {
      Log::error("Supabase returned invalid JSON: %s", error.c_str());
      return false;
    }
    return true;
  }

  static Protocol parse_protocol(const char *raw) {
    if (strcasecmp(raw, "radiolib") == 0)
      return Protocol::RadioLib;
    if (strcasecmp(raw, "radiohead") == 0)
      return Protocol::RadioHead;
    return Protocol::Mistry;
  }

  static User parse_user(JsonObject row) {
    std::vector<Device> devices;
    for (JsonObject device : row["devices"].as<JsonArray>()) {
      devices.emplace_back(device["id"] | 0LL,
                           std::string(device["name"] | ""));
    }
    return User(row["id"] | 0LL, std::string(row["name"] | ""),
                parse_protocol(row["protocol"] | ""), std::move(devices));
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

private:
  bool is_connected() const { return WiFi.status() == WL_CONNECTED; }
};

// =============
// Message queue
// =============

constexpr int MESSAGE_QUEUE_LENGTH = 20;

class MessageQueue {
private:
  QueueHandle_t handle_;
  using Item = std::unique_ptr<std::pair<std::uint32_t, Message>>;

public:
  MessageQueue() : handle_(xQueueCreate(MESSAGE_QUEUE_LENGTH, sizeof(Item))) {}

  void enqueue(std::uint32_t frequency, Message message,
               TickType_t timeout = portMAX_DELAY) {
    Item item =
        std::make_unique<Item::element_type>(frequency, std::move(message));
    xQueueSend(handle_, &item, timeout);
    item.release();
  }

  Item dequeue(TickType_t timeout = portMAX_DELAY) {
    Item item;
    xQueueReceive(handle_, &item, timeout);
    return item;
  }
};

// =======
// Runtime
// =======

std::vector<Interface> ADVERTISER = {
    {"advertiser1", RFM95(new Module(21, 22, 25, 26))},
};
std::vector<Interface> LISTENERS = {
    {"listener1", RFM95(new Module(27, 32, 33, 35))},
    {"listener2", RFM95(new Module(4, 13, 14, 34))},
};

std::vector<uint32_t> LISTENER_FREQUENCY_STORE = {
    913600000, 913800000, 914000000, 914200000, 914400000,
    914600000, 914800000, 915000000, 915200000, 915400000,
};
std::vector<uint32_t> ADVERTISER_FREQUENCY_STORE = {
    915600000, 915800000, 916000000, 916200000, 916400000,
};

namespace runtime {

SupabaseFetcher supabase;
Wifi wifi;

Revolver<Interface> advertiser = ADVERTISER;
Revolver<Interface> listeners = LISTENERS;
Revolver<User> users;
MessageQueue messages;

Store<uint32_t> listener_frequency_store = LISTENER_FREQUENCY_STORE;
Store<uint32_t> advertiser_frequency_store = ADVERTISER_FREQUENCY_STORE;

} // namespace runtime

namespace startup {

void listeners() {
  for (Interface &listener : runtime::listeners.all()) {
    const auto frequency = runtime::listener_frequency_store.steal();

    ConfigLoRa_t config;
    config.frequency = frequency;
    listener.init(config);

    Log::info("%s: listening on %lu Hz", listener.name().c_str(), frequency);
  }
}

} // namespace startup

void setup() {
  Serial.begin(115200);
  runtime::wifi.connect();

  startup::listeners();

  if (!startup::fetch_users()) {
    Log::error("Startup: could not fetch users");
  }
}

void loop() { vTaskDelete(nullptr); }
