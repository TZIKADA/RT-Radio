// =======
// Imports
// =======
#include <Arduino.h>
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
#define WIFI_SSID ""
#define WIFI_PASSWORD ""

#define SUPABASE_URL ""  // e.g. https://xxxx.supabase.co (no trailing slash)
#define SUPABASE_API_KEY ""
// Optional user JWT (if your RLS policies need an authenticated user).
// Leave empty to fall back to the API key.
#define SUPABASE_AUTH_TOKEN ""
#define SUPABASE_REST_PATH "/rest/v1"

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
  double freq_mhz() const noexcept {
    return freq_mhz_;
  }
  void set_freq_mhz(double freq_mhz) noexcept {
    freq_mhz_ = freq_mhz;
  }

  int baud() const noexcept {
    return baud_;
  }
  void set_baud(int baud) noexcept {
    baud_ = baud;
  }

  int spreading_factor() const noexcept {
    return spreading_factor_;
  }
  void set_spreading_factor(int spreading_factor) noexcept {
    spreading_factor_ = spreading_factor;
  }

  const std::string &payload() const noexcept {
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
  int id() const noexcept {
    return id_;
  }
  void set_id(int id) noexcept {
    id_ = id;
  }

  int owner_id() const noexcept {
    return owner_id_;
  }
  void set_owner_id(int owner_id) noexcept {
    owner_id_ = owner_id;
  }

  const std::string &name() const noexcept {
    return name_;
  }
  void set_name(std::string name) {
    name_ = std::move(name);
  }

  Protocol protocol() const noexcept {
    return protocol_;
  }
  void set_protocol(Protocol protocol) noexcept {
    protocol_ = protocol;
  }

private:
  int id_{};
  int owner_id_{};
  std::string name_{};
  Protocol protocol_{};
};

class Interface {
public:
  const std::vector<Device> &queue() const noexcept {
    return queue_;
  }
  std::vector<Device> &queue() noexcept {
    return queue_;
  }

  std::size_t current() const noexcept {
    return current_;
  }
  void set_current(std::size_t current) noexcept {
    current_ = current;
  }

  const LoraMsgBuf &msg_buf() const noexcept {
    return msg_buf_;
  }
  LoraMsgBuf &msg_buf() noexcept {
    return msg_buf_;
  }
  void set_msg_buf(LoraMsgBuf msg_buf) {
    msg_buf_ = std::move(msg_buf);
  }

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
  int id() const noexcept {
    return id_;
  }
  void set_id(int id) noexcept {
    id_ = id;
  }

  const std::string &name() const noexcept {
    return name_;
  }
  void set_name(std::string name) {
    name_ = std::move(name);
  }

  const std::vector<Device> &devices() const noexcept {
    return devices_;
  }
  std::vector<Device> &devices() noexcept {
    return devices_;
  }

private:
  int id_{};
  std::string name_{};
  std::vector<Device> devices_{};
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

// Application state
std::vector<User> users;
std::vector<Interfaces> interfaces;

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

// Rebuild the interface's device queue from all users' devices.
void rebuildQueue(Interface &in, const std::vector<User> &us) {
  in.queue().clear();
  for (const User &u : us) {
    for (const Device &d : u.devices()) {
      in.queue().push_back(d);
    }
  }
  if (in.current() >= in.queue().size()) {
    in.set_current(0);
  }
}

bool syncFromSupabase() {
  std::vector<User> fresh;
  std::map<std::string, std::size_t> uuidToIndex;

  if (!fetchUsers(supabase, fresh, uuidToIndex)) {
    return false;
  }
  if (!fetchDevices(supabase, fresh, uuidToIndex)) {
    return false;
  }

  users = std::move(fresh);
  rebuildQueue(iface, users);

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
  ssl_client.setTimeout(10);  // seconds (read timeout)
  ssl_client.setHandshakeTimeout(5);

  initSupabase(supabase, ssl_client);

  syncFromSupabase();
  lastSyncMs = millis();
}

void loop() {
}
