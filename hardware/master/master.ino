#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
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

// =============
// Configuration
// =============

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

constexpr InterfaceHardwareConfig ADVERTISER_INTERFACE_HARDWARE_CONFIGS[] = {
    {"news_interface", 21, 22, 25, 26},
};
constexpr InterfaceHardwareConfig MANAGER_INTERFACE_HARDWARE_CONFIGS[] = {
    {"listener_interface_1", 27, 32, 33, 35},
    {"listener_interface_2", 4, 13, 14, 34},
};

constexpr std::size_t ADVERTISER_INTERFACE_COUNT =
    std::size(ADVERTISER_INTERFACE_HARDWARE_CONFIGS);
constexpr std::size_t MANAGER_INTERFACE_COUNT =
    std::size(MANAGER_INTERFACE_HARDWARE_CONFIGS);

constexpr ConfigLoRa_t SHARED_INTERFACE_SOFTWARE_CONFIG = {
    .bandwidth = 125000,
    .spreadingFactor = 7,
    .codingRate = 5,
    .syncWord = RADIOLIB_LORA_SYNC_WORD_PRIVATE,
    .power = 14,
    .preambleLength = 8,
};

