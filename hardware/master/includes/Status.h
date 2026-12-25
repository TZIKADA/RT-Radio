#pragma once

#include "Timer.h"

constexpr unsigned int LOAD_SMOOTHING_FACTOR = 15;

class Status {
private:
  Timer timer_{};
  std::chrono::milliseconds load_{};
  unsigned int failed_count_ = 0;

public:
  const Timer &timer() const { return timer_; }
  Timer &timer() { return timer_; }

  std::chrono::milliseconds load() const { return load_; }
  void update_load() {
    load_ = (load_ * LOAD_SMOOTHING_FACTOR + timer_.elapsed_ms()) /
            (LOAD_SMOOTHING_FACTOR + 1);
  }

  void add_fail() { ++failed_count_; }
  void reset_fails() { failed_count_ = 0; }
};
