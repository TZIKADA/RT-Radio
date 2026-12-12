/*
 * RT-Radio master controller for ESP32 + multiple RFM95/SX127x modules.
 *
 * The composer task owns all scheduling decisions and all registry state.
 * The publisher task owns all radio-driver calls and moves received FIN frames
 * into a bounded FreeRTOS queue. A mutex protects the radio TX buffers shared
 * by the two tasks; no task reads or edits a TX buffer without that mutex.
 *
 * Database contract follows the supplied ERD and the web client's API schema:
 *   api.users(id bigint, uuid uuid, active bool, name text)
 *   api.devices(id bigint, owner_id uuid, protocol radio_protocol, name text)
 * `users.uuid` and `devices.owner_id` both refer to auth.users.id. The database
 * diagram has no devices.active column, so an active device is one whose owner
 * is in the active users result set.
 */

#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <RadioLib.h>
#include <esp_system.h>
#include <strings.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#if __has_include("../master_config.h")
#include "../master_config.h"
#else
#include "../master_config.example.h"
#warning "Copy master_config.example.h to master_config.h and configure Wi-Fi, Supabase, TLS CA and radio pins."
#endif

#include "../rtr-scheduler.h"
#include <rtr-radio-wire.h>

#ifndef RTR_LOCAL_RADIO_COUNT
#define RTR_LOCAL_RADIO_COUNT 3
#endif

static_assert(RTR_LOCAL_RADIO_COUNT >= 2, "Need at least one controller radio and one advertisement radio.");
static_assert(RTR_LOCAL_RADIO_COUNT <= 3, "This board profile currently defines pin maps for up to three radios.");

#define RTR_DATA_RADIO_COUNT (RTR_LOCAL_RADIO_COUNT - 1)
#define RTR_ADVERTISEMENT_RADIO_INDEX RTR_DATA_RADIO_COUNT

static const uint32_t kFrequencyPoolHz[] = RTR_FREQUENCY_POOL_HZ;
static constexpr size_t kFrequencyCount =
    sizeof(kFrequencyPoolHz) / sizeof(kFrequencyPoolHz[0]);
static_assert(kFrequencyCount >= RTR_LOCAL_RADIO_COUNT,
              "Reserve at least one frequency for advertisements in addition to controller frequencies.");
static_assert(kFrequencyCount <= 255, "Frequency index is stored in an 8-bit field.");

#ifndef RTR_WIFI_CONNECT_TIMEOUT_MS
#define RTR_WIFI_CONNECT_TIMEOUT_MS 20000UL
#endif
#ifndef RTR_HTTP_TIMEOUT_MS
#define RTR_HTTP_TIMEOUT_MS 10000UL
#endif
#ifndef RTR_TURN_TIMEOUT_MS
#define RTR_TURN_TIMEOUT_MS 120000UL
#endif
#ifndef RTR_USER_TIMEOUT_MS
#define RTR_USER_TIMEOUT_MS 30000UL
#endif
#ifndef RTR_WAKEUP_TTL_MS
#define RTR_WAKEUP_TTL_MS 120000UL
#endif
#ifndef RTR_ADVERTISEMENT_TTL_MS
#define RTR_ADVERTISEMENT_TTL_MS 120000UL
#endif
#ifndef RTR_ADVERTISEMENT_HOP_MS
#define RTR_ADVERTISEMENT_HOP_MS 8000UL
#endif
#ifndef RTR_ADVERTISEMENT_REPEAT_MS
#define RTR_ADVERTISEMENT_REPEAT_MS 100UL
#endif
#ifndef RTR_ADVERTISEMENT_REFRESH_MS
#define RTR_ADVERTISEMENT_REFRESH_MS 60000UL
#endif
#ifndef RTR_REBALANCE_INTERVAL_MS
#define RTR_REBALANCE_INTERVAL_MS 5000UL
#endif
#ifndef RTR_RADIO_RETRY_MS
#define RTR_RADIO_RETRY_MS 500UL
#endif
#ifndef RTR_API_PAGE_SIZE
#define RTR_API_PAGE_SIZE 64UL
#endif
#ifndef RTR_PROTOCOL_ERROR_LIMIT
#define RTR_PROTOCOL_ERROR_LIMIT 3U
#endif
#ifndef RTR_PROTOCOL_ERROR_WINDOW_MS
#define RTR_PROTOCOL_ERROR_WINDOW_MS 10000UL
#endif

#ifndef RTR_RADIO0_CS_PIN
#define RTR_RADIO0_CS_PIN 5
#endif
#ifndef RTR_RADIO0_RST_PIN
#define RTR_RADIO0_RST_PIN 14
#endif
#ifndef RTR_RADIO0_DIO0_PIN
#define RTR_RADIO0_DIO0_PIN 4
#endif
#ifndef RTR_RADIO1_CS_PIN
#define RTR_RADIO1_CS_PIN 17
#endif
#ifndef RTR_RADIO1_RST_PIN
#define RTR_RADIO1_RST_PIN 16
#endif
#ifndef RTR_RADIO1_DIO0_PIN
#define RTR_RADIO1_DIO0_PIN 26
#endif
#ifndef RTR_RADIO2_CS_PIN
#define RTR_RADIO2_CS_PIN 27
#endif
#ifndef RTR_RADIO2_RST_PIN
#define RTR_RADIO2_RST_PIN 25
#endif
#ifndef RTR_RADIO2_DIO0_PIN
#define RTR_RADIO2_DIO0_PIN 33
#endif

// All modules share the ESP32 SPI bus. The final module is reserved for
// advertisement beacons and hops among frequencies not assigned to data radios.
static SX1276 gRadio0 = new Module(
    RTR_RADIO0_CS_PIN, RTR_RADIO0_DIO0_PIN, RTR_RADIO0_RST_PIN, RADIOLIB_NC
);
#if RTR_LOCAL_RADIO_COUNT >= 2
static SX1276 gRadio1 = new Module(
    RTR_RADIO1_CS_PIN, RTR_RADIO1_DIO0_PIN, RTR_RADIO1_RST_PIN, RADIOLIB_NC
);
#endif
#if RTR_LOCAL_RADIO_COUNT >= 3
static SX1276 gRadio2 = new Module(
    RTR_RADIO2_CS_PIN, RTR_RADIO2_DIO0_PIN, RTR_RADIO2_RST_PIN, RADIOLIB_NC
);
#endif

static SX1276 *gRadios[RTR_LOCAL_RADIO_COUNT] = {
    &gRadio0
#if RTR_LOCAL_RADIO_COUNT >= 2
    , &gRadio1
#endif
#if RTR_LOCAL_RADIO_COUNT >= 3
    , &gRadio2
#endif
};

static volatile bool gRadioPacketReceived[3] = { false, false, false };
static void IRAM_ATTR onRadio0Packet() { gRadioPacketReceived[0] = true; }
#if RTR_LOCAL_RADIO_COUNT >= 2
static void IRAM_ATTR onRadio1Packet() { gRadioPacketReceived[1] = true; }
#endif
#if RTR_LOCAL_RADIO_COUNT >= 3
static void IRAM_ATTR onRadio2Packet() { gRadioPacketReceived[2] = true; }
#endif
static void (*gRadioCallbacks[3])() = {
    onRadio0Packet
#if RTR_LOCAL_RADIO_COUNT >= 2
    , onRadio1Packet
#endif
#if RTR_LOCAL_RADIO_COUNT >= 3
    , onRadio2Packet
#endif
};

static RtrUserRecord gUsers[RTR_MAX_USERS];
static RtrDeviceRecord gDevices[RTR_MAX_DEVICES];
static RtrFrequencySlot gFrequencies[kFrequencyCount];
static RtrLocalRadio gLocalRadios[RTR_LOCAL_RADIO_COUNT];
static size_t gUserCount = 0;
static size_t gDeviceCount = 0;

static char gAdvertisementFrames[RTR_MAX_USERS][RTR_WIRE_MAX_LENGTH + 1];
static size_t gAdvertisementCount = 0;
static size_t gAdvertisementCursor = 0;
static uint32_t gAdvertisementGeneration = 0;
static uint32_t gRadioBufferGeneration[RTR_LOCAL_RADIO_COUNT] = {};
static uint32_t gNextSequence = 1;
static bool gAdvertisementDirty = true;
static uint32_t gLastAdvertisementComposeAt = 0;

static SemaphoreHandle_t gStateMutex = nullptr;
static QueueHandle_t gFinQueue = nullptr;
static TaskHandle_t gComposerTaskHandle = nullptr;
static TaskHandle_t gPublisherTaskHandle = nullptr;

struct RtrPublisherEvent {
    uint8_t frequencyIndex = 0;
    bool protocolFault = false;
    bool wakeupTransmitted = false;
    uint32_t sequence = 0;
    RtrWireFrame frame;
};

static void copyText(char *destination, size_t capacity, const char *source) {
    if (!destination || capacity == 0) return;
    if (!source) source = "";
    strncpy(destination, source, capacity - 1);
    destination[capacity - 1] = '\0';
}

static bool hasNonWhitespaceText(const char *value) {
    if (!value) return false;
    for (; *value; ++value) {
        if (*value != ' ' && *value != '\t' && *value != '\r' && *value != '\n') {
            return true;
        }
    }
    return false;
}

static bool isConfiguredText(const char *value) {
    if (!value || value[0] == '\0') return false;
    return strncmp(value, "YOUR_", 5) != 0;
}

static bool isUuidEqual(const char *left, const char *right) {
    return left && right && strcasecmp(left, right) == 0;
}

static int16_t findUserByUuid(const char *uuid) {
    for (size_t i = 0; i < gUserCount; ++i) {
        if (isUuidEqual(gUsers[i].uuid, uuid)) return static_cast<int16_t>(i);
    }
    return -1;
}

static const char *protocolName(RtrDeviceProtocol protocol) {
    switch (protocol) {
        case RtrDeviceProtocol::Mistry: return "mistry";
        case RtrDeviceProtocol::RadioHead: return "radiohead";
        case RtrDeviceProtocol::RadioLib: return "radiolib";
        default: return "unknown";
    }
}

static RtrDeviceProtocol parseProtocol(const char *protocol) {
    if (!protocol) return RtrDeviceProtocol::Unknown;
    if (strcmp(protocol, "mistry") == 0) return RtrDeviceProtocol::Mistry;
    if (strcmp(protocol, "radiohead") == 0) return RtrDeviceProtocol::RadioHead;
    if (strcmp(protocol, "radiolib") == 0) return RtrDeviceProtocol::RadioLib;
    return RtrDeviceProtocol::Unknown;
}

static String supabaseEndpoint(const char *pathAndQuery) {
    String base = RTR_SUPABASE_URL;
    while (base.endsWith("/")) base.remove(base.length() - 1);
    return base + pathAndQuery;
}

static bool fetchApiRows(const char *pathAndQuery, JsonDocument &document) {
    if (!isConfiguredText(RTR_SUPABASE_URL) ||
        !isConfiguredText(RTR_SUPABASE_PUBLISHABLE_KEY) ||
        !RTR_SUPABASE_ROOT_CA[0]) {
        Serial.println(F("[API][ERR] Set the Supabase URL, publishable/anon key and TLS root CA in master_config.h."));
        return false;
    }

    WiFiClientSecure tls;
    tls.setCACert(RTR_SUPABASE_ROOT_CA);
    HTTPClient http;
    http.setTimeout(RTR_HTTP_TIMEOUT_MS);

    String endpoint = supabaseEndpoint(pathAndQuery);
    if (!http.begin(tls, endpoint)) {
        Serial.printf("[API][ERR] Could not open %s\n", endpoint.c_str());
        return false;
    }
    http.addHeader("apikey", RTR_SUPABASE_PUBLISHABLE_KEY);
    // The application configures supabase-js with db.schema = "api".
    http.addHeader("Accept-Profile", "api");
    http.addHeader("Accept", "application/json");

    int status = http.GET();
    if (status < 200 || status >= 300) {
        String response = http.getString();
        Serial.printf("[API][ERR] GET %s returned HTTP %d: %s\n",
                      pathAndQuery, status, response.c_str());
        http.end();
        return false;
    }

    String response = http.getString();
    http.end();
    DeserializationError error = deserializeJson(document, response);
    if (error) {
        Serial.printf("[API][ERR] Invalid JSON for %s: %s\n",
                      pathAndQuery, error.c_str());
        return false;
    }
    if (!document.is<JsonArray>()) {
        Serial.printf("[API][ERR] Expected an array from %s.\n", pathAndQuery);
        return false;
    }
    return true;
}

static bool connectWifi() {
    if (!isConfiguredText(RTR_WIFI_SSID) || !isConfiguredText(RTR_WIFI_PASSWORD)) {
        Serial.println(F("[WiFi][ERR] Configure RTR_WIFI_SSID and RTR_WIFI_PASSWORD in master_config.h."));
        return false;
    }

    WiFi.mode(WIFI_STA);
    WiFi.begin(RTR_WIFI_SSID, RTR_WIFI_PASSWORD);
    const uint32_t startedAt = millis();
    while (WiFi.status() != WL_CONNECTED &&
           millis() - startedAt < RTR_WIFI_CONNECT_TIMEOUT_MS) {
        delay(250);
    }
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println(F("[WiFi][ERR] Connection timed out; radio will remain silent."));
        return false;
    }
    Serial.printf("[WiFi] Connected; IP %s\n", WiFi.localIP().toString().c_str());
    return true;
}

static bool loadActiveUsers() {
    char query[160];
    snprintf(query, sizeof(query),
             "/rest/v1/users?select=id,uuid,name&active=eq.true&order=id.asc&limit=%u",
             static_cast<unsigned>(RTR_MAX_USERS + 1));
    DynamicJsonDocument usersDocument(48 * 1024);
    if (!fetchApiRows(query, usersDocument)) return false;

    JsonArray users = usersDocument.as<JsonArray>();
    for (JsonObject row : users) {
        if (gUserCount >= RTR_MAX_USERS) {
            Serial.printf("[Registry][ERR] Active users exceed RTR_MAX_USERS=%u. Refusing partial startup.\n",
                          static_cast<unsigned>(RTR_MAX_USERS));
            return false;
        }
        uint64_t databaseId = row["id"].as<uint64_t>();
        const char *uuid = row["uuid"] | "";
        const char *name = row["name"] | "";
        if (databaseId == 0 || uuid[0] == '\0') {
            Serial.println(F("[Registry][WARN] Skipping an active user with a missing id or uuid."));
            continue;
        }

        RtrUserRecord &user = gUsers[gUserCount++];
        user = RtrUserRecord{};
        user.databaseId = databaseId;
        user.active = true;
        copyText(user.uuid, sizeof(user.uuid), uuid);
        copyText(user.name, sizeof(user.name), hasNonWhitespaceText(name) ? name : uuid);
        user.averageMessageBytes = 64.0f;
        Serial.printf("[Registry][USER] %s (id=%llu, uuid=%s)\n",
                      user.name,
                      static_cast<unsigned long long>(user.databaseId),
                      user.uuid);
    }
    return true;
}

static bool appendDeviceRows(JsonArray rows) {
    for (JsonObject row : rows) {
        uint64_t databaseId = row["id"].as<uint64_t>();
        const char *ownerUuid = row["owner_id"] | "";
        const char *name = row["name"] | "";
        const char *protocolText = row["protocol"] | "";
        if (databaseId == 0 || ownerUuid[0] == '\0') continue;

        int16_t userIndex = findUserByUuid(ownerUuid);
        if (userIndex < 0) {
            // No devices.active field exists in the supplied ERD. A device is
            // provisionally active only when its owner is in active users.
            continue;
        }
        RtrDeviceProtocol protocol = parseProtocol(protocolText);
        if (protocol == RtrDeviceProtocol::Unknown) {
            Serial.printf("[Registry][WARN] Skipping device %llu with unsupported protocol '%s'.\n",
                          static_cast<unsigned long long>(databaseId), protocolText);
            continue;
        }
        if (gDeviceCount >= RTR_MAX_DEVICES) {
            Serial.printf("[Registry][ERR] Active devices exceed RTR_MAX_DEVICES=%u. Refusing partial startup.\n",
                          static_cast<unsigned>(RTR_MAX_DEVICES));
            return false;
        }

        RtrUserRecord &owner = gUsers[userIndex];
        if (owner.deviceCount >= RTR_MAX_DEVICES_PER_USER) {
            Serial.printf("[Registry][ERR] User %s exceeds RTR_MAX_DEVICES_PER_USER=%u at device %llu. Refusing partial startup.\n",
                          owner.name,
                          static_cast<unsigned>(RTR_MAX_DEVICES_PER_USER),
                          static_cast<unsigned long long>(databaseId));
            return false;
        }

        RtrDeviceRecord &device = gDevices[gDeviceCount];
        device = RtrDeviceRecord{};
        device.databaseId = databaseId;
        device.userIndex = static_cast<uint16_t>(userIndex);
        device.protocol = protocol;
        device.state = RtrDeviceState::Idle;
        copyText(device.name, sizeof(device.name),
                 hasNonWhitespaceText(name) ? name : "unnamed-device");
        owner.deviceIndexes[owner.deviceCount++] = static_cast<uint16_t>(gDeviceCount);
        Serial.printf("[Registry][DEVICE] %s (id=%llu, protocol=%s, owner=%s)\n",
                      device.name,
                      static_cast<unsigned long long>(device.databaseId),
                      protocolName(device.protocol), owner.name);
        ++gDeviceCount;
    }
    return true;
}

static bool loadActiveDevices() {
    // Device rows are paged because inactive owners may account for many rows.
    // Filtering only after joining against the active-user lookup avoids assuming
    // a devices.active column that is not present in the supplied ERD.
    uint32_t offset = 0;
    for (;;) {
        char query[192];
        snprintf(query, sizeof(query),
                 "/rest/v1/devices?select=id,owner_id,protocol,name&order=id.asc&limit=%lu&offset=%lu",
                 static_cast<unsigned long>(RTR_API_PAGE_SIZE),
                 static_cast<unsigned long>(offset));
        DynamicJsonDocument devicesDocument(48 * 1024);
        if (!fetchApiRows(query, devicesDocument)) return false;

        JsonArray rows = devicesDocument.as<JsonArray>();
        const size_t pageCount = rows.size();
        if (!appendDeviceRows(rows)) return false;
        if (pageCount < RTR_API_PAGE_SIZE) break;
        if (offset > UINT32_MAX - RTR_API_PAGE_SIZE) {
            Serial.println(F("[Registry][ERR] Device pagination offset overflow."));
            return false;
        }
        offset += RTR_API_PAGE_SIZE;
    }
    return true;
}

static bool loadRegistryFromApi() {
    if (!connectWifi()) {
        WiFi.disconnect(true, true);
        WiFi.mode(WIFI_OFF);
        return false;
    }
    const bool registryLoaded = loadActiveUsers() && loadActiveDevices();
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_OFF);
    if (!registryLoaded) return false;

    size_t schedulableUsers = 0;
    for (size_t i = 0; i < gUserCount; ++i) {
        if (gUsers[i].deviceCount > 0) ++schedulableUsers;
    }
    Serial.printf("[Registry] Loaded %u active users, %u active-owner devices, %u schedulable users.\n",
                  static_cast<unsigned>(gUserCount),
                  static_cast<unsigned>(gDeviceCount),
                  static_cast<unsigned>(schedulableUsers));
    return true;
}

static bool initializeRadio(size_t radioIndex, uint32_t frequencyHz) {
    if (radioIndex >= RTR_LOCAL_RADIO_COUNT) return false;
    SX1276 &radio = *gRadios[radioIndex];
    int state = radio.begin(frequencyHz / 1000000.0f);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] begin() failed with code %d.\n",
                      static_cast<unsigned>(radioIndex), state);
        return false;
    }
    state = radio.setCRC(true);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] Could not enable LoRa packet CRC, code %d.\n",
                      static_cast<unsigned>(radioIndex), state);
        return false;
    }
    radio.setPacketReceivedAction(gRadioCallbacks[radioIndex]);
    state = radio.startReceive();
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] startReceive() failed with code %d.\n",
                      static_cast<unsigned>(radioIndex), state);
        return false;
    }
    gLocalRadios[radioIndex].frequencyHz = frequencyHz;
    gLocalRadios[radioIndex].state = RtrLocalRadioState::Listening;
    return true;
}

static bool tuneRadio(size_t radioIndex, uint32_t frequencyHz) {
    if (radioIndex >= RTR_LOCAL_RADIO_COUNT) return false;
    SX1276 &radio = *gRadios[radioIndex];
    int state = radio.setFrequency(frequencyHz / 1000000.0f);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] setFrequency(%lu) failed with code %d.\n",
                      static_cast<unsigned>(radioIndex),
                      static_cast<unsigned long>(frequencyHz), state);
        return false;
    }
    gRadioPacketReceived[radioIndex] = false;
    state = radio.startReceive();
    if (state != RADIOLIB_ERR_NONE) return false;
    gLocalRadios[radioIndex].frequencyHz = frequencyHz;
    return true;
}

static bool transmitRadio(size_t radioIndex, const char *payload) {
    if (radioIndex >= RTR_LOCAL_RADIO_COUNT || !payload || !payload[0]) return false;
    uint8_t packet[RTR_RADIO_PACKET_MAX_LENGTH] = {};
    size_t packetLength = 0;
    if (!rtrWireWrapRadioPacket(
            payload, packet, sizeof(packet), packetLength)) return false;
    int state = gRadios[radioIndex]->transmit(packet, packetLength);
    int receiveState = gRadios[radioIndex]->startReceive();
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] transmit failed with code %d.\n",
                      static_cast<unsigned>(radioIndex), state);
        return false;
    }
    if (receiveState != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] receive restart failed with code %d.\n",
                      static_cast<unsigned>(radioIndex), receiveState);
        return false;
    }
    return true;
}

static void clearControllerRadio(size_t frequencyIndex) {
    if (frequencyIndex >= RTR_DATA_RADIO_COUNT) return;
    RtrLocalRadio &radio = gLocalRadios[frequencyIndex];
    radio.txBuffer[0] = '\0';
    radio.ttlUntil = 0;
    radio.nextTransmitAt = 0;
    radio.state = RtrLocalRadioState::Listening;
    ++gRadioBufferGeneration[frequencyIndex];
}

static void clearFrequencyTurn(size_t frequencyIndex) {
    RtrFrequencySlot &frequency = gFrequencies[frequencyIndex];
    frequency.currentUserIndex = RTR_INVALID_INDEX;
    frequency.currentDeviceIndex = RTR_INVALID_INDEX;
    frequency.currentSequence = 0;
    frequency.turnDeadline = 0;
    frequency.state = RtrFrequencyState::Idle;
    clearControllerRadio(frequencyIndex);
}

static void composeAdvertisementFrames() {
    gAdvertisementCount = 0;
    gAdvertisementCursor = 0;
    ++gAdvertisementGeneration;
    if (gAdvertisementGeneration == 0) ++gAdvertisementGeneration;

    for (size_t i = 0; i < gUserCount; ++i) {
        const RtrUserRecord &user = gUsers[i];
        if (!user.active || user.deviceCount == 0 ||
            user.frequencyIndex >= RTR_DATA_RADIO_COUNT) continue;
        uint32_t frequencyHz = gFrequencies[user.frequencyIndex].frequencyHz;
        char *frame = gAdvertisementFrames[gAdvertisementCount];
        if (rtrWireFormatAdvertisement(
                frame, RTR_WIRE_MAX_LENGTH + 1,
                gAdvertisementGeneration,
                user.databaseId, frequencyHz, RTR_ADVERTISEMENT_TTL_MS)) {
            ++gAdvertisementCount;
        }
    }
    gAdvertisementDirty = false;
    gLastAdvertisementComposeAt = millis();
}

static void assignInitialSchedule() {
    for (size_t i = 0; i < kFrequencyCount; ++i) {
        gFrequencies[i] = RtrFrequencySlot{};
        gFrequencies[i].frequencyHz = kFrequencyPoolHz[i];
    }
    for (size_t i = 0; i < RTR_LOCAL_RADIO_COUNT; ++i) {
        gLocalRadios[i] = RtrLocalRadio{};
        gLocalRadios[i].state = RtrLocalRadioState::Offline;
    }

    rtrAssignInitialFrequencies(gUsers, gUserCount, RTR_DATA_RADIO_COUNT);
    rtrRebuildFrequencyQueues(gUsers, gUserCount, gFrequencies, kFrequencyCount);

    for (size_t i = 0; i < RTR_DATA_RADIO_COUNT; ++i) {
        gLocalRadios[i].frequencyIndex = static_cast<uint16_t>(i);
        gLocalRadios[i].frequencyHz = kFrequencyPoolHz[i];
    }
    gLocalRadios[RTR_ADVERTISEMENT_RADIO_INDEX].frequencyIndex = RTR_INVALID_INDEX;
    gAdvertisementDirty = true;

    for (size_t i = 0; i < gUserCount; ++i) {
        if (gUsers[i].deviceCount == 0) continue;
        Serial.printf("[Schedule] %s -> %.3f MHz (%u device(s))\n",
                      gUsers[i].name,
                      gFrequencies[gUsers[i].frequencyIndex].frequencyHz / 1000000.0f,
                      static_cast<unsigned>(gUsers[i].deviceCount));
    }
}

static int16_t leastLoadedFrequencyExcluding(uint8_t excludedFrequency) {
    float loads[256] = {};
    rtrComputeFrequencyLoads(gUsers, gUserCount, RTR_DATA_RADIO_COUNT, loads);
    int16_t selected = -1;
    float load = 0.0f;
    for (uint8_t i = 0; i < RTR_DATA_RADIO_COUNT; ++i) {
        if (i == excludedFrequency) continue;
        if (selected < 0 || loads[i] < load) {
            selected = i;
            load = loads[i];
        }
    }
    return selected;
}

static void handleProtocolFault(size_t frequencyIndex, uint32_t now, const char *reason) {
    if (frequencyIndex >= RTR_DATA_RADIO_COUNT) return;
    RtrFrequencySlot &frequency = gFrequencies[frequencyIndex];
    if (frequency.currentUserIndex == RTR_INVALID_INDEX ||
        frequency.currentDeviceIndex == RTR_INVALID_INDEX) return;

    uint16_t userIndex = frequency.currentUserIndex;
    uint16_t deviceIndex = frequency.currentDeviceIndex;
    RtrUserRecord &user = gUsers[userIndex];
    RtrDeviceRecord &device = gDevices[deviceIndex];
    device.state = RtrDeviceState::Faulted;
    user.timeoutUntil = now + RTR_USER_TIMEOUT_MS;

    int16_t newFrequency = leastLoadedFrequencyExcluding(static_cast<uint8_t>(frequencyIndex));
    clearFrequencyTurn(frequencyIndex);
    if (newFrequency >= 0) {
        user.frequencyIndex = static_cast<uint8_t>(newFrequency);
        gAdvertisementDirty = true;
        rtrRebuildFrequencyQueues(gUsers, gUserCount, gFrequencies, kFrequencyCount);
        Serial.printf("[Scheduler][FAULT] %s/%s: %s; timeout %lu ms; moved %.3f -> %.3f MHz.\n",
                      user.name, device.name, reason,
                      static_cast<unsigned long>(RTR_USER_TIMEOUT_MS),
                      gFrequencies[frequencyIndex].frequencyHz / 1000000.0f,
                      gFrequencies[newFrequency].frequencyHz / 1000000.0f);
        // The failed turn was cleared; other controller frequencies keep their
        // in-flight user/device and sequence unchanged.
    } else {
        Serial.printf("[Scheduler][FAULT] %s/%s: %s; no alternate data frequency; timeout %lu ms.\n",
                      user.name, device.name, reason,
                      static_cast<unsigned long>(RTR_USER_TIMEOUT_MS));
    }
}

static void handleFinEvent(const RtrPublisherEvent &event, uint32_t now) {
    const size_t frequencyIndex = event.frequencyIndex;
    if (frequencyIndex >= RTR_DATA_RADIO_COUNT) return;
    RtrFrequencySlot &frequency = gFrequencies[frequencyIndex];
    if (frequency.currentUserIndex == RTR_INVALID_INDEX ||
        frequency.currentDeviceIndex == RTR_INVALID_INDEX) return;

    uint16_t userIndex = frequency.currentUserIndex;
    uint16_t deviceIndex = frequency.currentDeviceIndex;
    RtrUserRecord &user = gUsers[userIndex];
    RtrDeviceRecord &device = gDevices[deviceIndex];
    const RtrWireFrame &frame = event.frame;

    if (frame.type != RtrMessageType::Fin ||
        frame.userId != user.databaseId ||
        frame.deviceId != device.databaseId) {
        // Another device's delayed FIN can arrive on a channel after a move.
        // It is not evidence that the currently scheduled device is faulty.
        Serial.printf("[FIN][STALE] Ignoring frame user=%llu device=%llu on frequency %.3f MHz.\n",
                      static_cast<unsigned long long>(frame.userId),
                      static_cast<unsigned long long>(frame.deviceId),
                      frequency.frequencyHz / 1000000.0f);
        return;
    }
    if (frame.sequence != frequency.currentSequence) {
        Serial.printf("[FIN][STALE] Ignoring old sequence %lu (active %lu) for %s/%s.\n",
                      static_cast<unsigned long>(frame.sequence),
                      static_cast<unsigned long>(frequency.currentSequence),
                      user.name, device.name);
        return;
    }

    frequency.protocolErrorCount = 0;
    frequency.protocolErrorWindowStartedAt = now;
    device.lastFinAt = now;
    device.lastPayloadBytes = frame.payloadBytes;
    device.lastSequence = frame.sequence;
    device.state = RtrDeviceState::Idle;
    rtrRecordUserMessageLength(user, frame.payloadBytes);

    Serial.printf("[FIN] %s/%s: %lu bytes in %lu ms on %.3f MHz; user EWMA %.1f bytes.\n",
                  user.name, device.name,
                  static_cast<unsigned long>(frame.payloadBytes),
                  static_cast<unsigned long>(frame.turnMs),
                  frequency.frequencyHz / 1000000.0f,
                  user.averageMessageBytes);
    clearFrequencyTurn(frequencyIndex);
}

static void processPublisherEvents(uint32_t now) {
    RtrPublisherEvent event;
    while (gFinQueue && xQueueReceive(gFinQueue, &event, 0) == pdTRUE) {
        if (event.wakeupTransmitted) {
            if (event.frequencyIndex < RTR_DATA_RADIO_COUNT) {
                RtrFrequencySlot &frequency = gFrequencies[event.frequencyIndex];
                if (frequency.state == RtrFrequencyState::WaitingForFin &&
                    frequency.currentSequence == event.sequence) {
                    frequency.turnDeadline = now + RTR_TURN_TIMEOUT_MS;
                    if (frequency.currentDeviceIndex != RTR_INVALID_INDEX) {
                        gDevices[frequency.currentDeviceIndex].lastWakeAt = now;
                    }
                }
            }
            continue;
        }
        if (event.protocolFault) {
            if (event.frequencyIndex >= RTR_DATA_RADIO_COUNT) continue;
            RtrFrequencySlot &frequency = gFrequencies[event.frequencyIndex];
            if (now - frequency.protocolErrorWindowStartedAt > RTR_PROTOCOL_ERROR_WINDOW_MS) {
                frequency.protocolErrorWindowStartedAt = now;
                frequency.protocolErrorCount = 0;
            }
            if (frequency.protocolErrorCount < UINT8_MAX) {
                ++frequency.protocolErrorCount;
            }
            Serial.printf("[Radio][WARN] Unverified/malformed packet on %.3f MHz (%u/%u errors in window).\n",
                          frequency.frequencyHz / 1000000.0f,
                          static_cast<unsigned>(frequency.protocolErrorCount),
                          static_cast<unsigned>(RTR_PROTOCOL_ERROR_LIMIT));
            // A single CRC error may be noise or another nearby system. Only
            // repeated errors within the window mark the scheduled device bad.
            if (frequency.protocolErrorCount >= RTR_PROTOCOL_ERROR_LIMIT) {
                handleProtocolFault(event.frequencyIndex, now,
                                    "repeated malformed or CRC-invalid packets");
                frequency.protocolErrorCount = 0;
                frequency.protocolErrorWindowStartedAt = now;
            }
        } else {
            handleFinEvent(event, now);
        }
    }
}

static void expireSilentUsers(uint32_t now) {
    for (size_t frequencyIndex = 0; frequencyIndex < RTR_DATA_RADIO_COUNT; ++frequencyIndex) {
        RtrFrequencySlot &frequency = gFrequencies[frequencyIndex];
        if (frequency.state != RtrFrequencyState::WaitingForFin ||
            !rtrTimeReached(now, frequency.turnDeadline)) continue;

        uint16_t userIndex = frequency.currentUserIndex;
        uint16_t deviceIndex = frequency.currentDeviceIndex;
        if (userIndex != RTR_INVALID_INDEX && deviceIndex != RTR_INVALID_INDEX) {
            RtrUserRecord &user = gUsers[userIndex];
            RtrDeviceRecord &device = gDevices[deviceIndex];
            device.state = RtrDeviceState::TimedOut;
            user.timeoutUntil = now + RTR_USER_TIMEOUT_MS;
            Serial.printf("[Scheduler][TIMEOUT] %s/%s was silent; all devices for this user paused for %lu ms.\n",
                          user.name, device.name,
                          static_cast<unsigned long>(RTR_USER_TIMEOUT_MS));
        }
        clearFrequencyTurn(frequencyIndex);
    }
}

static void scheduleFreeFrequencies(uint32_t now) {
    for (size_t frequencyIndex = 0; frequencyIndex < RTR_DATA_RADIO_COUNT; ++frequencyIndex) {
        RtrFrequencySlot &frequency = gFrequencies[frequencyIndex];
        if (frequency.state != RtrFrequencyState::Idle) continue;

        int16_t userIndex = rtrNextUserForFrequency(
            frequency, gUsers, gDevices, now
        );
        if (userIndex < 0) continue;

        RtrUserRecord &user = gUsers[userIndex];
        int16_t deviceIndex = rtrNextAvailableDeviceForUser(user, gDevices, now);
        if (deviceIndex < 0) continue;

        RtrDeviceRecord &device = gDevices[deviceIndex];
        uint32_t sequence = gNextSequence++;
        if (sequence == 0) sequence = gNextSequence++;

        char message[RTR_WIRE_MAX_LENGTH + 1] = {};
        if (!rtrWireFormatWakeup(
                message, sizeof(message), sequence,
                user.databaseId, device.databaseId,
                frequency.frequencyHz, RTR_WAKEUP_TTL_MS)) {
            Serial.printf("[Composer][ERR] Could not compose wakeup for %s/%s.\n",
                          user.name, device.name);
            continue;
        }

        frequency.currentUserIndex = static_cast<uint16_t>(userIndex);
        frequency.currentDeviceIndex = static_cast<uint16_t>(deviceIndex);
        frequency.currentSequence = sequence;
        // Before the publisher confirms the TX, this is a delivery deadline.
        // The successful-TX event replaces it with the device's talk deadline.
        frequency.turnDeadline = now + RTR_WAKEUP_TTL_MS;
        frequency.state = RtrFrequencyState::WaitingForFin;
        device.state = RtrDeviceState::WaitingForFin;
        device.lastSequence = sequence;

        RtrLocalRadio &radio = gLocalRadios[frequencyIndex];
        copyText(radio.txBuffer, sizeof(radio.txBuffer), message);
        radio.ttlUntil = now + RTR_WAKEUP_TTL_MS;
        radio.nextTransmitAt = now;
        radio.state = RtrLocalRadioState::ReadyToTransmit;
        ++gRadioBufferGeneration[frequencyIndex];

        Serial.printf("[Composer][WAKE] user=%s id=%llu device=%s id=%llu freq=%.3f MHz seq=%lu\n",
                      user.name,
                      static_cast<unsigned long long>(user.databaseId),
                      device.name,
                      static_cast<unsigned long long>(device.databaseId),
                      frequency.frequencyHz / 1000000.0f,
                      static_cast<unsigned long>(sequence));
    }
}

static void composerTask(void *parameter) {
    (void)parameter;
    uint32_t lastRebalanceAt = millis();

    for (;;) {
        const uint32_t now = millis();
        if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            processPublisherEvents(now);
            expireSilentUsers(now);

            if (now - lastRebalanceAt >= RTR_REBALANCE_INTERVAL_MS) {
                if (rtrRebalanceOneUser(
                        gUsers, gUserCount, gFrequencies, RTR_DATA_RADIO_COUNT)) {
                    rtrRebuildFrequencyQueues(
                        gUsers, gUserCount, gFrequencies, kFrequencyCount
                    );
                    gAdvertisementDirty = true;
                    Serial.println(F("[Composer] Rebalanced user queues from recent message-length averages."));
                }
                lastRebalanceAt = now;
            }

            scheduleFreeFrequencies(now);
            if (now - gLastAdvertisementComposeAt >= RTR_ADVERTISEMENT_REFRESH_MS) {
                // Refresh sequence and lease even when no assignment changed;
                // otherwise devices could keep accepting an expired mapping.
                gAdvertisementDirty = true;
            }
            if (gAdvertisementDirty) composeAdvertisementFrames();
            xSemaphoreGive(gStateMutex);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static bool readRadioPacket(size_t radioIndex, char *payload, size_t payloadSize,
                            bool &readFailure) {
    readFailure = false;
    if (radioIndex >= RTR_LOCAL_RADIO_COUNT || !gRadioPacketReceived[radioIndex]) {
        return false;
    }
    gRadioPacketReceived[radioIndex] = false;

    const size_t packetLength = gRadios[radioIndex]->getPacketLength();
    uint8_t packet[256] = {};
    if (packetLength == 0 || packetLength > sizeof(packet)) {
        // Consume an oversized frame so the module can resume receiving.
        if (packetLength > 0) {
            (void)gRadios[radioIndex]->readData(packet, sizeof(packet));
        }
        int restartState = gRadios[radioIndex]->startReceive();
        if (restartState != RADIOLIB_ERR_NONE) {
            Serial.printf("[Radio %u][ERR] Could not resume receive, code %d.\n",
                          static_cast<unsigned>(radioIndex), restartState);
        }
        readFailure = packetLength > 0;
        return false;
    }

    int state = gRadios[radioIndex]->readData(packet, packetLength);
    int receiveState = gRadios[radioIndex]->startReceive();
    if (receiveState != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][ERR] Could not resume receive, code %d.\n",
                      static_cast<unsigned>(radioIndex), receiveState);
    }
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[Radio %u][WARN] Packet read failed (possible CRC error), code %d.\n",
                      static_cast<unsigned>(radioIndex), state);
        payload[0] = '\0';
        readFailure = true;
        return false;
    }
    if (!rtrWireUnwrapRadioPacket(packet, packetLength, payload, payloadSize)) {
        payload[0] = '\0';
        const bool hasControlEnvelope = packetLength >= RTR_RADIOHEAD_HEADER_LENGTH &&
            packet[0] == RTR_RADIOHEAD_BROADCAST_HEADER[0] &&
            packet[1] == RTR_RADIOHEAD_BROADCAST_HEADER[1];
        const bool looksLikeControl = packetLength > RTR_RADIOHEAD_HEADER_LENGTH &&
            packetLength > RTR_RADIOHEAD_HEADER_LENGTH + 1 &&
            packet[RTR_RADIOHEAD_HEADER_LENGTH + 1] == '|' &&
            (packet[RTR_RADIOHEAD_HEADER_LENGTH] == 'A' ||
             packet[RTR_RADIOHEAD_HEADER_LENGTH] == 'W' ||
             packet[RTR_RADIOHEAD_HEADER_LENGTH] == 'F');
        // Raw application payloads are expected on data frequencies. Only
        // malformed frames that claim to be RT-R control traffic count as
        // protocol errors; arbitrary application messages must not cause a
        // false device fault.
        readFailure = hasControlEnvelope && looksLikeControl;
        if (readFailure) {
            Serial.printf("[Radio %u][WARN] Rejected malformed RT-R control frame (%u bytes).\n",
                          static_cast<unsigned>(radioIndex),
                          static_cast<unsigned>(packetLength));
        }
        return false;
    }
    return payload[0] != '\0';
}

static void publishReceivedPacket(size_t radioIndex) {
    char payload[RTR_WIRE_MAX_LENGTH + 1] = {};
    bool readFailure = false;
    bool hasPacket = readRadioPacket(radioIndex, payload, sizeof(payload), readFailure);
    if (readFailure) {
        RtrPublisherEvent fault;
        fault.frequencyIndex = static_cast<uint8_t>(radioIndex);
        fault.protocolFault = true;
        if (gFinQueue) xQueueSend(gFinQueue, &fault, 0);
        return;
    }
    if (!hasPacket) return;

    RtrWireFrame frame;
    RtrPublisherEvent event;
    event.frequencyIndex = static_cast<uint8_t>(radioIndex);
    if (!rtrWireDecode(payload, frame)) {
        if (payload[1] == '|' &&
            (payload[0] == 'A' || payload[0] == 'W' || payload[0] == 'F')) {
            event.protocolFault = true;
            if (gFinQueue) xQueueSend(gFinQueue, &event, 0);
        }
        // Non-control application payloads are intentionally ignored here.
        return;
    }
    if (frame.type != RtrMessageType::Fin) return;

    event.protocolFault = false;
    event.frame = frame;
    if (gFinQueue && xQueueSend(gFinQueue, &event, 0) != pdTRUE) {
        Serial.println(F("[Publisher][WARN] FIN queue full; composer will rely on the turn TTL."));
    }
}

static bool takeReadyTransmit(size_t radioIndex, char *payload, size_t payloadSize,
                              uint32_t &generation) {
    if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(5)) != pdTRUE) return false;
    RtrLocalRadio &radio = gLocalRadios[radioIndex];
    bool ready = radio.state == RtrLocalRadioState::ReadyToTransmit &&
                 radio.txBuffer[0] != '\0' &&
                 rtrTimeReached(millis(), radio.nextTransmitAt);
    if (ready && rtrTimeReached(millis(), radio.ttlUntil)) {
        radio.txBuffer[0] = '\0';
        radio.state = RtrLocalRadioState::Listening;
        ++gRadioBufferGeneration[radioIndex];
        ready = false;
    }
    if (ready) {
        copyText(payload, payloadSize, radio.txBuffer);
        generation = gRadioBufferGeneration[radioIndex];
        radio.state = RtrLocalRadioState::Transmitting;
    }
    xSemaphoreGive(gStateMutex);
    return ready;
}

static void completeTransmit(size_t radioIndex, uint32_t generation,
                             const char *payload, bool success) {
    bool completedCurrentBuffer = false;
    if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        if (gRadioBufferGeneration[radioIndex] == generation) {
            RtrLocalRadio &radio = gLocalRadios[radioIndex];
            radio.state = success ? RtrLocalRadioState::Listening
                                  : RtrLocalRadioState::ReadyToTransmit;
            radio.nextTransmitAt = millis() + (success ? 0 : RTR_RADIO_RETRY_MS);
            if (success) radio.txBuffer[0] = '\0';
            completedCurrentBuffer = true;
        }
        xSemaphoreGive(gStateMutex);
    }

    // The turn TTL starts when the wakeup was actually sent, not when the
    // composer first queued it. A failed radio TX can be retried until its
    // delivery TTL without consuming the device's allowed talk time.
    if (success && completedCurrentBuffer && radioIndex < RTR_DATA_RADIO_COUNT &&
        payload && payload[0] == 'W') {
        RtrWireFrame frame;
        if (rtrWireDecode(payload, frame) && frame.type == RtrMessageType::Wakeup) {
            RtrPublisherEvent event;
            event.frequencyIndex = static_cast<uint8_t>(radioIndex);
            event.wakeupTransmitted = true;
            event.sequence = frame.sequence;
            if (gFinQueue && xQueueSend(gFinQueue, &event, 0) != pdTRUE) {
                Serial.println(F("[Publisher][WARN] Could not notify composer of a sent wakeup; the original deadline remains active."));
            }
        }
    }
}

static uint8_t chooseAdvertisementFrequencyIndex() {
    const size_t unassignedCount = kFrequencyCount - RTR_DATA_RADIO_COUNT;
    size_t offset = static_cast<size_t>(random(static_cast<long>(unassignedCount)));
    return static_cast<uint8_t>(RTR_DATA_RADIO_COUNT + offset);
}

static void publisherTask(void *parameter) {
    (void)parameter;
    const size_t advertisementRadio = RTR_ADVERTISEMENT_RADIO_INDEX;
    uint32_t lastAdvertisementHopAt = 0;
    uint32_t lastAdvertisementTxAt = 0;
    uint8_t advertisementFrequencyIndex = chooseAdvertisementFrequencyIndex();

    for (;;) {
        const uint32_t now = millis();

        // Controller radios are fixed to their frequency slots. They transmit
        // their prepared wakeup once, then continue receiving FIN frames.
        for (size_t radioIndex = 0; radioIndex < RTR_DATA_RADIO_COUNT; ++radioIndex) {
            publishReceivedPacket(radioIndex);

            char payload[RTR_WIRE_MAX_LENGTH + 1] = {};
            uint32_t generation = 0;
            if (takeReadyTransmit(radioIndex, payload, sizeof(payload), generation)) {
                bool success = transmitRadio(radioIndex, payload);
                completeTransmit(radioIndex, generation, payload, success);
                if (success) {
                    Serial.printf("[Publisher][TX] radio=%u %s\n",
                                  static_cast<unsigned>(radioIndex), payload);
                }
            }
        }

        // The final, otherwise-unassigned module advertises the user->frequency
        // table. It hops among the spare frequencies, not the active data slots.
        if (now - lastAdvertisementHopAt >= RTR_ADVERTISEMENT_HOP_MS) {
            advertisementFrequencyIndex = chooseAdvertisementFrequencyIndex();
            uint32_t frequencyHz = kFrequencyPoolHz[advertisementFrequencyIndex];
            if (tuneRadio(advertisementRadio, frequencyHz)) {
                lastAdvertisementHopAt = now;
                if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                    gLocalRadios[advertisementRadio].frequencyIndex = advertisementFrequencyIndex;
                    gLocalRadios[advertisementRadio].state = RtrLocalRadioState::Listening;
                    xSemaphoreGive(gStateMutex);
                }
                Serial.printf("[Publisher][BEACON] radio=%u discovery channel %.3f MHz\n",
                              static_cast<unsigned>(advertisementRadio), frequencyHz / 1000000.0f);
            } else {
                lastAdvertisementHopAt = now;
            }
        }

        if (now - lastAdvertisementTxAt >= RTR_ADVERTISEMENT_REPEAT_MS) {
            char advertisement[RTR_WIRE_MAX_LENGTH + 1] = {};
            bool haveAdvertisement = false;
            if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                if (gAdvertisementCount > 0) {
                    size_t index = gAdvertisementCursor++ % gAdvertisementCount;
                    copyText(advertisement, sizeof(advertisement),
                             gAdvertisementFrames[index]);
                    copyText(gLocalRadios[advertisementRadio].txBuffer,
                             sizeof(gLocalRadios[advertisementRadio].txBuffer),
                             advertisement);
                    gLocalRadios[advertisementRadio].ttlUntil = now + RTR_ADVERTISEMENT_TTL_MS;
                    gLocalRadios[advertisementRadio].state = RtrLocalRadioState::ReadyToTransmit;
                    ++gRadioBufferGeneration[advertisementRadio];
                    haveAdvertisement = true;
                }
                xSemaphoreGive(gStateMutex);
            }

            if (haveAdvertisement) {
                bool success = transmitRadio(advertisementRadio, advertisement);
                if (xSemaphoreTake(gStateMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                    gLocalRadios[advertisementRadio].state = success
                        ? RtrLocalRadioState::Listening
                        : RtrLocalRadioState::Faulted;
                    gLocalRadios[advertisementRadio].txBuffer[0] = '\0';
                    xSemaphoreGive(gStateMutex);
                }
                if (!success) {
                    Serial.println(F("[Publisher][WARN] Advertisement transmit failed; it will retry on the next cycle."));
                }
            }
            lastAdvertisementTxAt = now;
        }

        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void setup() {
    Serial.begin(115200);
    randomSeed(static_cast<unsigned long>(esp_random()));
    delay(250);
    Serial.println();
    Serial.println(F("RT-Radio master booting"));

    if (!gStateMutex) gStateMutex = xSemaphoreCreateMutex();
    if (!gFinQueue) gFinQueue = xQueueCreate(32, sizeof(RtrPublisherEvent));
    if (!gStateMutex || !gFinQueue) {
        Serial.println(F("[BOOT][FATAL] Could not allocate scheduler synchronization primitives."));
        while (true) delay(1000);
    }

    if (!loadRegistryFromApi()) {
        Serial.println(F("[BOOT][FATAL] Registry load failed. Controller stays silent; check log.md for API/RLS setup."));
        while (true) delay(1000);
    }

    assignInitialSchedule();
    SPI.begin();
    bool allRadiosReady = true;
    for (size_t radioIndex = 0; radioIndex < RTR_LOCAL_RADIO_COUNT; ++radioIndex) {
        uint32_t initialFrequency = radioIndex < RTR_DATA_RADIO_COUNT
            ? kFrequencyPoolHz[radioIndex]
            : kFrequencyPoolHz[RTR_DATA_RADIO_COUNT];
        if (!initializeRadio(radioIndex, initialFrequency)) {
            allRadiosReady = false;
            gLocalRadios[radioIndex].state = RtrLocalRadioState::Offline;
        }
    }
    if (!allRadiosReady) {
        Serial.println(F("[BOOT][FATAL] One or more configured LoRa modules failed to initialize."));
        while (true) delay(1000);
    }

    if (xTaskCreatePinnedToCore(
            composerTask, "rtr-composer", 8192, nullptr, 2,
            &gComposerTaskHandle, 0) != pdPASS) {
        Serial.println(F("[BOOT][FATAL] Could not start composer task."));
        while (true) delay(1000);
    }
    if (xTaskCreatePinnedToCore(
            publisherTask, "rtr-publisher", 8192, nullptr, 3,
            &gPublisherTaskHandle, 1) != pdPASS) {
        Serial.println(F("[BOOT][FATAL] Could not start publisher task."));
        while (true) delay(1000);
    }

    Serial.printf("[BOOT] Ready: %u data radio(s), %u advertisement radio, %u frequency channel(s).\n",
                  static_cast<unsigned>(RTR_DATA_RADIO_COUNT),
                  static_cast<unsigned>(RTR_ADVERTISEMENT_RADIO_INDEX),
                  static_cast<unsigned>(kFrequencyCount));
}

void loop() {
    // Work is performed by the composer and publisher FreeRTOS tasks.
    vTaskDelay(pdMS_TO_TICKS(1000));
}
