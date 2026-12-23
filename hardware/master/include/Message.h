#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

//  News:   [type][frequency][user ids]
//  Wakeup: [type][user id]
enum class MessageType {
  News,
  Wakeup,
};

class Message {
private:
  template <typename T>
  static void append_bytes(std::vector<std::uint8_t> &out, const T &value) {
    const auto bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
    for (std::byte b : bytes) {
      out.push_back(static_cast<std::uint8_t>(b));
    }
  }

  template <typename T>
  static T read_bytes(const std::vector<std::uint8_t> &in, std::size_t offset) {
    std::array<std::byte, sizeof(T)> bytes;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
      bytes[i] = static_cast<std::byte>(in[offset + i]);
    }
    return std::bit_cast<T>(bytes);
  }

  static std::size_t header_size(MessageType type) {
    return type == MessageType::News ? 1 + sizeof(std::uint32_t) : 1;
  }

  static std::vector<std::uint64_t>
  read_targets(const std::vector<std::uint8_t> &in, std::size_t offset) {
    std::vector<std::uint64_t> targets;
    for (; offset + sizeof(std::uint64_t) <= in.size();
         offset += sizeof(std::uint64_t)) {
      targets.push_back(read_bytes<std::uint64_t>(in, offset));
    }
    return targets;
  }

  MessageType type_;
  std::uint32_t frequency_;
  std::vector<std::uint64_t> targets_;

public:
  Message(MessageType type, std::uint32_t frequency,
          std::vector<std::uint64_t> targets)
      : type_(type), frequency_(frequency), targets_(std::move(targets)) {}

  Message(const std::vector<std::uint8_t> &payload)
      : type_(static_cast<MessageType>(payload[0])),
        frequency_(type_ == MessageType::News
                       ? read_bytes<std::uint32_t>(payload, 1)
                       : 0),
        targets_(read_targets(payload, header_size(type_))) {}

  MessageType type() const { return type_; }

  std::vector<std::uint8_t> export_payload() const {
    std::vector<std::uint8_t> payload;
    payload.push_back(static_cast<std::uint8_t>(type_));

    if (type_ == MessageType::News)
      append_bytes(payload, frequency_);

    for (std::uint64_t target : targets_)
      append_bytes(payload, target);

    return payload;
  }

  static bool is_valid(const std::vector<std::uint8_t> &payload) {
    if (payload.empty() ||
        payload[0] > static_cast<std::uint8_t>(MessageType::Wakeup)) {
      return false;
    }

    const auto type = static_cast<MessageType>(payload[0]);
    const std::size_t header = header_size(type);
    if (payload.size() < header) {
      return false;
    }

    const std::size_t body = payload.size() - header;
    if (type == MessageType::Wakeup) {
      return body == sizeof(std::uint64_t);
    }
    return body % sizeof(std::uint64_t) == 0;
  }
};
