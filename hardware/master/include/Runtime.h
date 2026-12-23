#pragma once

#include "Config.h"
#include "InterfaceList.h"
#include "Logger.h"
#include "MessageQueue.h"
#include "SupabaseFetcher.h"
#include "UserList.h"
#include "WifiService.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

namespace runtime {

inline SupabaseFetcher supabase;
inline Wifi wifi;

inline InterfaceList advertisers;
inline InterfaceList listeners;

inline UserList users;
inline MessageQueue messages;

inline std::array<std::vector<std::size_t>, std::size(LISTENER_INTERFACES)>
    listeners_to_users;
inline std::array<std::uint32_t, std::size(LISTENER_INTERFACES)>
    listeners_to_frequencies;

inline void start_listeners() {
  auto &list = listeners.all();
  for (std::size_t i = 0; i < list.size(); ++i) {
    list[i].status().reset_timer();
    if (!list[i].start_listening(listeners_to_frequencies[i])) {
      Log::error("%s: could not start listening", list[i].name().c_str());
    }
  }
}

} // namespace runtime
