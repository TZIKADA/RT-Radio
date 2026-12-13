#pragma once

#include <Arduino.h>
#include <ArduinoJson.h> // v7.x
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include "config.h"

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

inline void initSupabase(SupabaseClient &sb, WiFiClientSecure &client) {
  sb.url = SUPABASE_URL;
  sb.apiKey = SUPABASE_API_KEY;
  sb.authToken = String(SUPABASE_AUTH_TOKEN).length() ? SUPABASE_AUTH_TOKEN
                                                      : SUPABASE_API_KEY;
  sb.restPath = SUPABASE_REST_PATH;
  sb.ssl = &client;
}

// Performs GET {url}{restPath}/{table}?{query} and parses the JSON array
// response into `doc`, keeping only the fields allowed by `filter`.
inline bool supabaseGet(SupabaseClient &sb, const String &table,
                        const String &query, JsonDocument &filter,
                        JsonDocument &doc) {
  String endpoint = sb.url + sb.restPath + "/" + table;
  if (query.length()) {
    endpoint += "?" + query;
  }

  HTTPClient http;
  http.useHTTP10(true); // avoids chunked encoding so the stream parses cleanly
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
