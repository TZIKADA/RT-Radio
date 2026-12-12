#ifndef RTR_RADIO_H
#define RTR_RADIO_H

#include <Arduino.h>
#include <SPI.h>
#include <esp_system.h>
#include <string.h>
#include "rtr-radio-wire.h"

// A direct include defaults to the Mistry API for backward-compatible Arduino
// examples. Prefer one of the three explicit adapter headers in new sketches.
#if !defined(RTR_RADIO_DRIVER_MISTRY) && \
    !defined(RTR_RADIO_DRIVER_RADIOHEAD) && \
    !defined(RTR_RADIO_DRIVER_RADIOLIB)
#define RTR_RADIO_DRIVER_MISTRY 1
#endif

#if (defined(RTR_RADIO_DRIVER_MISTRY) + \
     defined(RTR_RADIO_DRIVER_RADIOHEAD) + \
     defined(RTR_RADIO_DRIVER_RADIOLIB)) != 1
#error "Select exactly one RT-Radio driver adapter header."
#endif

#if defined(RTR_RADIO_DRIVER_MISTRY)
#include <LoRa.h>
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
#include <RH_RF95.h>
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
#include <RadioLib.h>
#endif

#ifndef RTR_USER_ID
// Must be users.id from the api.users table. All of one user's devices share it.
#define RTR_USER_ID 0ULL
#endif

#ifndef RTR_DEVICE_ID
// Must be devices.id from the api.devices table.
#define RTR_DEVICE_ID 0ULL
#endif

#ifndef RTR_RADIO_CS_PIN
#define RTR_RADIO_CS_PIN 5
#endif
#ifndef RTR_RADIO_RST_PIN
#define RTR_RADIO_RST_PIN 14
#endif
#ifndef RTR_RADIO_DIO0_PIN
#define RTR_RADIO_DIO0_PIN 4
#endif

#ifndef RTR_FREQUENCY_POOL_HZ
#define RTR_FREQUENCY_POOL_HZ { 915000000UL, 916000000UL, 917000000UL }
#endif
#ifndef RTR_DISCOVERY_DWELL_MS
#define RTR_DISCOVERY_DWELL_MS 700UL
#endif
#ifndef RTR_DISCOVERY_RETRY_MS
#define RTR_DISCOVERY_RETRY_MS 50UL
#endif
#ifndef RTR_WAKEUP_WAIT_MS
#define RTR_WAKEUP_WAIT_MS 120000UL
#endif
#ifndef RTR_DEVICE_TURN_MAX_MS
#define RTR_DEVICE_TURN_MAX_MS 120000UL
#endif
#ifndef RTR_DEFAULT_ASSIGNMENT_TTL_MS
#define RTR_DEFAULT_ASSIGNMENT_TTL_MS 120000UL
#endif

static const uint32_t rtrRadioFrequencyPoolHz[] = RTR_FREQUENCY_POOL_HZ;
static constexpr size_t RTR_RADIO_FREQUENCY_COUNT =
    sizeof(rtrRadioFrequencyPoolHz) / sizeof(rtrRadioFrequencyPoolHz[0]);
static_assert(RTR_RADIO_FREQUENCY_COUNT > 0,
              "RTR_FREQUENCY_POOL_HZ must contain at least one channel.");

class RTRRadioClient {
public:
    static bool begin() {
        if (initialized()) return true;
        if (RTR_USER_ID == 0 || RTR_DEVICE_ID == 0) {
            Serial.println(F("[RT-Radio] Set RTR_USER_ID and RTR_DEVICE_ID before use."));
            return false;
        }
        if (RTR_RADIO_FREQUENCY_COUNT == 0) return false;

        SPI.begin();
#if defined(RTR_RADIO_DRIVER_MISTRY)
        LoRa.setPins(RTR_RADIO_CS_PIN, RTR_RADIO_RST_PIN, RTR_RADIO_DIO0_PIN);
        if (!LoRa.begin(static_cast<long>(rtrRadioFrequencyPoolHz[0]))) return false;
        LoRa.enableCrc();
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
        pinMode(RTR_RADIO_RST_PIN, OUTPUT);
        digitalWrite(RTR_RADIO_RST_PIN, LOW);
        delay(10);
        digitalWrite(RTR_RADIO_RST_PIN, HIGH);
        delay(10);
        if (!radioHead().init()) return false;
        radioHead().setHeaderTo(RH_BROADCAST_ADDRESS);
        if (!radioHead().setFrequency(rtrRadioFrequencyPoolHz[0] / 1000000.0f)) {
            return false;
        }
        radioHead().setPayloadCRC(true);
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
        int state = radioLib().begin(rtrRadioFrequencyPoolHz[0] / 1000000.0f);
        if (state != RADIOLIB_ERR_NONE) return false;
        state = radioLib().setCRC(true);
        if (state != RADIOLIB_ERR_NONE) return false;
        radioLib().setPacketReceivedAction(onPacketReceived);
#endif
        randomSeed(static_cast<unsigned long>(esp_random()));
        initialized() = true;
        return true;
    }

    // Blocks until this device receives its user's advertisement and a matching
    // wakeup. A zero timeout means wait indefinitely; every radio wait itself
    // remains bounded and periodically changes discovery frequency.
    static bool waitForTurn(uint32_t overallTimeoutMs = 0) {
        if (!begin()) return false;
        const uint32_t overallStart = millis();

        while (!timedOut(overallStart, overallTimeoutMs)) {
            uint32_t candidateFrequency = randomDiscoveryFrequency();
            if (!setFrequency(candidateFrequency)) {
                delay(RTR_DISCOVERY_RETRY_MS);
                continue;
            }
            startReceive();
            const uint32_t scanStart = millis();
            bool hasAssignment = false;
            uint32_t assignedFrequency = 0;
            uint32_t assignmentTtl = RTR_DEFAULT_ASSIGNMENT_TTL_MS;

            while (millis() - scanStart < RTR_DISCOVERY_DWELL_MS &&
                   !timedOut(overallStart, overallTimeoutMs)) {
                char payload[RTR_WIRE_MAX_LENGTH + 1] = {};
                if (readPacket(payload, sizeof(payload))) {
                    RtrWireFrame frame;
                    if (!rtrWireDecode(payload, frame)) {
                        delay(1);
                        continue;
                    }
                    if (frame.type == RtrMessageType::Advertisement &&
                        frame.userId == static_cast<uint64_t>(RTR_USER_ID) &&
                        frame.frequencyHz != 0 && frame.ttlMs != 0) {
                        assignedFrequency = frame.frequencyHz;
                        assignmentTtl = frame.ttlMs;
                        hasAssignment = true;
                        break;
                    }
                    // A control packet heard before a matching advertisement is
                    // stale or unrelated. Move to a different discovery channel.
                    if (frame.type == RtrMessageType::Wakeup ||
                        frame.type == RtrMessageType::Fin) {
                        break;
                    }
                }
                delay(1);
            }

            if (!hasAssignment || !setFrequency(assignedFrequency)) {
                delay(RTR_DISCOVERY_RETRY_MS);
                continue;
            }

            startReceive();
            const uint32_t assignmentStart = millis();
            const uint32_t boundedAssignmentTtl =
                assignmentTtl < RTR_DEFAULT_ASSIGNMENT_TTL_MS
                    ? assignmentTtl
                    : RTR_DEFAULT_ASSIGNMENT_TTL_MS;
            const uint32_t wakeupWaitMs =
                boundedAssignmentTtl < RTR_WAKEUP_WAIT_MS
                    ? boundedAssignmentTtl
                    : RTR_WAKEUP_WAIT_MS;

            while (millis() - assignmentStart < wakeupWaitMs &&
                   !timedOut(overallStart, overallTimeoutMs)) {
                char payload[RTR_WIRE_MAX_LENGTH + 1] = {};
                if (readPacket(payload, sizeof(payload))) {
                    RtrWireFrame frame;
                    if (!rtrWireDecode(payload, frame)) {
                        delay(1);
                        continue;
                    }
                    if (frame.type == RtrMessageType::Advertisement &&
                        frame.userId == static_cast<uint64_t>(RTR_USER_ID) &&
                        frame.frequencyHz != 0 && frame.frequencyHz != assignedFrequency) {
                        assignedFrequency = frame.frequencyHz;
                        setFrequency(assignedFrequency);
                        startReceive();
                        continue;
                    }
                    if (frame.type == RtrMessageType::Wakeup &&
                        frame.userId == static_cast<uint64_t>(RTR_USER_ID) &&
                        frame.deviceId == static_cast<uint64_t>(RTR_DEVICE_ID) &&
                        frame.frequencyHz == assignedFrequency && frame.ttlMs != 0) {
                        currentFrequencyHz() = assignedFrequency;
                        currentSequence() = frame.sequence;
                        turnStartedAt() = millis();
                        uint32_t turnTtl = frame.ttlMs < RTR_DEVICE_TURN_MAX_MS
                            ? frame.ttlMs
                            : RTR_DEVICE_TURN_MAX_MS;
                        turnDeadline() = turnStartedAt() + turnTtl;
                        turnActive() = true;
                        return true;
                    }
                }
                delay(1);
            }
            // No matching wakeup arrived before the assignment lease expired.
            // Return to discovery rather than transmitting optimistically.
        }
        return false;
    }

    // Call exactly once when the application's turn is complete. The master
    // uses this FIN to release the frequency and update the user's traffic EWMA.
    static bool finishTurn(uint32_t payloadBytes = 0) {
        if (!isTurnActive()) return false;

        char message[RTR_WIRE_MAX_LENGTH + 1] = {};
        const uint32_t elapsed = millis() - turnStartedAt();
        bool formatted = rtrWireFormatFin(
            message, sizeof(message), currentSequence(),
            static_cast<uint64_t>(RTR_USER_ID),
            static_cast<uint64_t>(RTR_DEVICE_ID), elapsed, payloadBytes
        );
        if (!formatted || !sendPacket(message)) return false;

        turnActive() = false;
        currentFrequencyHz() = 0;
        currentSequence() = 0;
        startReceive();
        return true;
    }

    static bool isTurnActive() {
        if (!turnActive()) return false;
        if (static_cast<int32_t>(millis() - turnDeadline()) >= 0) {
            turnActive() = false;
            return false;
        }
        return true;
    }
    static uint32_t assignedFrequencyHz() { return currentFrequencyHz(); }

private:
    static bool &initialized() { static bool value = false; return value; }
    static bool &turnActive() { static bool value = false; return value; }
    static uint32_t &currentFrequencyHz() { static uint32_t value = 0; return value; }
    static uint32_t &currentSequence() { static uint32_t value = 0; return value; }
    static uint32_t &turnStartedAt() { static uint32_t value = 0; return value; }
    static uint32_t &turnDeadline() { static uint32_t value = 0; return value; }

    static bool timedOut(uint32_t startedAt, uint32_t timeoutMs) {
        return timeoutMs != 0 && millis() - startedAt >= timeoutMs;
    }

    static uint32_t randomDiscoveryFrequency() {
        size_t index = static_cast<size_t>(random(RTR_RADIO_FREQUENCY_COUNT));
        return rtrRadioFrequencyPoolHz[index];
    }

    static bool setFrequency(uint32_t frequencyHz) {
#if defined(RTR_RADIO_DRIVER_MISTRY)
        LoRa.setFrequency(static_cast<long>(frequencyHz));
        return true;
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
        return radioHead().setFrequency(frequencyHz / 1000000.0f);
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
        return radioLib().setFrequency(frequencyHz / 1000000.0f) == RADIOLIB_ERR_NONE;
#endif
    }

    static void startReceive() {
#if defined(RTR_RADIO_DRIVER_MISTRY)
        // parsePacket() drives the Mistry library's receive path.
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
        // available() polls the RH_RF95 receive state.
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
        packetReceived() = false;
        radioLib().startReceive();
#endif
    }

    static bool sendPacket(const char *message) {
        if (!message) return false;
        size_t length = strlen(message);
        if (length == 0 || length > RTR_WIRE_MAX_LENGTH) return false;
#if defined(RTR_RADIO_DRIVER_MISTRY)
        uint8_t packet[256] = {};
        size_t packetLength = 0;
        if (!rtrWireWrapRadioPacket(
                message, packet, sizeof(packet), packetLength)) return false;
        LoRa.beginPacket();
        LoRa.write(packet, packetLength);
        return LoRa.endPacket() == 1;
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
        return radioHead().send(
                   reinterpret_cast<const uint8_t *>(message),
                   static_cast<uint8_t>(length)
               ) && radioHead().waitPacketSent();
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
        uint8_t packet[256] = {};
        size_t packetLength = 0;
        if (!rtrWireWrapRadioPacket(
                message, packet, sizeof(packet), packetLength)) return false;
        int state = radioLib().transmit(packet, packetLength);
        radioLib().startReceive();
        return state == RADIOLIB_ERR_NONE;
#endif
    }

    static bool readPacket(char *output, size_t outputSize) {
        if (!output || outputSize < 2) return false;
#if defined(RTR_RADIO_DRIVER_MISTRY)
        int packetLength = LoRa.parsePacket();
        if (packetLength <= 0) return false;
        uint8_t packet[256] = {};
        size_t index = 0;
        while (LoRa.available()) {
            int value = LoRa.read();
            if (value < 0) break;
            if (index < sizeof(packet)) packet[index++] = static_cast<uint8_t>(value);
        }
        return rtrWireUnwrapRadioPacket(packet, index, output, outputSize);
#elif defined(RTR_RADIO_DRIVER_RADIOHEAD)
        if (!radioHead().available()) return false;
        uint8_t buffer[RH_RF95_MAX_MESSAGE_LEN];
        uint8_t length = sizeof(buffer);
        if (!radioHead().recv(buffer, &length)) return false;
        if (length == 0 || length > RTR_WIRE_MAX_LENGTH ||
            static_cast<size_t>(length) >= outputSize) return false;
        memcpy(output, buffer, length);
        output[length] = '\0';
        return true;
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
        if (!packetReceived()) return false;
        packetReceived() = false;
        const size_t packetLength = radioLib().getPacketLength();
        uint8_t packet[256] = {};
        if (packetLength == 0 || packetLength > sizeof(packet)) {
            radioLib().startReceive();
            return false;
        }
        int state = radioLib().readData(packet, packetLength);
        radioLib().startReceive();
        if (state != RADIOLIB_ERR_NONE) return false;
        return rtrWireUnwrapRadioPacket(packet, packetLength, output, outputSize);
#endif
    }

#if defined(RTR_RADIO_DRIVER_RADIOHEAD)
    static RH_RF95 &radioHead() {
        static RH_RF95 radio(RTR_RADIO_CS_PIN, RTR_RADIO_DIO0_PIN);
        return radio;
    }
#elif defined(RTR_RADIO_DRIVER_RADIOLIB)
    static volatile bool &packetReceived() {
        static volatile bool value = false;
        return value;
    }
    static void IRAM_ATTR onPacketReceived() { packetReceived() = true; }
    static SX1276 &radioLib() {
        static SX1276 radio = new Module(
            RTR_RADIO_CS_PIN, RTR_RADIO_DIO0_PIN, RTR_RADIO_RST_PIN, RADIOLIB_NC
        );
        return radio;
    }
#endif
};

// Sketch integration points: put RTR_WAIT_FOR_TURN() before any application
// transmit and RTR_FINISH_TURN(byteCount) after the application is done.
#define RTR_WAIT_FOR_TURN() (::RTRRadioClient::waitForTurn())
#define RTR_FINISH_TURN(byteCount) (::RTRRadioClient::finishTurn(byteCount))
#define RTR_FINISH() (::RTRRadioClient::finishTurn(0))

#endif  // RTR_RADIO_H
