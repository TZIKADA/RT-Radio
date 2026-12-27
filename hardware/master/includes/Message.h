#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

class Message {
private:
  using Map = std::unordered_map<uint32_t, std::vector<uint64_t>>;
  using Content = std::variant<uint64_t, Map>;

  Content content_;

public:
  std::vector<uint8_t> serialize() const {
    std::vector<uint8_t> out;
    auto put = [&](const auto &v) {
      auto p = reinterpret_cast<const uint8_t *>(&v);
      out.insert(out.end(), p, p + sizeof v);
    };

    put(uint8_t(content_.index()));
    if (auto *value = std::get_if<uint64_t>(&content_)) {
      put(*value);
    } else {
      const auto &map = std::get<Map>(content_);
      put(uint32_t(map.size()));
      for (const auto &[key, ids] : map) {
        put(key);
        put(uint32_t(ids.size()));
        for (auto id : ids)
          put(id);
      }
    }
    return out;
  }

  bool deserialize(std::span<const uint8_t> in) {
    auto get = [&](auto &v) {
      if (in.size() < sizeof v)
        return false;
      std::memcpy(&v, in.data(), sizeof v);
      in = in.subspan(sizeof v);
      return true;
    };

    uint8_t index;
    if (!get(index) || index > 1)
      return false;
    if (index == 0) {
      uint64_t value;
      if (!get(value) || !in.empty())
        return false;
      content_ = value;
      return true;
    }

    uint32_t count;
    if (!get(count))
      return false;
    Map map;
    while (count--) {
      uint32_t key, n;
      if (!get(key) || !get(n) || n > in.size() / sizeof(uint64_t))
        return false;
      std::vector<uint64_t> ids(n);
      for (auto &id : ids)
        get(id);
      if (!map.emplace(key, std::move(ids)).second)
        return false;
    }
    if (!in.empty())
      return false;
    content_ = std::move(map);
    return true;
  }
};
