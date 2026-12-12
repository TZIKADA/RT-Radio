#ifndef RTR_MASTER_SCHEDULER_H
#define RTR_MASTER_SCHEDULER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef RTR_MAX_USERS
#define RTR_MAX_USERS 64
#endif
#ifndef RTR_MAX_DEVICES
#define RTR_MAX_DEVICES 128
#endif
#ifndef RTR_MAX_DEVICES_PER_USER
#define RTR_MAX_DEVICES_PER_USER 16
#endif
#ifndef RTR_MAX_USERS_PER_FREQUENCY
#define RTR_MAX_USERS_PER_FREQUENCY RTR_MAX_USERS
#endif

static_assert(RTR_MAX_USERS > 0 && RTR_MAX_USERS <= UINT16_MAX,
              "RTR_MAX_USERS must fit the scheduler's 16-bit indexes.");
static_assert(RTR_MAX_DEVICES > 0 && RTR_MAX_DEVICES <= UINT16_MAX,
              "RTR_MAX_DEVICES must fit the scheduler's 16-bit indexes.");
static_assert(RTR_MAX_DEVICES_PER_USER > 0 && RTR_MAX_DEVICES_PER_USER <= UINT8_MAX,
              "RTR_MAX_DEVICES_PER_USER must fit the user device count.");
static_assert(RTR_MAX_USERS_PER_FREQUENCY > 0 &&
              RTR_MAX_USERS_PER_FREQUENCY <= UINT16_MAX,
              "RTR_MAX_USERS_PER_FREQUENCY must fit a frequency queue.");

static constexpr uint16_t RTR_INVALID_INDEX = UINT16_MAX;

enum class RtrDeviceProtocol : uint8_t {
    Mistry = 0,
    RadioHead = 1,
    RadioLib = 2,
    Unknown = 255,
};

enum class RtrDeviceState : uint8_t {
    Idle,
    WaitingForFin,
    TimedOut,
    Faulted,
};

enum class RtrFrequencyState : uint8_t {
    Idle,
    WaitingForFin,
};

enum class RtrLocalRadioState : uint8_t {
    Offline,
    Listening,
    ReadyToTransmit,
    Transmitting,
    Faulted,
};

struct RtrUserRecord {
    uint64_t databaseId = 0;
    char uuid[40] = {};
    char name[64] = {};
    uint16_t deviceIndexes[RTR_MAX_DEVICES_PER_USER] = {};
    uint8_t deviceCount = 0;
    uint8_t nextDeviceCursor = 0;
    uint8_t frequencyIndex = 0;
    uint32_t timeoutUntil = 0;
    float averageMessageBytes = 64.0f;
    bool active = false;
};

struct RtrDeviceRecord {
    uint64_t databaseId = 0;
    char name[64] = {};
    RtrDeviceProtocol protocol = RtrDeviceProtocol::Unknown;
    RtrDeviceState state = RtrDeviceState::Idle;
    uint16_t userIndex = RTR_INVALID_INDEX;
    uint32_t lastWakeAt = 0;
    uint32_t lastFinAt = 0;
    uint32_t lastPayloadBytes = 0;
    uint32_t lastSequence = 0;
};

struct RtrFrequencySlot {
    uint32_t frequencyHz = 0;
    uint16_t userIndexes[RTR_MAX_USERS_PER_FREQUENCY] = {};
    uint16_t userCount = 0;
    uint16_t queueCursor = 0;
    uint16_t currentUserIndex = RTR_INVALID_INDEX;
    uint16_t currentDeviceIndex = RTR_INVALID_INDEX;
    uint32_t currentSequence = 0;
    uint32_t turnDeadline = 0;
    uint32_t protocolErrorWindowStartedAt = 0;
    uint8_t protocolErrorCount = 0;
    RtrFrequencyState state = RtrFrequencyState::Idle;
};

struct RtrLocalRadio {
    char txBuffer[241] = {};
    uint16_t frequencyIndex = RTR_INVALID_INDEX;
    uint32_t frequencyHz = 0;
    uint32_t ttlUntil = 0;
    uint32_t nextTransmitAt = 0;
    RtrLocalRadioState state = RtrLocalRadioState::Offline;
};

inline bool rtrTimeReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

inline bool rtrUserHasDevice(const RtrUserRecord &user, const RtrDeviceRecord *devices) {
    for (uint8_t i = 0; i < user.deviceCount; ++i) {
        uint16_t deviceIndex = user.deviceIndexes[i];
        if (deviceIndex != RTR_INVALID_INDEX &&
            devices[deviceIndex].state != RtrDeviceState::Faulted) return true;
    }
    return false;
}

inline bool rtrUserHasFaultedDevice(
    const RtrUserRecord &user, const RtrDeviceRecord *devices
) {
    for (uint8_t i = 0; i < user.deviceCount; ++i) {
        uint16_t deviceIndex = user.deviceIndexes[i];
        if (deviceIndex != RTR_INVALID_INDEX &&
            devices[deviceIndex].state == RtrDeviceState::Faulted) return true;
    }
    return false;
}

inline void rtrRebuildFrequencyQueues(
    RtrUserRecord *users, size_t userCount,
    RtrFrequencySlot *frequencies, size_t frequencyCount
) {
    for (size_t i = 0; i < frequencyCount; ++i) {
        // Rebuilding assignments must not cancel an in-flight turn on another
        // frequency. The composer explicitly clears the slot being moved.
        frequencies[i].userCount = 0;
        frequencies[i].queueCursor = 0;
    }

    for (size_t userIndex = 0; userIndex < userCount; ++userIndex) {
        RtrUserRecord &user = users[userIndex];
        if (!user.active || user.deviceCount == 0 || user.frequencyIndex >= frequencyCount) {
            continue;
        }
        RtrFrequencySlot &frequency = frequencies[user.frequencyIndex];
        if (frequency.userCount < RTR_MAX_USERS_PER_FREQUENCY) {
            frequency.userIndexes[frequency.userCount++] = static_cast<uint16_t>(userIndex);
        }
    }
}

inline void rtrComputeFrequencyLoads(
    const RtrUserRecord *users, size_t userCount,
    size_t dataFrequencyCount, float *loads
) {
    for (size_t frequencyIndex = 0; frequencyIndex < dataFrequencyCount; ++frequencyIndex) {
        loads[frequencyIndex] = 0.0f;
    }
    for (size_t userIndex = 0; userIndex < userCount; ++userIndex) {
        const RtrUserRecord &user = users[userIndex];
        if (user.active && user.deviceCount > 0 && user.frequencyIndex < dataFrequencyCount) {
            loads[user.frequencyIndex] += user.averageMessageBytes;
        }
    }
}

inline uint8_t rtrLeastLoadedFrequency(const float *loads, size_t count) {
    uint8_t bestIndex = 0;
    float bestLoad = loads[0];
    for (size_t i = 1; i < count; ++i) {
        if (loads[i] < bestLoad) {
            bestLoad = loads[i];
            bestIndex = static_cast<uint8_t>(i);
        }
    }
    return bestIndex;
}

inline void rtrAssignInitialFrequencies(
    RtrUserRecord *users, size_t userCount,
    size_t dataFrequencyCount
) {
    if (dataFrequencyCount == 0) return;
    float loads[256] = {};
    if (dataFrequencyCount > (sizeof(loads) / sizeof(loads[0]))) return;

    for (size_t userIndex = 0; userIndex < userCount; ++userIndex) {
        RtrUserRecord &user = users[userIndex];
        if (!user.active || user.deviceCount == 0) continue;
        uint8_t selected = rtrLeastLoadedFrequency(loads, dataFrequencyCount);
        user.frequencyIndex = selected;
        loads[selected] += user.averageMessageBytes * (user.deviceCount > 0 ? 1.0f : 0.0f);
    }
}

inline bool rtrHasAvailableDeviceForUser(
    const RtrUserRecord &user, const RtrDeviceRecord *devices, uint32_t now
) {
    for (uint8_t i = 0; i < user.deviceCount; ++i) {
        const RtrDeviceState state = devices[user.deviceIndexes[i]].state;
        const bool temporarilyUnavailable =
            state == RtrDeviceState::Faulted || state == RtrDeviceState::TimedOut;
        if (!temporarilyUnavailable || rtrTimeReached(now, user.timeoutUntil)) {
            return true;
        }
    }
    return false;
}

inline int16_t rtrNextAvailableDeviceForUser(
    RtrUserRecord &user, const RtrDeviceRecord *devices, uint32_t now
) {
    if (user.deviceCount == 0) return -1;
    for (uint8_t attempt = 0; attempt < user.deviceCount; ++attempt) {
        uint8_t offset = static_cast<uint8_t>(
            (user.nextDeviceCursor + attempt) % user.deviceCount
        );
        uint16_t deviceIndex = user.deviceIndexes[offset];
        const RtrDeviceRecord &device = devices[deviceIndex];
        if ((device.state == RtrDeviceState::Faulted ||
             device.state == RtrDeviceState::TimedOut) &&
            !rtrTimeReached(now, user.timeoutUntil)) continue;
        user.nextDeviceCursor = static_cast<uint8_t>((offset + 1) % user.deviceCount);
        return static_cast<int16_t>(deviceIndex);
    }
    return -1;
}

inline int16_t rtrNextUserForFrequency(
    RtrFrequencySlot &frequency,
    RtrUserRecord *users, const RtrDeviceRecord *devices,
    uint32_t now
) {
    if (frequency.userCount == 0) return -1;
    for (uint16_t attempt = 0; attempt < frequency.userCount; ++attempt) {
        uint16_t offset = static_cast<uint16_t>(
            (frequency.queueCursor + attempt) % frequency.userCount
        );
        uint16_t userIndex = frequency.userIndexes[offset];
        RtrUserRecord &user = users[userIndex];
        if (!user.active) continue;
        if (!rtrTimeReached(now, user.timeoutUntil)) continue;
        if (!rtrHasAvailableDeviceForUser(user, devices, now)) continue;
        frequency.queueCursor = static_cast<uint16_t>((offset + 1) % frequency.userCount);
        return static_cast<int16_t>(userIndex);
    }
    return -1;
}

// Move at most one heavy user per rebalance pass. This hysteresis avoids
// oscillation when EWMA estimates are close or still warming up.
inline bool rtrRebalanceOneUser(
    RtrUserRecord *users, size_t userCount,
    const RtrFrequencySlot *frequencies,
    size_t dataFrequencyCount,
    float minimumDifferenceBytes = 64.0f,
    float imbalanceRatio = 1.35f
) {
    if (dataFrequencyCount < 2 || dataFrequencyCount > 255) return false;

    float loads[256] = {};
    rtrComputeFrequencyLoads(users, userCount, dataFrequencyCount, loads);

    uint8_t heaviest = 0;
    uint8_t lightest = 0;
    for (uint8_t i = 1; i < dataFrequencyCount; ++i) {
        if (loads[i] > loads[heaviest]) heaviest = i;
        if (loads[i] < loads[lightest]) lightest = i;
    }
    if (heaviest == lightest) return false;
    if (loads[heaviest] <= loads[lightest] * imbalanceRatio + minimumDifferenceBytes) {
        return false;
    }

    int16_t candidate = -1;
    float largestWeight = -1.0f;
    for (size_t userIndex = 0; userIndex < userCount; ++userIndex) {
        const RtrUserRecord &user = users[userIndex];
        if (!user.active || user.deviceCount == 0 || user.frequencyIndex != heaviest) continue;
        if (frequencies[heaviest].currentUserIndex == userIndex) continue;
        if (user.averageMessageBytes > largestWeight) {
            largestWeight = user.averageMessageBytes;
            candidate = static_cast<int16_t>(userIndex);
        }
    }
    if (candidate < 0) return false;

    RtrUserRecord &user = users[candidate];
    const float oldDifference = loads[heaviest] - loads[lightest];
    const float newHeavy = loads[heaviest] - user.averageMessageBytes;
    const float newLight = loads[lightest] + user.averageMessageBytes;
    const float newDifference = newHeavy >= newLight
        ? newHeavy - newLight
        : newLight - newHeavy;
    if (oldDifference - newDifference < minimumDifferenceBytes) return false;

    user.frequencyIndex = lightest;
    return true;
}

inline void rtrRecordUserMessageLength(RtrUserRecord &user, uint32_t payloadBytes) {
    const float sample = static_cast<float>(payloadBytes);
    // EWMA alpha=1/8; resilient to one unusual long or short turn.
    user.averageMessageBytes = user.averageMessageBytes * 0.875f + sample * 0.125f;
    if (user.averageMessageBytes < 1.0f) user.averageMessageBytes = 1.0f;
}

#endif  // RTR_MASTER_SCHEDULER_H
