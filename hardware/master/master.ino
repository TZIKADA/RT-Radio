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
//   8. Message composition  MessageType, WakeupScope, Message
//   9. Global state
//  10. Initialization       initInterfaces, initSupabase
//  11. Supabase access      supabaseGetCsv
//  12. Data loading         parseProtocol, fetchUsers, fetchDevices,
//                           loadFromSupabase
//  13. Tasks                communicationTask, dataControlTask, startTasks
//  14. Arduino entry points setup, loop
//
// NOTE: every class/struct must be defined above the first free function (9).
// The Arduino preprocessor inserts auto-generated function prototypes before
// the first function, so a type defined after it can't be used in a signature.

// =======
// Imports
// =======
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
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
// printf-style, e.g. Log::info("Fetched %u users", (unsigned)n);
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
// Users and devices are loaded from the database. Both are identified in
// memory by their index (a device by its position in its owner's list).
enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class Device {
public:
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

  std::chrono::milliseconds avg_msg_duration() const {
    return avg_msg_duration_;
  }
  void set_avg_msg_duration(std::chrono::milliseconds d) {
    avg_msg_duration_ = d;
  }

  // Folds a newly measured message duration into the average:
  //   avg = (avg * 3 + sample) / 4
  // The first sample seeds the average directly so it isn't dragged toward 0.
  void record_msg_duration(std::chrono::milliseconds sample) {
    if (avg_msg_duration_ == std::chrono::milliseconds::zero()) {
      avg_msg_duration_ = sample;
    } else {
      avg_msg_duration_ = (avg_msg_duration_ * 3 + sample) / 4;
    }
  }

private:
  std::string name_{};
  Protocol protocol_{};
  std::chrono::milliseconds avg_msg_duration_{};
};

class User {
public:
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

  std::chrono::milliseconds total_avg_msg_duration() const {
    std::chrono::milliseconds total{ 0 };
    for (const Device &device : devices_) {
      total += device.avg_msg_duration();
    }
    return total;
  }

private:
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

  const std::string &payload() const {
    return payload_;
  }
  void set_payload(std::string payload) {
    payload_ = std::move(payload);
  }

  // Indices into the global `users` vector; assigned at runtime, not config.
  const std::vector<std::size_t> &assigned_users() const {
    return assigned_users_;
  }
  std::vector<std::size_t> &assigned_users() {
    return assigned_users_;
  }

  std::chrono::milliseconds total_avg_msg_duration(
    const std::vector<User> &all_users) const {
    std::chrono::milliseconds total{ 0 };
    for (std::size_t user_index : assigned_users_) {
      if (user_index < all_users.size()) {
        total += all_users[user_index].total_avg_msg_duration();
      }
    }
    return total;
  }

  std::chrono::steady_clock::time_point msg_start() const {
    return msg_start_;
  }

  void start_message_clock() {
    msg_start_ = std::chrono::steady_clock::now();
  }

  void finish_message_clock(Device &device) {
    const auto now = std::chrono::steady_clock::now();
    device.record_msg_duration(
      std::chrono::duration_cast<std::chrono::milliseconds>(now - msg_start_));
    msg_start_ = now;
  }

  // Returns true (and logs a warning) if the current message has been in
  // flight longer than MSG_TIMEOUT. Stateless: logs on every call while over.
  bool msg_timed_out() const {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - msg_start_);
    if (elapsed <= MSG_TIMEOUT) {
      return false;
    }
    Log::warn("%s: message timed out (%ld ms elapsed, limit %ld ms)",
              config_.name, (long)elapsed.count(), (long)MSG_TIMEOUT.count());
    return true;
  }

private:
  InterfaceConfig config_{};
  std::string payload_{};
  std::vector<std::size_t> assigned_users_{};
  std::chrono::steady_clock::time_point msg_start_{};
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

  explicit CsvParser(RowHandler onRow)
    : on_row_(std::move(onRow)) {}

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
  String apiKey;
  String authToken;
  String restPath;
  WiFiClientSecure *ssl;
};

// ===================
// Messages
// ========
enum class MessageType : std::uint8_t {
  News = 0x01,
  Wakeup = 0x02,
};

enum class WakeupScope : std::uint8_t {
  User = 0x01,
  Devices = 0x02,
};

class Message {
public:
  // News layout:
  //   [type][frequency Hz: u32][monitor device ID: u64][device IDs: u64...]
  // The monitor is always the stable first participant. The final listed
  // device returns to the monitor; the monitor is not repeated in the list.
  // The same bytes can be sent on either the global or local News channel.
  bool compose_news(
    std::uint32_t frequency_hz, std::uint64_t monitor_device_id,
    const std::vector<std::uint64_t> &ordered_device_ids) {
    bytes_.clear();
    if (frequency_hz == 0 || monitor_device_id == 0 || !valid_device_ids(ordered_device_ids, monitor_device_id)) {
      return false;
    }

    bytes_.reserve(1 + sizeof(std::uint32_t) + sizeof(std::uint64_t) * (1 + ordered_device_ids.size()));
    bytes_.push_back(static_cast<std::uint8_t>(MessageType::News));
    append_u32_be(bytes_, frequency_hz);
    append_u64_be(bytes_, monitor_device_id);
    for (std::uint64_t device_id : ordered_device_ids) {
      append_u64_be(bytes_, device_id);
    }
    return true;
  }

  // User-wide Wakeup layout:
  //   [type][scope = User][user ID: u64]
  bool compose_user_wakeup(std::uint64_t user_id) {
    bytes_.clear();
    if (user_id == 0) {
      return false;
    }

    bytes_.reserve(2 + sizeof(std::uint64_t));
    bytes_.push_back(static_cast<std::uint8_t>(MessageType::Wakeup));
    bytes_.push_back(static_cast<std::uint8_t>(WakeupScope::User));
    append_u64_be(bytes_, user_id);
    return true;
  }

  // Device-targeted Wakeup layout:
  //   [type][scope = Devices][device IDs: u64...]
  // The payload length determines the number of IDs; no count field is needed.
  bool compose_device_wakeup(
    const std::vector<std::uint64_t> &device_ids) {
    bytes_.clear();
    if (device_ids.empty() || !valid_device_ids(device_ids, 0)) {
      return false;
    }

    bytes_.reserve(2 + sizeof(std::uint64_t) * device_ids.size());
    bytes_.push_back(static_cast<std::uint8_t>(MessageType::Wakeup));
    bytes_.push_back(static_cast<std::uint8_t>(WakeupScope::Devices));
    for (std::uint64_t device_id : device_ids) {
      append_u64_be(bytes_, device_id);
    }
    return true;
  }

  const std::vector<std::uint8_t> &data() const {
    return bytes_;
  }

  void clear() {
    bytes_.clear();
  }

private:
  static void append_u32_be(std::vector<std::uint8_t> &out,
                            std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
  }

  static void append_u64_be(std::vector<std::uint8_t> &out,
                            std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
  }

  static bool valid_device_ids(
    const std::vector<std::uint64_t> &device_ids,
    std::uint64_t excluded_id) {
    for (std::size_t i = 0; i < device_ids.size(); ++i) {
      const std::uint64_t id = device_ids[i];
      if (id == 0 || id == excluded_id || std::find(device_ids.begin(), device_ids.begin() + i, id) != device_ids.begin() + i) {
        return false;
      }
    }
    return true;
  }

  std::vector<std::uint8_t> bytes_{};
};

std::chrono::milliseconds scale_duration_to_sf(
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
void initInterfaces() {
  for (std::size_t i = 0; i < INTERFACE_COUNT; ++i) {
    interfaces[i].configure(INTERFACE_CONFIGS[i]);
  }
}

void initSupabase(SupabaseClient &sb, WiFiClientSecure &client) {
  sb.url = SUPABASE_URL;
  sb.apiKey = SUPABASE_API_KEY;
  sb.authToken = String(SUPABASE_AUTH_TOKEN).length() ? SUPABASE_AUTH_TOKEN
                                                      : SUPABASE_API_KEY;
  sb.restPath = SUPABASE_REST_PATH;
  sb.ssl = &client;
}

// ===============
// Supabase access
// ===============
// Performs GET {url}{restPath}/{table}?{query} as CSV and streams the response
// through a CsvParser, calling `onRow` once per data row.
bool supabaseGetCsv(SupabaseClient &sb, const String &table,
                    const String &query, const CsvParser::RowHandler &onRow) {
  String endpoint = sb.url + sb.restPath + "/" + table;
  if (query.length()) {
    endpoint += "?" + query;
  }

  HTTPClient http;
  http.useHTTP10(true);  // avoids chunked encoding so the body streams raw
  if (!http.begin(*sb.ssl, endpoint)) {
    Log::error("HTTP begin failed: %s", endpoint.c_str());
    return false;
  }
  http.addHeader("apikey", sb.apiKey);
  http.addHeader("Authorization", "Bearer " + sb.authToken);
  http.addHeader("Accept", "text/csv");

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Log::error("GET %s failed: %d", table.c_str(), code);
    Log::error("Response body: %s", http.getString().c_str());
    http.end();
    return false;
  }

  CsvParser parser(onRow);
  WiFiClient &stream = http.getStream();
  const unsigned long idleLimitMs = SSL_READ_TIMEOUT_S * 1000UL;
  unsigned long lastDataMs = millis();
  uint8_t buf[256];

  while (http.connected() || stream.available()) {
    int n = stream.read(buf, sizeof(buf));
    if (n <= 0) {
      if (millis() - lastDataMs > idleLimitMs) {
        Log::error("GET %s timed out", table.c_str());
        http.end();
        return false;
      }
      delay(1);
      continue;
    }
    lastDataMs = millis();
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
static bool parseProtocol(const char *raw, Protocol &out) {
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

// Fetch active users, ordered by database id; a user is identified in memory by
// its index in `out`. `uuidToIndex` maps auth uuid -> that index, which is
// needed to join devices.owner_id (a uuid) back to its user.
bool fetchUsers(SupabaseClient &sb, std::vector<User> &out,
                std::map<std::string, std::size_t> &uuidToIndex) {
  out.clear();
  uuidToIndex.clear();

  bool ok = supabaseGetCsv(
    sb, "users", "select=uuid,name&active=eq.true&order=id",
    [&](const CsvParser &row) {
      User u;
      u.set_name(row.get("name"));
      uuidToIndex[row.get("uuid")] = out.size();
      out.push_back(std::move(u));
    });
  if (!ok) {
    return false;
  }
  Log::info("Fetched %u users", (unsigned)out.size());
  return true;
}

bool fetchDevices(SupabaseClient &sb, std::vector<User> &us,
                  const std::map<std::string, std::size_t> &uuidToIndex) {
  std::size_t count = 0;

  bool ok = supabaseGetCsv(
    sb, "devices", "select=owner_id,protocol,name&order=id",
    [&](const CsvParser &row) {
      auto it = uuidToIndex.find(row.get("owner_id"));
      if (it == uuidToIndex.end()) {
        return;  // owner inactive or unknown
      }
      User &owner = us[it->second];

      Protocol proto;
      if (!parseProtocol(row.get("protocol").c_str(), proto)) {
        Log::warn("Skipping device '%s' of user %u: unknown protocol",
                  row.get("name").c_str(), (unsigned)it->second);
        return;
      }

      Device d;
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

bool loadFromSupabase() {
  std::vector<User> fresh;
  std::map<std::string, std::size_t> uuidToIndex;

  if (!fetchUsers(supabase, fresh, uuidToIndex)) {
    return false;
  }
  if (!fetchDevices(supabase, fresh, uuidToIndex)) {
    return false;
  }

  users = std::move(fresh);

  for (std::size_t i = 0; i < users.size(); ++i) {
    Log::info("User %u (%s): %u device(s)", (unsigned)i,
              users[i].name().c_str(), (unsigned)users[i].devices().size());
  }
  return true;
}

// =====
// Tasks
// =====
void communicationTask(void *) {
  for (;;) {
    // TODO: state logging, LoRa activation.
    vTaskDelay(pdMS_TO_TICKS(COMM_LOOP_DELAY_MS));
  }
}

void dataControlTask(void *) {
  for (;;) {
    // TODO: load balancing, queuing, device settings.
    vTaskDelay(pdMS_TO_TICKS(DATA_LOOP_DELAY_MS));
  }
}

void startTasks() {
  if (xTaskCreatePinnedToCore(communicationTask, "communication",
                              COMM_TASK_STACK_BYTES, nullptr,
                              COMM_TASK_PRIORITY, nullptr,
                              COMM_TASK_CORE)
      != pdPASS) {
    Log::error("Failed to start communication task");
  }
  if (xTaskCreatePinnedToCore(dataControlTask, "data_control",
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

  initInterfaces();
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

  initSupabase(supabase, ssl_client);

  if (!loadFromSupabase()) {
    Log::error("Failed to load users/devices from Supabase");
  }

  startTasks();
}

// All work happens in the tasks; remove the Arduino loop task.
void loop() {
  vTaskDelete(nullptr);
}
