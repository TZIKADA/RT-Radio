#pragma once

#include "Config.h"
#include "Interface.h"
#include "Logger.h"
#include "Message.h"
#include "Runtime.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>

namespace middleware {

// --- Frequencies ---

inline bool is_frequency_used(std::uint32_t frequency) {
  const auto &table = runtime::listeners_to_frequencies;
  return std::find(table.begin(), table.end(), frequency) != table.end();
}

// Searches the pool after `current`, wrapping around
inline std::optional<std::uint32_t>
next_unused_frequency(std::uint32_t current) {
  constexpr std::size_t size = std::size(LISTENERS_FREQUENCY_POOL);
  const auto *begin = std::begin(LISTENERS_FREQUENCY_POOL);
  const auto *found = std::find(begin, std::end(LISTENERS_FREQUENCY_POOL),
                                current);
  // an unknown frequency starts the search at the first entry
  const std::size_t start = found == std::end(LISTENERS_FREQUENCY_POOL)
                                ? 0
                                : (found - begin) + 1;

  for (std::size_t offset = 0; offset < size; ++offset) {
    const std::uint32_t candidate =
        LISTENERS_FREQUENCY_POOL[(start + offset) % size];
    if (!is_frequency_used(candidate)) {
      return candidate;
    }
  }
  return std::nullopt;
}

inline void switch_frequency(Interface &listener, std::size_t index) {
  std::uint32_t &frequency = runtime::listeners_to_frequencies[index];
  const auto next = next_unused_frequency(frequency);
  if (!next) {
    Log::error("%s: no unused frequency", listener.name().c_str());
    return;
  }

  frequency = *next;
  Log::warn("%s: switching to %lu Hz", listener.name().c_str(),
            (unsigned long)frequency);
  if (!listener.start_listening(frequency)) {
    Log::error("%s: could not start listening", listener.name().c_str());
  }
}

// --- Users ---

// Returns the next user of this listener and advances its position
inline User *next_user(std::size_t index) {
  const auto &assigned = runtime::listeners_to_users[index];
  if (assigned.empty()) {
    return nullptr;
  }

  std::size_t &position = runtime::listeners_to_next_user[index];
  position %= assigned.size();
  const std::size_t user_index = assigned[position];
  position = (position + 1) % assigned.size();

  auto &users = runtime::users.all();
  return user_index < users.size() ? &users[user_index] : nullptr;
}

inline void enqueue_wakeup(std::size_t index) {
  const User *user = next_user(index);
  if (user == nullptr) {
    return;
  }

  const Message wakeup(MessageType::Wakeup, 0, {user->id()});
  // timeout 0: a full queue must not stall the loop
  if (!runtime::messages.enqueue(runtime::listeners_to_frequencies[index],
                                 wakeup, 0)) {
    Log::warn("Queue full, dropped wakeup for user %llu",
              (unsigned long long)user->id());
  }
}

// --- Status ---

inline bool is_timed_out(const Interface &listener) {
  return listener.status().elapsed_ms() >= INTERFACE_TIMEOUT;
}

inline void mark_alive(Interface &listener) {
  listener.status().reset_fails();
  listener.status().reset_timer();
}

inline void handle_silence(Interface &listener, std::size_t index) {
  if (!is_timed_out(listener)) {
    return;
  }

  listener.status().add_fail();
  if (listener.status().exceeded_fails()) {
    switch_frequency(listener, index);
    listener.status().reset_fails(); // new frequency, new count
  }

  enqueue_wakeup(index);
  listener.status().reset_timer();
}

inline void handle_message(Interface &listener, const Message &message) {
  if (message.type() == MessageType::Wakeup) {
    mark_alive(listener);
  }
}

// --- Sequences ---

inline void poll_listener(Interface &listener, std::size_t index) {
  const auto message = listener.read();
  if (!message) {
    handle_silence(listener, index);
    return;
  }
  handle_message(listener, *message);
}

inline void poll_listeners() {
  auto &list = runtime::listeners.all();
  for (std::size_t i = 0; i < list.size(); ++i) {
    poll_listener(list[i], i);
  }
}

} // namespace middleware
