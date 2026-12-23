#pragma once

#include "Config.h"
#include "Interface.h"

#include <cstddef>
#include <span>
#include <vector>

class InterfaceList {
private:
  std::vector<Interface> interfaces_;
  std::size_t current_ = 0;

public:
  void load(std::span<const InterfaceConfig> config) {
    interfaces_.clear();
    current_ = 0;
    for (const auto &[name, radio] : config) {
      interfaces_.emplace_back(name, radio);
    }
  }

  std::vector<Interface> &all() { return interfaces_; }

  Interface *current() {
    return interfaces_.empty() ? nullptr : &interfaces_[current_];
  }

  Interface *next() {
    if (!interfaces_.empty()) {
      current_ = (current_ + 1) % interfaces_.size();
    }
    return current();
  }
};
