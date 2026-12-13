// =======
// Imports
// =======
#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// =============
// Configuration
// =============
#define WIFI_SSID ""
#define WIFI_PASSWORD ""

#define SUPABASE_URL ""
#define SUPABASE_API_KEY ""

// ====
// Data
// ====
enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};

class LoraMsgBuf {
public:
  double freq_mhz() const noexcept { return freq_mhz_; }
  void set_freq_mhz(double freq_mhz) noexcept { freq_mhz_ = freq_mhz; }

  int baud() const noexcept { return baud_; }
  void set_baud(int baud) noexcept { baud_ = baud; }

  int spreading_factor() const noexcept { return spreading_factor_; }
  void set_spreading_factor(int spreading_factor) noexcept {
    spreading_factor_ = spreading_factor;
  }

  const std::string &payload() const noexcept { return payload_; }
  void set_payload(std::string payload) { payload_ = std::move(payload); }

private:
  double freq_mhz_{};
  int baud_{};
  int spreading_factor_{};
  std::string payload_{};
};

class Device {
public:
  int id() const noexcept { return id_; }
  void set_id(int id) noexcept { id_ = id; }

  int owner_id() const noexcept { return owner_id_; }
  void set_owner_id(int owner_id) noexcept { owner_id_ = owner_id; }

  const std::string &name() const noexcept { return name_; }
  void set_name(std::string name) { name_ = std::move(name); }

  Protocol protocol() const noexcept { return protocol_; }
  void set_protocol(Protocol protocol) noexcept { protocol_ = protocol; }

private:
  int id_{};
  int owner_id_{};
  std::string name_{};
  Protocol protocol_{};
};

class Interface {
public:
  const std::vector<Device> &queue() const noexcept { return queue_; }
  std::vector<Device> &queue() noexcept { return queue_; }

  std::size_t current() const noexcept { return current_; }
  void set_current(std::size_t current) noexcept { current_ = current; }

  const LoraMsgBuf &msg_buf() const noexcept { return msg_buf_; }
  LoraMsgBuf &msg_buf() noexcept { return msg_buf_; }
  void set_msg_buf(LoraMsgBuf msg_buf) { msg_buf_ = std::move(msg_buf); }

  const std::chrono::system_clock::time_point &msg_start() const noexcept {
    return msg_start_;
  }
  void set_msg_start(std::chrono::system_clock::time_point msg_start) noexcept {
    msg_start_ = msg_start;
  }

private:
  std::vector<Device> queue_{};
  std::size_t current_{};
  LoraMsgBuf msg_buf_{};
  std::chrono::system_clock::time_point msg_start_{};
};

class User {
public:
  int id() const noexcept { return id_; }
  void set_id(int id) noexcept { id_ = id; }

  const std::string &name() const noexcept { return name_; }
  void set_name(std::string name) { name_ = std::move(name); }

  const std::vector<Device> &devices() const noexcept { return devices_; }
  std::vector<Device> &devices() noexcept { return devices_; }

private:
  int id_{};
  std::string name_{};
  std::vector<Device> devices_{};
};

struct SupabaseClient {
  String url;
  String apiKey;
  String authToken;
  String restPath;
  WiFiClientSecure *ssl;
};

SupabaseClient supabase;

void initSupabase(SupabaseClient &sb, WiFiClientSecure &client) {
  sb.url = SUPABASE_URL;
  sb.apiKey = SUPABASE_API_KEY;
  sb.authToken = SUPABASE_AUTH_TOKEN;
  sb.restPath = SUPABASE_REST_PATH;
  sb.ssl = &client;
}

int setup() {
  Serial.begin(115200);

  // Connect to Wi-Fi
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Connecting to Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) {
    Serial.print(".");
    delay(300);
  }
  Serial.println();

  // Configure SSL client
  ssl_client.setInsecure();
  ssl_client.setConnectionTimeout(1000);
  ssl_client.setHandshakeTimeout(5);

  initSupabase(supabase, ssl_client);
}

int loop() { return 0; }
