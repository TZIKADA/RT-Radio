#pragma once

#include <RadioLib.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>

// Serial
constexpr unsigned long SERIAL_BAUD = 115200;

// WiFi
constexpr const char *WIFI_SSID = "Kinneret College";
constexpr const char *WIFI_PASSWORD = "";
constexpr unsigned long WIFI_POLL_MS = 300;
constexpr unsigned long WIFI_TIMEOUT_MS = 15000;

// Supabase
constexpr const char *SUPABASE_URL = "";
constexpr const char *SUPABASE_API_KEY = "";
constexpr const char *SUPABASE_AUTH_TOKEN = "";
constexpr unsigned long HTTP_TIMEOUT_MS = 10000;
constexpr int SSL_HANDSHAKE_TIMEOUT_S = 5;
constexpr const char *USERS_TABLE = "users";
constexpr const char *USERS_QUERY =
    "select=id,name,protocol,devices!inner(id,name)&"
    "active=eq.true&order=id&devices.order=id";

// Listeners
constexpr std::chrono::milliseconds INTERFACE_TIMEOUT{30000};

// Message queue
constexpr std::size_t MESSAGE_QUEUE_LENGTH = 15;

// Interfaces
using InterfaceConfig = std::pair<const char *, SX1276>;

inline const InterfaceConfig ADVERTISER_INTERFACES[] = {
    {"advertiser1", SX1276(new Module(21, 22, 25, 26))},
};
inline const InterfaceConfig LISTENER_INTERFACES[] = {
    {"listener1", SX1276(new Module(27, 32, 33, 35))},
    {"listener2", SX1276(new Module(4, 13, 14, 34))},
};

// Frequencies (Hz)
constexpr std::uint32_t LISTENERS_FREQUENCY_POOL[] = {
    913600000, 913800000, 914000000, 914200000, 914400000,
    914600000, 914800000, 915000000, 915200000, 915400000,
};
constexpr std::uint32_t ADVERTISERS_FREQUENCY_POOL[] = {
    915600000, 915800000, 916000000, 916200000, 916400000,
};
