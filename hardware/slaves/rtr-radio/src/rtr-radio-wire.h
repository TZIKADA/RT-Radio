#ifndef RTR_RADIO_WIRE_H
#define RTR_RADIO_WIRE_H

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The first character on the air is the message type. Keep this wire format
// identical in the master and in every device-side protocol adapter.
enum class RtrMessageType : char {
    Advertisement = 'A',
    Wakeup = 'W',
    Fin = 'F',
};

static constexpr uint8_t RTR_WIRE_VERSION = 1;
static constexpr size_t RTR_WIRE_MAX_LENGTH = 240;
static constexpr size_t RTR_RADIOHEAD_HEADER_LENGTH = 4;
static constexpr size_t RTR_RADIO_PACKET_MAX_LENGTH =
    RTR_WIRE_MAX_LENGTH + RTR_RADIOHEAD_HEADER_LENGTH;

// RadioHead prepends four addressing bytes to every payload. The other two
// drivers do not, so RT-R control frames carry this same envelope explicitly
// regardless of driver. RadioHead's default broadcast address is 0xFF.
static constexpr uint8_t RTR_RADIOHEAD_BROADCAST_HEADER[
    RTR_RADIOHEAD_HEADER_LENGTH
] = { 0xFF, 0xFF, 0x00, 0x00 };

inline bool rtrWireWrapRadioPacket(
    const char *payload, uint8_t *output, size_t outputCapacity,
    size_t &outputLength
) {
    if (!payload || !output) return false;
    const size_t payloadLength = strlen(payload);
    if (payloadLength == 0 || payloadLength > RTR_WIRE_MAX_LENGTH ||
        outputCapacity < payloadLength + RTR_RADIOHEAD_HEADER_LENGTH) {
        return false;
    }
    memcpy(output, RTR_RADIOHEAD_BROADCAST_HEADER,
           RTR_RADIOHEAD_HEADER_LENGTH);
    memcpy(output + RTR_RADIOHEAD_HEADER_LENGTH, payload, payloadLength);
    outputLength = payloadLength + RTR_RADIOHEAD_HEADER_LENGTH;
    return true;
}

inline bool rtrWireUnwrapRadioPacket(
    const uint8_t *packet, size_t packetLength,
    char *output, size_t outputCapacity
) {
    if (!packet || !output ||
        packetLength <= RTR_RADIOHEAD_HEADER_LENGTH ||
        packet[0] != RTR_RADIOHEAD_BROADCAST_HEADER[0] ||
        packet[1] != RTR_RADIOHEAD_BROADCAST_HEADER[1]) {
        return false;
    }
    const size_t payloadLength = packetLength - RTR_RADIOHEAD_HEADER_LENGTH;
    if (payloadLength > RTR_WIRE_MAX_LENGTH ||
        payloadLength >= outputCapacity) {
        return false;
    }
    memcpy(output, packet + RTR_RADIOHEAD_HEADER_LENGTH, payloadLength);
    output[payloadLength] = '\0';
    return true;
}

struct RtrWireFrame {
    RtrMessageType type = RtrMessageType::Advertisement;
    uint8_t version = RTR_WIRE_VERSION;
    uint32_t sequence = 0;
    uint64_t userId = 0;
    uint64_t deviceId = 0;
    uint32_t frequencyHz = 0;
    uint32_t ttlMs = 0;
    uint32_t turnMs = 0;
    uint32_t payloadBytes = 0;
};

inline bool rtrWireFormatAdvertisement(
    char *output, size_t outputSize, uint32_t sequence,
    uint64_t userId, uint32_t frequencyHz, uint32_t ttlMs
) {
    if (!output || outputSize == 0 || sequence == 0 || userId == 0 ||
        frequencyHz == 0 || ttlMs == 0) return false;
    int written = snprintf(
        output, outputSize, "A|%u|%" PRIu32 "|%" PRIu64 "|%" PRIu32 "|%" PRIu32,
        RTR_WIRE_VERSION, sequence, userId, frequencyHz, ttlMs
    );
    return written > 0 && static_cast<size_t>(written) < outputSize;
}

inline bool rtrWireFormatWakeup(
    char *output, size_t outputSize, uint32_t sequence,
    uint64_t userId, uint64_t deviceId, uint32_t frequencyHz,
    uint32_t ttlMs
) {
    if (!output || outputSize == 0 || sequence == 0 || userId == 0 ||
        deviceId == 0 || frequencyHz == 0 || ttlMs == 0) return false;
    int written = snprintf(
        output, outputSize,
        "W|%u|%" PRIu32 "|%" PRIu64 "|%" PRIu64 "|%" PRIu32 "|%" PRIu32,
        RTR_WIRE_VERSION, sequence, userId, deviceId, frequencyHz, ttlMs
    );
    return written > 0 && static_cast<size_t>(written) < outputSize;
}

inline bool rtrWireFormatFin(
    char *output, size_t outputSize, uint32_t sequence,
    uint64_t userId, uint64_t deviceId, uint32_t turnMs,
    uint32_t payloadBytes
) {
    if (!output || outputSize == 0 || sequence == 0 || userId == 0 ||
        deviceId == 0) return false;
    int written = snprintf(
        output, outputSize,
        "F|%u|%" PRIu32 "|%" PRIu64 "|%" PRIu64 "|%" PRIu32 "|%" PRIu32,
        RTR_WIRE_VERSION, sequence, userId, deviceId, turnMs, payloadBytes
    );
    return written > 0 && static_cast<size_t>(written) < outputSize;
}

inline bool rtrWireParseUnsigned(const char *text, uint64_t &value) {
    if (!text || !*text) return false;
    for (const char *cursor = text; *cursor; ++cursor) {
        if (*cursor < '0' || *cursor > '9') return false;
    }
    char *end = nullptr;
    errno = 0;
    unsigned long long parsed = strtoull(text, &end, 10);
    if (!end || *end != '\0' || errno == ERANGE) return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

inline bool rtrWireDecode(const char *input, RtrWireFrame &frame) {
    if (!input || !*input || strlen(input) > RTR_WIRE_MAX_LENGTH) return false;

    char copy[RTR_WIRE_MAX_LENGTH + 1];
    strncpy(copy, input, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    char *tokens[8] = {};
    size_t count = 0;
    char *save = nullptr;
    for (char *token = strtok_r(copy, "|", &save);
         token && count < (sizeof(tokens) / sizeof(tokens[0]));
         token = strtok_r(nullptr, "|", &save)) {
        tokens[count++] = token;
    }

    if (count < 2 || count > 7 || !tokens[0] || strlen(tokens[0]) != 1) {
        return false;
    }

    uint64_t values[6] = {};
    for (size_t i = 1; i < count; ++i) {
        if (!rtrWireParseUnsigned(tokens[i], values[i - 1])) return false;
    }

    if (values[0] != RTR_WIRE_VERSION || values[1] > UINT32_MAX) return false;

    RtrWireFrame parsed;
    parsed.version = static_cast<uint8_t>(values[0]);
    parsed.sequence = static_cast<uint32_t>(values[1]);
    parsed.userId = values[2];

    switch (tokens[0][0]) {
        case 'A':
            if (count != 6 || values[3] > UINT32_MAX || values[4] > UINT32_MAX) {
                return false;
            }
            parsed.type = RtrMessageType::Advertisement;
            parsed.frequencyHz = static_cast<uint32_t>(values[3]);
            parsed.ttlMs = static_cast<uint32_t>(values[4]);
            break;

        case 'W':
            if (count != 7 || values[4] > UINT32_MAX || values[5] > UINT32_MAX) {
                return false;
            }
            parsed.type = RtrMessageType::Wakeup;
            parsed.deviceId = values[3];
            parsed.frequencyHz = static_cast<uint32_t>(values[4]);
            parsed.ttlMs = static_cast<uint32_t>(values[5]);
            break;

        case 'F':
            if (count != 7 || values[4] > UINT32_MAX || values[5] > UINT32_MAX) {
                return false;
            }
            parsed.type = RtrMessageType::Fin;
            parsed.deviceId = values[3];
            parsed.turnMs = static_cast<uint32_t>(values[4]);
            parsed.payloadBytes = static_cast<uint32_t>(values[5]);
            break;

        default:
            return false;
    }

    if (parsed.sequence == 0 || parsed.userId == 0) return false;
    if (parsed.type == RtrMessageType::Advertisement &&
        (parsed.frequencyHz == 0 || parsed.ttlMs == 0)) return false;
    if (parsed.type == RtrMessageType::Wakeup &&
        (parsed.deviceId == 0 || parsed.frequencyHz == 0 || parsed.ttlMs == 0)) return false;
    if (parsed.type == RtrMessageType::Fin && parsed.deviceId == 0) return false;

    frame = parsed;
    return true;
}

#endif  // RTR_RADIO_WIRE_H
