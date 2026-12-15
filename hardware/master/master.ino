// ==========
// File layout
// ==========
//   1. Imports
//   2. Configuration        all tunable constants
//   3. Logging              Log
//   4. Data model           Protocol, Device, User
//   5. LoRa interface       Interface
//   6. CSV parsing          CsvParser
//   7. Supabase client      SupabaseClient
//   8. Message composition  MessageType, WakeupTarget, Message
//   9. Utility functions    scale_duration_for_sf
//  10. Global state
//  11. Initialization       init_interfaces, init_supabase
//  12. Supabase access      supabase_get_csv
//  13. Data loading         parse_protocol, fetch_users, fetch_devices,
//                           load_from_supabase
//  14. Tasks                communication_task, data_control_task, start_tasks
//  15. Arduino entry points setup, loop
//
// NOTE: every class/struct is defined before the free-function sections below.
// The Arduino preprocessor inserts auto-generated function prototypes before
// the first function, so a type defined after it can't be used in a signature.

// =======
// Imports
// =======
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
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
constexpr const char *SUPABASE_URL = "";  // e.g. https://xxxx.supabase.co (no trailing slash)
constexpr const char *SUPABASE_API_KEY = "";
// Optional user JWT (if your RLS policies need an authenticated user).
// Leave empty to fall back to the API key.
constexpr const char *SUPABASE_AUTH_TOKEN = "";
constexpr const char *SUPABASE_REST_PATH = "/rest/v1";

// --- TLS client ---
constexpr int SSL_READ_TIMEOUT_S = 10;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;

// --- LoRa interfaces (manually configured, never fetched from the database) ---
// Every interface handles every protocol. Add, remove or edit entries in
// INTERFACE_CONFIGS; everything else sizes itself from it.
struct InterfaceConfig {
  const char *name;
  int pin_cs;
  int pin_irq;
  int pin_rst;
  int pin_busy;
  double freq_mhz;
  int baud;
  int spreading_factor;
};

// Fields: name, CS, IRQ, RST, BUSY, freq MHz, baud, spreading factor.
// NOTE: pin numbers and radio parameters below are placeholders.
constexpr InterfaceConfig INTERFACE_CONFIGS[] = {
  { "lora0", 5, 4, 14, 13, 915.0, 9600, 7 },
  { "lora1", 15, 16, 17, 18, 915.0, 9600, 9 },
};
constexpr std::size_t INTERFACE_COUNT =
  sizeof(INTERFACE_CONFIGS) / sizeof(INTERFACE_CONFIGS[0]);

constexpr std::chrono::milliseconds MSG_TIMEOUT{ 5000 };

// --- Tasks ---
// tskNO_AFFINITY lets the scheduler pick a core (also works on single-core chips).
constexpr uint32_t COMM_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t COMM_TASK_PRIORITY = 2;
constexpr BaseType_t COMM_TASK_CORE = tskNO_AFFINITY;
constexpr uint32_t COMM_LOOP_DELAY_MS = 10;

constexpr uint32_t DATA_TASK_STACK_BYTES = 4096;
constexpr UBaseType_t DATA_TASK_PRIORITY = 1;
constexpr BaseType_t DATA_TASK_CORE = tskNO_AFFINITY;
constexpr uint32_t DATA_LOOP_DELAY_MS = 10;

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

// ==========
// Data model
// ==========
// Users and devices keep their API IDs; vector indices are local lookup
// shortcuts only.
enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class Device {
public:
  std::int64_t id() const {
    return id_;
  }
  void set_id(std::int64_t id) {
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

  std::chrono::milliseconds load() const {
    return load_;
  }
  void set_load(std::chrono::milliseconds d) {
    load_ = d;
  }

  // Folds a newly measured message duration into the average:
  //   avg = (avg * 3 + sample) / 4
  // The first sample seeds the average directly so it isn't dragged toward 0.
  void update_load(std::chrono::milliseconds sample) {
    if (load_ == std::chrono::milliseconds::zero()) {
      load_ = sample;
    } else {
      load_ = (load_ * 3 + sample) / 4;
    }
  }

private:
  std::int64_t id_{};
  std::string name_{};
  Protocol protocol_{};
  std::chrono::milliseconds load_{};
};

class User {
public:
  std::int64_t id() const {
    return id_;
  }
  void set_id(std::int64_t id) {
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

  std::chrono::milliseconds load() const {
    std::chrono::milliseconds total{ 0 };
    for (const Device &device : devices_) {
      total += device.load();
    }
    return total;
  }

private:
  std::int64_t id_{};
  std::string name_{};
  std::vector<Device> devices_{};
};

// ==============
// LoRa interface
// ==============
// Message timing uses the monotonic clock (immune to Wi-Fi/NTP clock jumps)
// and whole milliseconds, which is ample resolution for LoRa air times.
class Interface {
public:
  void configure(const InterfaceConfig &config) {
    config_ = config;
  }

  const InterfaceConfig &config() const {
    return config_;
  }

  // Indices into the global `users` vector; assigned at runtime, not config.
  const std::vector<std::size_t> &assigned_users() const {
    return assigned_users_;
  }
  std::vector<std::size_t> &assigned_users() {
    return assigned_users_;
  }

  std::chrono::milliseconds load(
    const std::vector<User> &all_users) const {
    std::chrono::milliseconds total{ 0 };
    for (std::size_t user_index : assigned_users_) {
      if (user_index < all_users.size()) {
        total += all_users[user_index].load();
      }
    }
    return total;
  }

  std::chrono::steady_clock::time_point message_started_at() const {
    return message_start_time_;
  }

  void message_start_time() {
    message_start_time_ = std::chrono::steady_clock::now();
  }

  void message_end_time(Device &device) {
    const auto now = std::chrono::steady_clock::now();
    device.update_load(
      std::chrono::duration_cast<std::chrono::milliseconds>(now - message_start_time_));
    message_start_time_ = now;
  }

  // Returns true (and logs a warning) if the current message has been in
  // flight longer than MSG_TIMEOUT. Stateless: logs on every call while over.
  bool message_timed_out() const {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - message_start_time_);
    if (elapsed <= MSG_TIMEOUT) {
      return false;
    }
    Log::warn("%s: message timed out (%ld ms elapsed, limit %ld ms)",
              config_.name, (long)elapsed.count(), (long)MSG_TIMEOUT.count());
    return true;
  }

  const std::string &payload() const {
    return payload_;
  }
  void set_payload(std::string payload) {
    payload_ = std::move(payload);
  }

private:
  InterfaceConfig config_{};
  std::vector<std::size_t> assigned_users_{};
  std::chrono::steady_clock::time_point message_start_time_{};
  std::string payload_{};
};

// ===========
// CSV parsing
// ===========
// Minimal streaming CSV parser (RFC 4180: quoted fields, "" escapes, LF/CRLF).
// The first row is the header; every later row is passed to the handler, which
// reads values by column name via get()/get_int() while it runs.
class CsvParser {
public:
  using RowHandler = std::function<void(const CsvParser &)>;

  explicit CsvParser(RowHandler on_row)
    : on_row_(std::move(on_row)) {}

  void feed(char c) {
    if (in_quotes_) {
      if (quote_pending_) {
        quote_pending_ = false;
        if (c == '"') {  // escaped quote ("")
          field_ += '"';
          return;
        }
        in_quotes_ = false;  // that quote closed the field; handle c below
      } else {
        if (c == '"') {
          quote_pending_ = true;
        } else {
          field_ += c;
        }
        return;
      }
    }

    switch (c) {
      case '"':
        if (field_.empty()) {
          in_quotes_ = true;
        } else {
          field_ += c;
        }
        break;
      case ',':
        end_field();
        break;
      case '\r':
        break;
      case '\n':
        if (!fields_.empty() || !field_.empty()) {  // skip blank lines
          end_row();
        }
        break;
      default:
        field_ += c;
    }
  }

  // Call once after the last byte to flush a final row with no trailing newline.
  void finish() {
    if (!fields_.empty() || !field_.empty()) {
      end_row();
    }
  }

  // Value of the named column in the current row ("" if missing). Only valid
  // inside the row handler.
  std::string get(const char *column) const {
    for (std::size_t i = 0; i < header_.size() && i < fields_.size(); ++i) {
      if (header_[i] == column) {
        return fields_[i];
      }
    }
    return "";
  }
  int get_int(const char *column) const {
    return std::atoi(get(column).c_str());
  }

private:
  void end_field() {
    fields_.push_back(std::move(field_));
    field_.clear();
  }
  void end_row() {
    end_field();
    if (!have_header_) {
      header_ = std::move(fields_);
      have_header_ = true;
    } else if (on_row_) {
      on_row_(*this);
    }
    fields_.clear();
  }

  RowHandler on_row_;
  std::vector<std::string> header_{};
  std::vector<std::string> fields_{};
  std::string field_{};
  bool have_header_ = false;
  bool in_quotes_ = false;
  bool quote_pending_ = false;
};

// ===============
// Supabase client
// ===============
struct SupabaseClient {
  String url;
  String api_key;
  String auth_token;
  String rest_path;
  WiFiClientSecure *ssl;
};

// ===================
// Messages
// ========
enum class MessageType : std::uint8_t {
  News = 0x01,
  Wakeup = 0x02,
};

enum class WakeupTarget : std::uint8_t {
  User = 0x01,
  Devices = 0x02,
};

class Message {
public:
  // News layout:
  //   [type][frequency Hz: u32][monitor device ID: i64][device IDs: i64...]
  // The monitor is always the stable first participant. The final listed
  // device returns to the monitor; the monitor is not repeated in the list.
  // The same bytes can be sent on either the global or local News channel.
  bool compose_news(
    std::uint32_t frequency_hz, std::int64_t monitor_device_id,
    const std::vector<std::int64_t> &ordered_device_ids) {
    payload_.clear();
    if (frequency_hz == 0 || monitor_device_id == 0 || !valid_device_ids(ordered_device_ids, monitor_device_id)) {
      return false;
    }

    payload_.reserve(1 + sizeof(std::uint32_t) + sizeof(std::int64_t) * (1 + ordered_device_ids.size()));
    payload_.push_back(static_cast<std::uint8_t>(MessageType::News));
    append_u32_be(payload_, frequency_hz);
    append_i64_be(payload_, monitor_device_id);
    for (std::int64_t device_id : ordered_device_ids) {
      append_i64_be(payload_, device_id);
    }
    return true;
  }

  // User-wide Wakeup layout:
  //   [type][scope = User][user ID: i64]
  bool compose_user_wakeup(std::int64_t user_id) {
    payload_.clear();
    if (user_id == 0) {
      return false;
    }

    payload_.reserve(2 + sizeof(std::int64_t));
    payload_.push_back(static_cast<std::uint8_t>(MessageType::Wakeup));
    payload_.push_back(static_cast<std::uint8_t>(WakeupTarget::User));
    append_i64_be(payload_, user_id);
    return true;
  }

  // Device-targeted Wakeup layout:
  //   [type][scope = Devices][device IDs: i64...]
  // The payload length determines the number of IDs; no count field is needed.
  bool compose_device_wakeup(
    const std::vector<std::int64_t> &device_ids) {
    payload_.clear();
    if (device_ids.empty() || !valid_device_ids(device_ids, 0)) {
      return false;
    }

    payload_.reserve(2 + sizeof(std::int64_t) * device_ids.size());
    payload_.push_back(static_cast<std::uint8_t>(MessageType::Wakeup));
    payload_.push_back(static_cast<std::uint8_t>(WakeupTarget::Devices));
    for (std::int64_t device_id : device_ids) {
      append_i64_be(payload_, device_id);
    }
    return true;
  }

  const std::vector<std::uint8_t> &payload() const {
    return payload_;
  }

  void clear() {
    payload_.clear();
  }

private:
  static void append_u32_be(std::vector<std::uint8_t> &out,
                            std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
  }

  static void append_i64_be(std::vector<std::uint8_t> &out,
                            std::int64_t value) {
    // Convert to unsigned to emit the signed value's 64-bit two's-complement
    // representation without shifting a negative signed integer.
    const std::uint64_t bits = static_cast<std::uint64_t>(value);
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>(bits >> shift));
    }
  }

  static bool valid_device_ids(
    const std::vector<std::int64_t> &device_ids,
    std::int64_t excluded_id) {
    for (std::size_t i = 0; i < device_ids.size(); ++i) {
      const std::int64_t id = device_ids[i];
      if (id == 0 || id == excluded_id || std::find(device_ids.begin(), device_ids.begin() + i, id) != device_ids.begin() + i) {
        return false;
      }
    }
    return true;
  }

  std::vector<std::uint8_t> payload_{};
};

// =================
// Utility functions
// =================
std::chrono::milliseconds scale_duration_for_sf(
  std::chrono::milliseconds duration, int source_sf, int target_sf) {
  // Approximation: each SF step roughly doubles airtime when other radio
  // parameters and payload size are unchanged.
  const double scaled_ms = std::ldexp(
    static_cast<double>(duration.count()), target_sf - source_sf);
  return std::chrono::milliseconds{
    static_cast<std::chrono::milliseconds::rep>(std::llround(scaled_ms))
  };
}

// ============
// Global state
// ============
SupabaseClient supabase;
WiFiClientSecure ssl_client;
Interface interfaces[INTERFACE_COUNT];
std::vector<User> users;

// ==============
// Initialization
// ==============
void init_interfaces() {
  for (std::size_t i = 0; i < INTERFACE_COUNT; ++i) {
    interfaces[i].configure(INTERFACE_CONFIGS[i]);
  }
}

void init_supabase(SupabaseClient &sb, WiFiClientSecure &client) {
  sb.url = SUPABASE_URL;
  sb.api_key = SUPABASE_API_KEY;
  sb.auth_token = String(SUPABASE_AUTH_TOKEN).length() ? SUPABASE_AUTH_TOKEN
                                                       : SUPABASE_API_KEY;
  sb.rest_path = SUPABASE_REST_PATH;
  sb.ssl = &client;
}

// ===============
// Supabase access
// ===============
// Performs GET {url}{rest_path}/{table}?{query} as CSV and streams the response
// through a CsvParser, calling `on_row` once per data row.
bool supabase_get_csv(SupabaseClient &sb, const String &table,
                      const String &query, const CsvParser::RowHandler &on_row) {
  String endpoint = sb.url + sb.rest_path + "/" + table;
  if (query.length()) {
    endpoint += "?" + query;
  }

  HTTPClient http;
  http.useHTTP10(true);  // avoids chunked encoding so the body streams raw
  if (!http.begin(*sb.ssl, endpoint)) {
    Log::error("HTTP begin failed: %s", endpoint.c_str());
    return false;
  }
  http.addHeader("apikey", sb.api_key);
  http.addHeader("Authorization", "Bearer " + sb.auth_token);
  http.addHeader("Accept", "text/csv");

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Log::error("GET %s failed: %d", table.c_str(), code);
    Log::error("Response body: %s", http.getString().c_str());
    http.end();
    return false;
  }

  CsvParser parser(on_row);
  WiFiClient &stream = http.getStream();
  const unsigned long idle_limit_ms = SSL_READ_TIMEOUT_S * 1000UL;
  unsigned long last_data_ms = millis();
  uint8_t buf[256];

  while (http.connected() || stream.available()) {
    int n = stream.read(buf, sizeof(buf));
    if (n <= 0) {
      if (millis() - last_data_ms > idle_limit_ms) {
        Log::error("GET %s timed out", table.c_str());
        http.end();
        return false;
      }
      delay(1);
      continue;
    }
    last_data_ms = millis();
    for (int k = 0; k < n; ++k) {
      parser.feed(static_cast<char>(buf[k]));
    }
  }
  parser.finish();
  http.end();
  return true;
}

// ============
// Data loading
// ============
static bool parse_protocol(const char *raw, Protocol &out) {
  if (!raw) {
    return false;
  }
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

static bool parse_database_id(const std::string &raw, std::int64_t &id) {
  if (raw.empty()) {
    return false;
  }
  const std::size_t first_digit = raw[0] == '-' ? 1 : 0;
  if (first_digit == raw.size()) {
    return false;
  }
  for (std::size_t i = first_digit; i < raw.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(raw[i]))) {
      return false;
    }
  }
  errno = 0;
  char *end = nullptr;
  const long long parsed = std::strtoll(raw.c_str(), &end, 10);
  if (errno == ERANGE || end == raw.c_str() || *end != '\0' || parsed == 0) {
    return false;
  }
  id = static_cast<std::int64_t>(parsed);
  return true;
}

// UUID is used only to associate each device with its owner. The index is a
// local lookup shortcut; IDs remain the identities used by messages.
bool fetch_users(SupabaseClient &sb, std::vector<User> &out,
                 std::map<std::string, std::size_t> &uuid_to_index) {
  out.clear();
  uuid_to_index.clear();

  bool ok = supabase_get_csv(
    sb, "users", "select=id,uuid,name&active=eq.true&order=id",
    [&](const CsvParser &row) {
      User u;
      std::int64_t user_id = 0;
      if (!parse_database_id(row.get("id"), user_id)) {
        Log::warn("Skipping user with invalid id");
        return;
      }
      u.set_id(user_id);
      u.set_name(row.get("name"));
      const std::string uuid = row.get("uuid");
      if (uuid.empty()) {
        Log::warn("Skipping user %lld with missing uuid",
                  static_cast<long long>(u.id()));
        return;
      }
      uuid_to_index[uuid] = out.size();
      out.push_back(std::move(u));
    });
  if (!ok) {
    return false;
  }
  Log::info("Fetched %u users", (unsigned)out.size());
  return true;
}

bool fetch_devices(SupabaseClient &sb, std::vector<User> &us,
                   const std::map<std::string, std::size_t> &uuid_to_index) {
  std::size_t count = 0;

  bool ok = supabase_get_csv(
    sb, "devices", "select=id,owner_id,protocol,name&order=id",
    [&](const CsvParser &row) {
      auto it = uuid_to_index.find(row.get("owner_id"));
      if (it == uuid_to_index.end()) {
        return;  // owner inactive or unknown
      }
      User &owner = us[it->second];

      std::int64_t device_id = 0;
      if (!parse_database_id(row.get("id"), device_id)) {
        Log::warn("Skipping device '%s' with invalid id", row.get("name").c_str());
        return;
      }

      Protocol proto;
      if (!parse_protocol(row.get("protocol").c_str(), proto)) {
        Log::warn("Skipping device '%s' of user %lld: unknown protocol",
                  row.get("name").c_str(),
                  static_cast<long long>(owner.id()));
        return;
      }

      Device d;
      d.set_id(device_id);
      d.set_name(row.get("name"));
      d.set_protocol(proto);
      owner.devices().push_back(std::move(d));
      ++count;
    });
  if (!ok) {
    return false;
  }
  Log::info("Fetched %u devices", (unsigned)count);
  return true;
}

bool load_from_supabase() {
  std::vector<User> fresh;
  std::map<std::string, std::size_t> uuid_to_index;

  if (!fetch_users(supabase, fresh, uuid_to_index)) {
    return false;
  }
  if (!fetch_devices(supabase, fresh, uuid_to_index)) {
    return false;
  }

  users = std::move(fresh);

  for (std::size_t i = 0; i < users.size(); ++i) {
    Log::info("User %lld (%s): %u device(s)",
              static_cast<long long>(users[i].id()),
              users[i].name().c_str(), (unsigned)users[i].devices().size());
  }
  return true;
}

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
  // TODO: initialise each radio here using interfaces[i].config() pins/params.

  Log::info("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_POLL_MS);
  }
  Log::info("Wi-Fi connected");

  ssl_client.setInsecure();
  ssl_client.setTimeout(SSL_READ_TIMEOUT_S);
  ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  init_supabase(supabase, ssl_client);

  if (!load_from_supabase()) {
    Log::error("Failed to load users/devices from Supabase");
  }

  start_tasks();
}

// All work happens in the tasks; remove the Arduino loop task.
void loop() {
  vTaskDelete(nullptr);
}
