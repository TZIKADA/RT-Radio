// =======
// Imports
// =======
#include <ArduinoJson.h>  // v7.x
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

// =============
// Configuration
// =============
// All tunable settings live in this section.

// --- Serial ---
constexpr unsigned long SERIAL_BAUD = 115200;

// --- Wi-Fi ---
constexpr const char *WIFI_SSID = "";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;  // delay between connect checks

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
  {"lora0", 5, 4, 14, 13, 868.0, 9600, 7},
  {"lora1", 15, 16, 17, 18, 915.0, 9600, 9},
};
constexpr std::size_t INTERFACE_COUNT =
  sizeof(INTERFACE_CONFIGS) / sizeof(INTERFACE_CONFIGS[0]);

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
  double freq_mhz() const {
    return freq_mhz_;
  }
  void set_freq_mhz(double freq_mhz) {
    freq_mhz_ = freq_mhz;
  }

  int baud() const {
    return baud_;
  }
  void set_baud(int baud) {
    baud_ = baud;
  }

  int spreading_factor() const {
    return spreading_factor_;
  }
  void set_spreading_factor(int spreading_factor) {
    spreading_factor_ = spreading_factor;
  }

  const std::string &payload() const {
    return payload_;
  }
  void set_payload(std::string payload) {
    payload_ = std::move(payload);
  }

private:
  double freq_mhz_{};
  int baud_{};
  int spreading_factor_{};
  std::string payload_{};
};

class Device {
public:
  int id() const {
    return id_;
  }
  void set_id(int id) {
    id_ = id;
  }

  int owner_id() const {
    return owner_id_;
  }
  void set_owner_id(int owner_id) {
    owner_id_ = owner_id;
  }

  const std::string &name() const {
    return name_;
  }
  void set_name(std::string name) {
    name_ = std::move(name);
  }

  // The protocol this specific device actually speaks.
  Protocol protocol() const {
    return protocol_;
  }
  void set_protocol(Protocol protocol) {
    protocol_ = protocol;
  }

private:
  int id_{};
  int owner_id_{};
  std::string name_{};
  Protocol protocol_{};
};

class User {
public:
  int id() const {
    return id_;
  }
  void set_id(int id) {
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

private:
  int id_{};
  std::string name_{};
  std::vector<Device> devices_{};
};

class Interface {
public:
  // Applies a hardware config and seeds the message buffer from it.
  void configure(const InterfaceConfig &config) {
    config_ = config;
    msg_buf_.set_freq_mhz(config.freq_mhz);
    msg_buf_.set_baud(config.baud);
    msg_buf_.set_spreading_factor(config.spreading_factor);
  }

  const InterfaceConfig &config() const {
    return config_;
  }

  const LoraMsgBuf &msg_buf() const {
    return msg_buf_;
  }
  LoraMsgBuf &msg_buf() {
    return msg_buf_;
  }
  void set_msg_buf(LoraMsgBuf msg_buf) {
    msg_buf_ = std::move(msg_buf);
  }

  const std::chrono::system_clock::time_point &msg_start() const {
    return msg_start_;
  }
  void set_msg_start(std::chrono::system_clock::time_point msg_start) {
    msg_start_ = msg_start;
  }

private:
  InterfaceConfig config_{};
  LoraMsgBuf msg_buf_{};
  std::chrono::system_clock::time_point msg_start_{};
};

// ========
// Supabase
// ========
struct SupabaseClient {
  String url;
  String apiKey;
  String authToken;
  String restPath;
  WiFiClientSecure *ssl;
};

SupabaseClient supabase;
WiFiClientSecure ssl_client;

// =================
// Application state
// =================
Interface interfaces[INTERFACE_COUNT];
std::vector<User> users;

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

// Performs GET {url}{restPath}/{table}?{query} and parses the JSON array
// response into `doc`, keeping only the fields allowed by `filter`.
bool supabaseGet(SupabaseClient &sb, const String &table, const String &query,
                 JsonDocument &filter, JsonDocument &doc) {
  String endpoint = sb.url + sb.restPath + "/" + table;
  if (query.length()) {
    endpoint += "?" + query;
  }

  HTTPClient http;
  http.useHTTP10(true);  // avoids chunked encoding so the stream parses cleanly
  if (!http.begin(*sb.ssl, endpoint)) {
    Serial.println("HTTP begin failed: " + endpoint);
    return false;
  }
  http.addHeader("apikey", sb.apiKey);
  http.addHeader("Authorization", "Bearer " + sb.authToken);
  http.addHeader("Accept", "application/json");

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("GET %s failed: %d\n", table.c_str(), code);
    Serial.println(http.getString());
    http.end();
    return false;
  }

  DeserializationError err = deserializeJson(
    doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();

  if (err) {
    Serial.printf("JSON error (%s): %s\n", table.c_str(), err.c_str());
    return false;
  }
  return true;
}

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

// Fetch active users. `uuidToIndex` maps auth uuid -> index into `out`, which
// is needed because devices.owner_id is a uuid but our Device uses the int id.
bool fetchUsers(SupabaseClient &sb, std::vector<User> &out,
                std::map<std::string, std::size_t> &uuidToIndex) {
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["uuid"] = true;
  filter[0]["name"] = true;

  JsonDocument doc;
  if (!supabaseGet(sb, "users", "select=id,uuid,name&active=eq.true&order=id",
                   filter, doc)) {
    return false;
  }

  out.clear();
  uuidToIndex.clear();
  for (JsonObject row : doc.as<JsonArray>()) {
    User u;
    u.set_id(row["id"].as<int>());
    u.set_name(row["name"] | "");
    uuidToIndex[row["uuid"].as<std::string>()] = out.size();
    out.push_back(std::move(u));
  }
  Serial.printf("Fetched %u users\n", (unsigned)out.size());
  return true;
}

// Fetch devices and attach each one to its owner.
bool fetchDevices(SupabaseClient &sb, std::vector<User> &us,
                  const std::map<std::string, std::size_t> &uuidToIndex) {
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["owner_id"] = true;
  filter[0]["protocol"] = true;
  filter[0]["name"] = true;

  JsonDocument doc;
  if (!supabaseGet(sb, "devices", "select=id,owner_id,protocol,name&order=id",
                   filter, doc)) {
    return false;
  }

  std::size_t count = 0;
  for (JsonObject row : doc.as<JsonArray>()) {
    auto it = uuidToIndex.find(row["owner_id"].as<std::string>());
    if (it == uuidToIndex.end()) {
      continue;  // owner inactive or unknown
    }
    User &owner = us[it->second];

    Protocol proto;
    if (!parseProtocol(row["protocol"] | (const char *)nullptr, proto)) {
      Serial.printf("Skipping device %d: unknown protocol\n",
                    row["id"].as<int>());
      continue;
    }

    Device d;
    d.set_id(row["id"].as<int>());
    d.set_owner_id(owner.id());  // int id, not the uuid
    d.set_name(row["name"] | "");
    d.set_protocol(proto);
    owner.devices().push_back(std::move(d));
    ++count;
  }
  Serial.printf("Fetched %u devices\n", (unsigned)count);
  return true;
}

// One-time load of users and devices from Supabase (called from setup()).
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

  for (const User &u : users) {
    Serial.printf("User %d (%s): %u device(s)\n", u.id(), u.name().c_str(),
                  (unsigned)u.devices().size());
  }
  return true;
}

// =====
// Setup
// =====
void setup() {
  Serial.begin(SERIAL_BAUD);

  initInterfaces();
  Serial.printf("Configured %u LoRa interface(s)\n", (unsigned)INTERFACE_COUNT);
  // TODO: initialise each radio here using interfaces[i].config() pins/params.

  // Connect to Wi-Fi
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Connecting to Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) {
    Serial.print(".");
    delay(WIFI_POLL_MS);
  }
  Serial.println();

  // Configure SSL client
  ssl_client.setInsecure();
  ssl_client.setTimeout(SSL_READ_TIMEOUT_S);  // read timeout (seconds)
  ssl_client.setHandshakeTimeout(SSL_HANDSHAKE_TIMEOUT_S);

  initSupabase(supabase, ssl_client);

  if (!loadFromSupabase()) {
    Serial.println("Failed to load users/devices from Supabase");
  }
}

void loop() {
}
