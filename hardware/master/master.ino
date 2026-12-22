#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <queue>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

// =============
// Configuration
// =============

// --- Serial and Wi-Fi ---

constexpr unsigned long SERIAL_BAUD = 115200;

constexpr const char *WIFI_SSID = "";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;

// --- Supabase ---

constexpr const char *SUPABASE_URL = "";
constexpr const char *SUPABASE_API_KEY = "";
constexpr const char *SUPABASE_AUTH_TOKEN = "";

constexpr unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;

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

// ==========
// Data Model
// ==========

enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class Device {
private:
  const long long id_;
  const std::string name_;

public:
  Device(long long id, std::string name) : id_(id), name_(std::move(name)) {}

  long long id() const { return id_; }

  std::string name() const { return name_; }
};

class User {
private:
  const long long id_;
  const std::string name_;
  const Protocol protocol_;
  const std::vector<Device> devices_;
  Status status_;

public:
  User(long long id, std::string name, Protocol protocol,
       std::vector<Device> devices)
      : id_(id), name_(std::move(name)), protocol_(protocol),
        devices_(std::move(devices)) {}

  long long id() const { return id_; }

  std::string name() const { return name_; }

  Protocol protocol() const { return protocol_; }

  std::vector<Device> devices() const { return devices_; }

  Status status() const { return status_; }
};

//   News:   [type][frequency][user ids]
//   Wakeup: [type][user id]
enum class MessageType : unsigned char {
  News,
  Wakeup,
};
class Message {
public:
  std::vector<unsigned char> export_payload() const {
    std::vector<unsigned char> payload;
    payload.push_back(type_);

    if (type_ == MessageType::News)
      append_bytes(payload, frequency_);

    for (long long target : target_)
      append_bytes(payload, target);

    return payload;
  }

private:
  template <typename T>
  static void append_bytes(std::vector<unsigned char> &out, const T &value) {
    const auto bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
    for (std::byte b : bytes) {
      out.push_back(static_cast<unsigned char>(b));
    }
  }

  const MessageType type_;
  const int frequency_;
  const std::vector<long long> target;
};

constexpr std::pair<const std::string_view, SX1278> ADVERTISER_MODULES[] = {
    {"advertiser1", SX1278(new Module(21, 22, 25, 26))},
};
constexpr std::pair<const std::string_view, SX1278> LISTENER_MODULES[] = {
    {"listener1", SX1278(new Module(27, 32, 33, 35))},
    {"listener2", SX1278(new Module(4, 13, 14, 34))},
};
class Interface {
private:
  ConfigLoRa_t config() const { return ConfigLoRa_t{.frequency = frequency_}; }

  const std::string name_;
  const SX1276 radio_;
  Status status_;
  uint32_t frequency_;

public:
  bool enqueue_wakeup() {}

  void enqueue_news() {}

  uint32_t frequency() { return frequency_; }

  Status status() const { return status_; }
};
