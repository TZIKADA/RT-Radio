#pragma once

#include <vector>

template <typename T> class Iterator {
private:
  std::vector<T> items_;
  std::size_t current_ = 0;

public:
  template <typename Range>
  Iterator(Range &items) : items_(std::move(items)) {}

  std::vector<T> &all() { return items_; }

  T *current() { return items_.empty() ? nullptr : &items_[current_]; }

  void next() { current_ = (current_ + 1) % items_.size(); }
};
