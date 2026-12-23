#pragma once

#include <chrono>

class Timer {
private:
  std::chrono::steady_clock::time_point start_time_{};

public:
  void start() { start_time_ = std::chrono::steady_clock::now(); }

  std::chrono::steady_clock::duration elapsed() const {
    return std::chrono::steady_clock::now() - start_time_;
  }

  std::chrono::milliseconds elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed());
  }
};

constexpr unsigned int MAX_FAILED_COUNT = 3;
constexpr unsigned int LOAD_SMOOTHING_FACTOR = 15;

class InterfaceStatus {
private:
  Timer timer_{};
  unsigned int failed_count_ = 0;

public:
  const Timer &timer() const { return timer_; }
  Timer &timer() { return timer_; }

  std::chrono::milliseconds elapsed_ms() const { return timer_.elapsed_ms(); }
  void reset_timer() { timer_.start(); }

  void add_fail() { ++failed_count_; }
  void reset_fails() { failed_count_ = 0; }
  bool is_up() const { return failed_count_ < MAX_FAILED_COUNT; }
  bool exceeded_fails() const { return failed_count_ > MAX_FAILED_COUNT; }
};

class UserStatus {
private:
  std::chrono::milliseconds load_{};

public:
  std::chrono::milliseconds load() const { return load_; }

  void update_load(std::chrono::milliseconds elapsed) {
    load_ =
        (load_ * LOAD_SMOOTHING_FACTOR + elapsed) / (LOAD_SMOOTHING_FACTOR + 1);
  }
};
