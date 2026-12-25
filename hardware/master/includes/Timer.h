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
