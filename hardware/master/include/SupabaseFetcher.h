#pragma once

#include "Config.h"
#include "Logger.h"
#include "User.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include <strings.h>

#include <cstddef>
#include <string>
#include <vector>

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
      Log::info("User %llu (%s): %u device(s)", (unsigned long long)user.id(),
                user.name().c_str(), (unsigned)user.devices().size());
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
