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
#include <cmath>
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

// --- Radio interfaces ---

struct InterfaceHardwareConfig {
  const char *name;
  int pin_cs;
  int pin_dio0;
  int pin_rst;
  int pin_dio1;
};

constexpr InterfaceHardwareConfig NEWS_INTERFACE_HARDWARE_CONFIGS[] = {
  { "radio_a", 21, 22, 25, 26 },
};
constexpr InterfaceHardwareConfig MANAGED_INTERFACE_HARDWARE_CONFIGS[] = {
  { "radio_b", 27, 32, 33, 35 },
  { "radio_c", 4, 13, 14, 34 },
};
constexpr std::size_t NEWS_INTERFACE_COUNT =
  std::size(NEWS_INTERFACE_HARDWARE_CONFIGS);
constexpr std::size_t MANAGED_INTERFACE_COUNT =
  std::size(MANAGED_INTERFACE_HARDWARE_CONFIGS);
static_assert(NEWS_INTERFACE_COUNT >= 1 && MANAGED_INTERFACE_COUNT >= 1,
              "At least one news and one managed interface are needed.");

// The first frequency of each list is the default of its interfaces. News
// interfaces step through the news list; managed interfaces step to the next
// managed frequency when they notice errors.
constexpr uint32_t NEWS_FREQUENCIES_HZ[] = { 868100000, 868300000, 868500000 };
constexpr uint32_t MANAGED_FREQUENCIES_HZ[] = {
  867100000,
  867300000,
  867500000,
  867700000,
};
static_assert(std::size(NEWS_FREQUENCIES_HZ) >= 1
                && std::size(MANAGED_FREQUENCIES_HZ) >= 1,
              "Both frequency lists need at least one frequency.");

using InterfaceSoftwareConfig = ConfigLoRa_t;

constexpr InterfaceSoftwareConfig SHARED_INTERFACE_SOFTWARE_CONFIG = {
  .bandwidth = 125000,
  .spreadingFactor = 7,
  .codingRate = 5,
  .syncWord = RADIOLIB_LORA_SYNC_WORD_PRIVATE,
  .power = 14,
  .preambleLength = 8,
};

// --- Status tracking and balancing ---

constexpr unsigned int LOAD_SMOOTHING_FACTOR = 10;
constexpr unsigned int MAX_FAILED_COUNT = 3;
constexpr std::chrono::milliseconds RESPONSE_TIMEOUT{ 5000 };
constexpr float MIN_LOAD_STD_IMPROVEMENT_MS = 100.0f;

// --- Tasks ---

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
  template<typename... Args>
  static void info(const char *fmt, Args... args) {
    write(LogLevel::Info, "INFO", fmt, args...);
  }

  template<typename... Args>
  static void warn(const char *fmt, Args... args) {
    write(LogLevel::Warn, "WARN", fmt, args...);
  }

  template<typename... Args>
  static void error(const char *fmt, Args... args) {
    write(LogLevel::Error, "ERROR", fmt, args...);
  }

private:
  template<typename... Args>
  static void write(LogLevel level, const char *tag, const char *fmt,
                    Args... args) {
    if (level < LOG_LEVEL) {
      return;
    }
    char buffer[LOG_BUFFER_SIZE];
    snprintf(buffer, sizeof(buffer), fmt, args...);
    Serial.printf("[%s] %s\n", tag, buffer);
  }
};

// Tracks the response timer, smoothed load and failure state of one entity.
class Status {
public:
  void timer_start() {
    start_time_ = std::chrono::steady_clock::now();
  }

  std::chrono::milliseconds timer_passed() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start_time_);
  }

  bool timed_out() const {
    return timer_passed() > RESPONSE_TIMEOUT;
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

  void reset_fails() {
    failed_count_ = 0;
  }

  bool is_up() const {
    return failed_count_ < MAX_FAILED_COUNT;
  }

private:
  std::chrono::steady_clock::time_point start_time_{};
  std::chrono::milliseconds load_{};
  unsigned int failed_count_ = 0;
};

// ----------------------------------------------------------------------------
// C. Domain model
// ----------------------------------------------------------------------------

// Device, User and Interface keep a fixed pointer to their own Status in the
// status store (section D), so they stay const while their status changes.

// --- Users and devices ---

enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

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

  Status &status() const {
    return *status_;
  }

private:
  const long long id_;
  const std::string name_;
  const Protocol protocol_;
  Status *const status_;
};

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

  const std::vector<Device> &devices() const {
    return devices_;
  }

  Status &status() const {
    return *status_;
  }

  bool any_device_up() const {
    return std::any_of(
      devices_.begin(), devices_.end(),
      [](const Device &device) {
        return device.status().is_up();
      });
  }

private:
  static std::optional<Protocol> find_shared_protocol(
    const std::vector<Device> &devices) {
    // Every user has at least one device.
    const Protocol first = devices[0].protocol();
    for (const Device &device : devices) {
      if (device.protocol() != first) {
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

// --- Messages ---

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
    append_be(frequency_hz);
    append_be(monitor_device_id);
    for (long long device_id : ordered_device_ids) {
      append_be(device_id);
    }
  }

  // Users whose devices share a protocol are woken with one user-addressed
  // message; otherwise every device is addressed.
  void compose_wakeup(const User &user) {
    const bool address_user = user.shared_protocol().has_value();

    payload_.clear();
    payload_.reserve(2 + 8 * (address_user ? 1 : user.devices().size()));
    payload_.push_back(static_cast<unsigned char>(MessageType::Wakeup));
    if (address_user) {
      payload_.push_back(static_cast<unsigned char>(WakeupTarget::User));
      append_be(user.id());
    } else {
      payload_.push_back(static_cast<unsigned char>(WakeupTarget::Devices));
      for (const Device &device : user.devices()) {
        append_be(device.id());
      }
    }
  }

  const std::vector<unsigned char> &payload() const {
    return payload_;
  }

private:
  template<typename T>
  void append_be(T value) {
    const auto bits = static_cast<std::make_unsigned_t<T>>(value);
    for (int shift = (sizeof(T) - 1) * 8; shift >= 0; shift -= 8) {
      payload_.push_back(static_cast<unsigned char>(bits >> shift));
    }
  }

  std::vector<unsigned char> payload_{};
};

// --- Radio interfaces ---

class Interface {
public:
  struct SoftwareOverride {
    uint32_t frequency_hz = 0;

    void apply_to(InterfaceSoftwareConfig &config) const {
      config.frequency = frequency_hz;
    }
  };

  // Starts on the first frequency of the given list.
  template<std::size_t N>
  Interface(const InterfaceHardwareConfig &config, Status &status,
            const uint32_t (&frequencies)[N], bool news)
    : name_(config.name),
      module_(config.pin_cs, config.pin_dio0, config.pin_rst, config.pin_dio1),
      radio_(&module_),
      status_(&status),
      news_(news),
      frequencies_(std::begin(frequencies), std::end(frequencies)) {
    software_override_.frequency_hz = frequencies_.front();
  }

  Interface(const Interface &) = delete;
  Interface &operator=(const Interface &) = delete;

  int16_t init_radio() {
    return radio_.begin(effective_software_config());
  }

  void enqueue_wakeup(const User &user) {
    queue_.emplace();
    queue_.back().compose_wakeup(user);
  }

  // Announces this interface's frequency and the devices of its users, in
  // line order.
  void enqueue_news(long long monitor_device_id) {
    std::vector<long long> device_ids;
    for (const User *user : users_) {
      for (const Device &device : user->devices()) {
        device_ids.push_back(device.id());
      }
    }
    queue_.emplace();
    queue_.back().compose_news(software_override_.frequency_hz,
                               monitor_device_id, device_ids);
  }

  void send() {
    while (!queue_.empty()) {
      const std::vector<unsigned char> &payload = queue_.front().payload();
      const int16_t result = radio_.transmit(payload.data(), payload.size());

      if (result == RADIOLIB_ERR_NONE) {
        status().reset_fails();
        Log::info("%s: transmitted %u bytes", name_.c_str(),
                  (unsigned)payload.size());
      } else {
        status().failed();
        Log::error("%s: transmission failed (%d)", name_.c_str(), result);
      }
      queue_.pop();
    }
  }

  const std::vector<const User *> &users() const {
    return users_;
  }

  // Moves to the next user in line, wrapping at the end. Returns nullptr when
  // there are no users.
  const User *next_user() {
    if (users_.empty()) {
      return nullptr;
    }
    current_user_ = (current_user_ + 1) % users_.size();
    return users_[current_user_];
  }

  // Makes users() follow allocation::table, keeping the order of the users
  // that stay. Runs at the end of the line, so it leaves the current user last
  // and next_user() starts over at the first. Returns whether anything changed.
  bool apply_allocation();

  // Moves a user of this interface to the end of the line of the news
  // interface with the fewest users, in allocation::table and in both users()
  // lists. next_user() still returns the user that followed the removed one.
  void move_to_news_channel(const User &user);

  // Steps to the next frequency of this interface's list, wrapping at the end,
  // and returns it.
  uint32_t next_frequency() {
    frequency_index_ = (frequency_index_ + 1) % frequencies_.size();
    software_override_.frequency_hz = frequencies_[frequency_index_];
    return software_override_.frequency_hz;
  }

  SoftwareOverride &software_override() {
    return software_override_;
  }

  bool is_news() const {
    return news_;
  }

  Status &status() const {
    return *status_;
  }

private:
  InterfaceSoftwareConfig effective_software_config() const {
    InterfaceSoftwareConfig config = SHARED_INTERFACE_SOFTWARE_CONFIG;
    software_override_.apply_to(config);
    return config;
  }

  const std::string name_;
  Module module_;
  SX1276 radio_;
  Status *const status_;
  const bool news_;
  const std::vector<uint32_t> frequencies_;
  std::size_t frequency_index_ = 0;
  std::vector<const User *> users_{};
  std::size_t current_user_ = 0;
  std::queue<Message> queue_{};
  SoftwareOverride software_override_{};
};

// ----------------------------------------------------------------------------
// D. Global runtime state
// ----------------------------------------------------------------------------

// Entities keep pointers into these stores, so they are sized once while the
// users are fetched and never resized afterwards.
namespace statuses {
std::vector<Status> user_store;
std::vector<Status> device_store;
std::array<Status, NEWS_INTERFACE_COUNT> news_interface_store;
std::array<Status, MANAGED_INTERFACE_COUNT> managed_interface_store;
}  // namespace statuses

std::vector<User> users;

namespace allocation {
std::unordered_map<const User *, Interface *> table;
}  // namespace allocation

namespace hardware {
// Interface cannot be copied or moved, so each one is built in place.
template<std::size_t N, std::size_t M, std::size_t... Is>
std::array<Interface, N> make_interfaces(
  const InterfaceHardwareConfig (&configs)[N], std::array<Status, N> &stores,
  const uint32_t (&frequencies)[M], bool news, std::index_sequence<Is...>) {
  return { { Interface(configs[Is], stores[Is], frequencies, news)... } };
}

template<std::size_t N, std::size_t M>
std::array<Interface, N> make_interfaces(
  const InterfaceHardwareConfig (&configs)[N], std::array<Status, N> &stores,
  const uint32_t (&frequencies)[M], bool news) {
  return make_interfaces(configs, stores, frequencies, news,
                         std::make_index_sequence<N>{});
}

std::array<Interface, NEWS_INTERFACE_COUNT> news_interfaces = make_interfaces(
  NEWS_INTERFACE_HARDWARE_CONFIGS, statuses::news_interface_store,
  NEWS_FREQUENCIES_HZ, true);

std::array<Interface, MANAGED_INTERFACE_COUNT> managed_interfaces =
  make_interfaces(MANAGED_INTERFACE_HARDWARE_CONFIGS,
                  statuses::managed_interface_store, MANAGED_FREQUENCIES_HZ,
                  false);
}  // namespace hardware

namespace network {
WiFiClientSecure ssl_client;
}  // namespace network

// Defined here because they use the globals above.
bool Interface::apply_allocation() {
  const auto stays = [this](const User *user) {
    const auto allocated = allocation::table.find(user);
    return allocated != allocation::table.end() && allocated->second == this;
  };

  const auto kept_end =
    std::stable_partition(users_.begin(), users_.end(), stays);
  bool changed = kept_end != users_.end();
  users_.erase(kept_end, users_.end());

  for (const auto &[user, interface] : allocation::table) {
    if (interface == this
        && std::find(users_.begin(), users_.end(), user) == users_.end()) {
      users_.push_back(user);
      changed = true;
    }
  }

  current_user_ = users_.empty() ? 0 : users_.size() - 1;
  return changed;
}

void Interface::move_to_news_channel(const User &user) {
  Interface &news = *std::min_element(
    hardware::news_interfaces.begin(), hardware::news_interfaces.end(),
    [](const Interface &a, const Interface &b) {
      return a.users_.size() < b.users_.size();
    });
  allocation::table[&user] = &news;
  news.users_.push_back(&user);

  const auto removed = std::find(users_.begin(), users_.end(), &user);
  const auto position = static_cast<std::size_t>(removed - users_.begin());
  users_.erase(removed);
  if (position <= current_user_ && !users_.empty()) {
    current_user_ = (current_user_ + users_.size() - 1) % users_.size();
  }
}

// ----------------------------------------------------------------------------
// E. Load balancer
// ----------------------------------------------------------------------------

class LoadBalancer {
public:
  // Rebalances a private copy of the global allocation and publishes it only
  // if it is an improvement. Returns whether it was published.
  bool rebalance() {
    read_state();
    balance();
    if (!is_improvement()) {
      return false;
    }
    write_state();
    return true;
  }

private:
  void read_state() {
    table_ = allocation::table;
  }

  void write_state() {
    allocation::table = table_;
  }

  std::chrono::milliseconds allocated_load(const Interface &interface) const {
    std::chrono::milliseconds total{};
    for (const auto &[user, allocated_interface] : table_) {
      if (allocated_interface == &interface) {
        total += user->status().load();
      }
    }
    return total;
  }

  // True when the global allocation still has users on a news interface, which
  // the table always empties, or when the table spreads load across the
  // managed interfaces noticeably better than the current state does.
  bool is_improvement() const {
    const bool news_used = std::any_of(
      allocation::table.begin(), allocation::table.end(),
      [](const auto &entry) {
        return entry.second->is_news();
      });
    if (news_used) {
      return true;
    }

    const float state_std = load_std(
      [](const Interface &interface) {
        return interface.status().load();
      });
    const float table_std = load_std(
      [this](const Interface &interface) {
        return allocated_load(interface);
      });
    return state_std - table_std > MIN_LOAD_STD_IMPROVEMENT_MS;
  }

  // News interfaces carry no users in the table, so this places every user that
  // is missing from it or on a news interface, then moves users from the most
  // to the least loaded managed interface for as long as that lowers the
  // standard deviation of the managed interface loads.
  void balance() {
    std::vector<const User *> unallocated;
    for (const User &user : users) {
      const auto allocated = table_.find(&user);
      if (allocated == table_.end() || allocated->second->is_news()) {
        unallocated.push_back(&user);
      }
    }
    std::sort(unallocated.begin(), unallocated.end(),
              [](const User *a, const User *b) {
                return a->status().load() > b->status().load();
              });
    for (const User *user : unallocated) {
      table_[user] = least_and_most_loaded().first;
    }

    for (;;) {
      const auto [least, most] = least_and_most_loaded();
      const auto gap = allocated_load(*most) - allocated_load(*least);

      // Moving a user of load x helps only if x < gap, and helps most when x
      // is closest to gap / 2. Both are covered by |gap - 2x| < gap.
      const User *best = nullptr;
      auto best_error = gap;
      for (const auto &[user, interface] : table_) {
        const auto error = std::chrono::abs(gap - user->status().load() * 2);
        if (interface == most && error < best_error) {
          best = user;
          best_error = error;
        }
      }
      if (best == nullptr) {
        return;
      }
      table_[best] = least;
    }
  }

  std::pair<Interface *, Interface *> least_and_most_loaded() const {
    return std::minmax_element(
      hardware::managed_interfaces.begin(), hardware::managed_interfaces.end(),
      [this](const Interface &a, const Interface &b) {
        return allocated_load(a) < allocated_load(b);
      });
  }

  // Standard deviation of the managed interface loads, in milliseconds.
  template<typename LoadOf>
  static float load_std(LoadOf load_of) {
    std::array<float, MANAGED_INTERFACE_COUNT> loads{};
    std::size_t next = 0;
    for (const Interface &interface : hardware::managed_interfaces) {
      loads[next++] = load_of(interface).count();
    }

    float mean = 0;
    for (float load : loads) {
      mean += load;
    }
    mean /= loads.size();

    float variance = 0;
    for (float load : loads) {
      variance += (load - mean) * (load - mean);
    }
    return std::sqrt(variance / loads.size());
  }

  std::unordered_map<const User *, Interface *> table_{};
};

// ----------------------------------------------------------------------------
// F. Supabase backend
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

// A failed fetch leaves users empty (reboot to retry).
void init_users() {
  JsonDocument response;
  if (!supabase_fetch_json_array(
        "users",
        "select=id,name,devices(id,protocol,name)&active=eq.true&order=id&devices.order=id",
        response)) {
    Log::error("Failed to load users/devices from Supabase");
    return;
  }

  const JsonArray rows = response.as<JsonArray>();

  std::size_t device_total = 0;
  for (JsonObject row : rows) {
    device_total += row["devices"].as<JsonArray>().size();
  }
  statuses::user_store.resize(rows.size());
  statuses::device_store.resize(device_total);
  users.reserve(rows.size());

  std::size_t next_device_status = 0;
  for (JsonObject row : rows) {
    std::vector<Device> devices;
    for (JsonObject device_row : row["devices"].as<JsonArray>()) {
      devices.emplace_back(device_row["id"] | 0LL,
                           parse_protocol(device_row["protocol"] | ""),
                           std::string(device_row["name"] | ""),
                           statuses::device_store[next_device_status++]);
    }

    users.emplace_back(row["id"] | 0LL, std::string(row["name"] | ""),
                       std::move(devices), statuses::user_store[users.size()]);
  }

  Log::info("Fetched %u users with %u devices",
            (unsigned)users.size(), (unsigned)device_total);
  for (const User &user : users) {
    Log::info("User %lld (%s): %u device(s)",
              user.id(), user.name().c_str(),
              (unsigned)user.devices().size());
  }
}

// ----------------------------------------------------------------------------
// G. Tasks and Arduino entry points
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

  Log::info("Configured %u news and %u managed LoRa interface(s)",
            (unsigned)hardware::news_interfaces.size(),
            (unsigned)hardware::managed_interfaces.size());

  Log::info("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_POLL_MS);
  }
  Log::info("Wi-Fi connected");

  network::ssl_client.setInsecure();
  network::ssl_client.setTimeout(HTTP_TIMEOUT_MS);
  network::ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  init_users();

  start_background_tasks();
}

void loop() {
  vTaskDelete(nullptr);
}