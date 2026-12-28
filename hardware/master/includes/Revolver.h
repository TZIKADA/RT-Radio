#pragma once

#include <vector>

template <typename T> class Revolver {
private:
  std::vector<T> items_;
  std::size_t current_ = 0;

public:
  Revolver() = default;

  template <typename Range> Revolver(Range &&items) {
    items_ = std::move(items);
  }

  std::vector<T> &all() { return items_; }

  T *trigger() { return items_.empty() ? nullptr : &items_[current_]; }

  void rotate() { current_ = (current_ + 1) % items_.size(); }
};
