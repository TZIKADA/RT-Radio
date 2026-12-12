#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../slaves/rtr-radio/src/rtr-radio-wire.h"
#include "../master/rtr-scheduler.h"

static void testWireFrames() {
    char buffer[RTR_WIRE_MAX_LENGTH + 1] = {};
    RtrWireFrame parsed;

    assert(rtrWireFormatAdvertisement(buffer, sizeof(buffer), 7, 42, 915000000, 120000));
    assert(rtrWireDecode(buffer, parsed));
    assert(parsed.type == RtrMessageType::Advertisement);
    assert(parsed.sequence == 7 && parsed.userId == 42);
    assert(parsed.frequencyHz == 915000000 && parsed.ttlMs == 120000);

    assert(rtrWireFormatWakeup(buffer, sizeof(buffer), 8, 42, 108, 916000000, 12000));
    assert(rtrWireDecode(buffer, parsed));
    assert(parsed.type == RtrMessageType::Wakeup);
    assert(parsed.userId == 42 && parsed.deviceId == 108);
    assert(parsed.frequencyHz == 916000000 && parsed.ttlMs == 12000);

    assert(rtrWireFormatFin(buffer, sizeof(buffer), 8, 42, 108, 345, 128));
    assert(rtrWireDecode(buffer, parsed));
    assert(parsed.type == RtrMessageType::Fin);
    assert(parsed.turnMs == 345 && parsed.payloadBytes == 128);

    assert(!rtrWireDecode("W|2|1|42|108|915000000|10", parsed));
    assert(!rtrWireDecode("F|1|nope|42|108|20|3", parsed));
    assert(!rtrWireDecode("X|1|1|42|915000000|10", parsed));
    assert(!rtrWireDecode("W|1|1|42|108|915000000|10|overflow", parsed));
    assert(!rtrWireDecode("A|1|1|0|915000000|10", parsed));
    assert(!rtrWireDecode("F|1|18446744073709551616|42|108|20|3", parsed));
}

static void addDevice(RtrUserRecord &user, RtrDeviceRecord *devices,
                      uint16_t &deviceCount, uint64_t id) {
    RtrDeviceRecord &device = devices[deviceCount];
    device.databaseId = id;
    device.protocol = RtrDeviceProtocol::Mistry;
    device.state = RtrDeviceState::Idle;
    user.deviceIndexes[user.deviceCount++] = deviceCount++;
}


static void testRadioHeadEnvelope() {
    char body[RTR_WIRE_MAX_LENGTH + 1] = {};
    uint8_t packet[RTR_RADIO_PACKET_MAX_LENGTH] = {};
    size_t packetLength = 0;
    char decoded[RTR_WIRE_MAX_LENGTH + 1] = {};

    assert(rtrWireFormatFin(body, sizeof(body), 9, 42, 108, 12, 3));
    assert(rtrWireWrapRadioPacket(
        body, packet, sizeof(packet), packetLength
    ));
    assert(packetLength == strlen(body) + RTR_RADIOHEAD_HEADER_LENGTH);
    assert(packet[0] == 0xFF && packet[1] == 0xFF);
    assert(rtrWireUnwrapRadioPacket(
        packet, packetLength, decoded, sizeof(decoded)
    ));
    assert(strcmp(body, decoded) == 0);

    packet[0] = 'F';
    assert(!rtrWireUnwrapRadioPacket(
        packet, packetLength, decoded, sizeof(decoded)
    ));
    assert(!rtrWireWrapRadioPacket(
        body, packet, strlen(body), packetLength
    ));
}

static void testSchedulerQueuesAndTimeouts() {
    RtrUserRecord users[3];
    RtrDeviceRecord devices[4];
    RtrFrequencySlot frequencies[2];
    uint16_t deviceCount = 0;

    users[0].active = true;
    users[0].databaseId = 10;
    users[0].averageMessageBytes = 80.0f;
    addDevice(users[0], devices, deviceCount, 100);
    addDevice(users[0], devices, deviceCount, 101);
    devices[0].userIndex = 0;
    devices[1].userIndex = 0;

    users[1].active = true;
    users[1].databaseId = 11;
    users[1].averageMessageBytes = 90.0f;
    addDevice(users[1], devices, deviceCount, 110);
    devices[2].userIndex = 1;

    users[2].active = true;
    users[2].databaseId = 12;
    users[2].averageMessageBytes = 70.0f;
    addDevice(users[2], devices, deviceCount, 120);
    devices[3].userIndex = 2;

    users[0].frequencyIndex = 0;
    users[1].frequencyIndex = 0;
    users[2].frequencyIndex = 1;
    frequencies[0].frequencyHz = 915000000;
    frequencies[1].frequencyHz = 916000000;
    rtrRebuildFrequencyQueues(users, 3, frequencies, 2);

    assert(frequencies[0].userCount == 2);
    assert(frequencies[1].userCount == 1);
    assert(rtrNextUserForFrequency(frequencies[0], users, devices, 100) == 0);
    assert(rtrNextUserForFrequency(frequencies[0], users, devices, 100) == 1);

    users[0].timeoutUntil = 200;
    frequencies[0].queueCursor = 0;
    assert(rtrNextUserForFrequency(frequencies[0], users, devices, 199) == 1);
    frequencies[0].queueCursor = 0;
    assert(rtrNextUserForFrequency(frequencies[0], users, devices, 200) == 0);

    // A faulted device does not prevent the user's other device from being used.
    devices[0].state = RtrDeviceState::Faulted;
    users[0].timeoutUntil = 600;
    users[0].nextDeviceCursor = 0;
    assert(rtrNextAvailableDeviceForUser(users[0], devices, 500) == 1);
    users[0].nextDeviceCursor = 0;
    assert(rtrNextAvailableDeviceForUser(users[0], devices, 600) == 0);

    // Timed-out devices do not count as available before the user lease ends.
    devices[0].state = RtrDeviceState::TimedOut;
    devices[1].state = RtrDeviceState::TimedOut;
    assert(!rtrHasAvailableDeviceForUser(users[0], devices, 599));
    assert(rtrHasAvailableDeviceForUser(users[0], devices, 600));
}

static void testLoadBalancingAndPreservedTurns() {
    RtrUserRecord users[3];
    RtrDeviceRecord devices[3];
    RtrFrequencySlot frequencies[2];
    for (uint16_t i = 0; i < 3; ++i) {
        users[i].active = true;
        users[i].databaseId = 20 + i;
        users[i].deviceCount = 1;
        users[i].deviceIndexes[0] = i;
        devices[i].databaseId = 200 + i;
        devices[i].userIndex = i;
        devices[i].state = RtrDeviceState::Idle;
    }
    users[0].frequencyIndex = 0;
    users[1].frequencyIndex = 0;
    users[2].frequencyIndex = 1;
    users[0].averageMessageBytes = 220.0f;
    users[1].averageMessageBytes = 180.0f;
    users[2].averageMessageBytes = 60.0f;

    frequencies[0].frequencyHz = 915000000;
    frequencies[1].frequencyHz = 916000000;
    frequencies[1].state = RtrFrequencyState::WaitingForFin;
    frequencies[1].currentUserIndex = 2;
    frequencies[1].currentDeviceIndex = 2;
    frequencies[1].currentSequence = 99;
    frequencies[1].turnDeadline = 1000;

    assert(rtrRebalanceOneUser(users, 3, frequencies, 2));
    assert(users[0].frequencyIndex == 1);
    assert(frequencies[1].state == RtrFrequencyState::WaitingForFin);
    assert(frequencies[1].currentUserIndex == 2);

    rtrRebuildFrequencyQueues(users, 3, frequencies, 2);
    assert(frequencies[1].state == RtrFrequencyState::WaitingForFin);
    assert(frequencies[1].currentSequence == 99);
    assert(frequencies[1].userCount == 2);

    float loads[2] = {};
    rtrComputeFrequencyLoads(users, 3, 2, loads);
    assert(loads[0] == 180.0f);
    assert(loads[1] == 280.0f);

    float previous = users[2].averageMessageBytes;
    rtrRecordUserMessageLength(users[2], 260);
    assert(users[2].averageMessageBytes > previous);
    assert(users[2].averageMessageBytes < 260.0f);
}

int main() {
    testWireFrames();
    testRadioHeadEnvelope();
    testSchedulerQueuesAndTimeouts();
    testLoadBalancingAndPreservedTurns();
    puts("RT-Radio native scheduler and wire tests passed.");
    return 0;
}
