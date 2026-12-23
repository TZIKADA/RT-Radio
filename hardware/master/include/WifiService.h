#pragma once

#include "Config.h"
#include "Logger.h"

#include <WiFi.h>

class Wifi {
public:
  bool connect() {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    const unsigned long start = millis();
    while (!is_connected()) {
      if (millis() - start >= WIFI_TIMEOUT_MS) {
        Log::error("WiFi: could not connect to %s", WIFI_SSID);
        return false;
      }
      delay(WIFI_POLL_MS);
    }
    return true;
  }

  bool is_connected() const { return WiFi.status() == WL_CONNECTED; }
};
