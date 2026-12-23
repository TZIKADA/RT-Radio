#pragma once

#include "Logger.h"
#include "SupabaseFetcher.h"
#include "User.h"

#include <cstddef>
#include <vector>

class UserList {
private:
  std::vector<User> users_;
  std::size_t current_ = 0;

public:
  bool load(SupabaseFetcher &supabase, WiFiClientSecure &client) {
    current_ = 0;
    if (!supabase.fetch_users(client, users_)) {
      Log::error("Failed to load users/devices from Supabase");
      return false;
    }
    return true;
  }

  std::vector<User> &all() { return users_; }

  User *current() { return users_.empty() ? nullptr : &users_[current_]; }

  User *next() {
    if (!users_.empty()) {
      current_ = (current_ + 1) % users_.size();
    }
    return current();
  }
};
