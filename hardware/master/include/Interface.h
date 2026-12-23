#pragma once

#include "Logger.h"
#include "Message.h"
#include "Status.h"

#include <RadioLib.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class Interface {
private:
  std::string name_;
  SX1276 radio_;
  InterfaceStatus status_;

public:
  Interface(const char *name, const SX1276 &radio)
      : name_(name), radio_(radio) {}

  const std::string &name() const { return name_; }

  const InterfaceStatus &status() const { return status_; }
  InterfaceStatus &status() { return status_; }

  bool start_listening(std::uint32_t frequency) {
    const ConfigLoRa_t config{.frequency = frequency};
    if (radio_.begin(config) != RADIOLIB_ERR_NONE)
      return false;
    return radio_.startReceive() == RADIOLIB_ERR_NONE;
  }

  std::optional<Message> read() {
    if (radio_.checkIrq(RADIOLIB_IRQ_RX_DONE) <= 0) {
      return std::nullopt;
    }

    std::vector<std::uint8_t> payload(RADIOLIB_SX127X_MAX_PACKET_LENGTH);
    payload.resize(std::min(radio_.getPacketLength(), payload.size()));

    const int16_t state = radio_.readData(payload.data(), payload.size());

    radio_.startReceive();

    if (state != RADIOLIB_ERR_NONE) {
      if (state != RADIOLIB_ERR_RX_TIMEOUT) {
        Log::warn("%s: receive failed (%d)", name_.c_str(), state);
      }
      return std::nullopt;
    }

    if (!Message::is_valid(payload)) {
      Log::warn("%s: dropped malformed message (%u bytes)", name_.c_str(),
                (unsigned)payload.size());
      return std::nullopt;
    }
    return Message(payload);
  }
};
