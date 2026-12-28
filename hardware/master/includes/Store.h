#pragma once

#include <queue>

// Equivalent exchange, lol (the original name was Alchemist)
template <typename T> class Store {
private:
  std::queue<T> queue_;

public:
  template <typename Range>
  Store(Range &&items)
      : queue_(std::deque<T>(std::make_move_iterator(std::begin(items)),
                             std::make_move_iterator(std::end(items)))) {}

  T exchange(T in) {
    T out = std::move(queue_.front());
    queue_.pop();
    queue_.push(std::move(in));
    return out;
  }

  T steal() {
    T out = std::move(queue_.front());
    queue_.pop();
    return out;
  }
};
