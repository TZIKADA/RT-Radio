#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <vector>

#include "config.h"
#include "data.h"
#include "supabase.h"
#include "sync.h"

// Application state
SupabaseClient supabase;
WiFiClientSecure ssl_client;
std::vector<User> users;
std::vector<Interface> interfaces;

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
  ssl_client.setTimeout(10); // seconds (read timeout)
  ssl_client.setHandshakeTimeout(5);

  initSupabase(supabase, ssl_client);

  syncFromSupabase(supabase, users, interfaces);
}

void loop() {}
