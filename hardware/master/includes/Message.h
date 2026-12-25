#pragma once

#include "../dependancies/zpp_bits-4.7.7/zpp_bits.h"

#include <cstdint>
#include <span>
#include <utility>
#include <variant>
#include <vector>

enum class MessageType : uint8_t {
  News,
  Wakeup,
};

class Message {
private:
  using Content = std::variant<uint32_t, std::vector<std::vector<uint64_t>>>;

  MessageType type_{};
  Content content_;

public:
  Message(MessageType type, Content target)
      : type_(type), content_(std::move(target)) {}

  Message(std::span<const uint8_t> bytes) { (void)deserialize(bytes); }

  std::vector<uint8_t> serialize() const {
    std::vector<uint8_t> bytes;
    (void)zpp::bits::out{bytes}(type_, content_);
    return bytes;
  }

  bool deserialize(std::span<const uint8_t> bytes) {
    zpp::bits::in in{bytes, zpp::bits::alloc_limit<4096>{}};
    return !zpp::bits::failure(in(type_, content_));
  }
};
