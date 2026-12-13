#pragma once

#include <Arduino.h>
#include <ArduinoJson.h> // v7.x

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "data.h"
#include "supabase.h"

// ====
// Sync
// ====
inline bool parseProtocol(const char *raw, Protocol &out) {
  if (!raw) {
    return false;
  }
  std::string s(raw);
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  if (s == "mistry") {
    out = Protocol::Mistry;
  } else if (s == "radiohead") {
    out = Protocol::RadioHead;
  } else if (s == "radiolib") {
    out = Protocol::RadioLib;
  } else {
    return false;
  }
  return true;
}

// Fetch active users. `uuidToIndex` maps auth uuid -> index into `out`, which
// is needed because devices.owner_id is a uuid but our Device uses the int id.
inline bool fetchUsers(SupabaseClient &sb, std::vector<User> &out,
                       std::map<std::string, std::size_t> &uuidToIndex) {
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["uuid"] = true;
  filter[0]["name"] = true;

  JsonDocument doc;
  if (!supabaseGet(sb, "users", "select=id,uuid,name&active=eq.true&order=id",
                   filter, doc)) {
    return false;
  }

  out.clear();
  uuidToIndex.clear();
  for (JsonObject row : doc.as<JsonArray>()) {
    User u;
    u.set_id(row["id"].as<int>());
    u.set_name(row["name"] | "");
    uuidToIndex[row["uuid"].as<std::string>()] = out.size();
    out.push_back(std::move(u));
  }
  Serial.printf("Fetched %u users\n", (unsigned)out.size());
  return true;
}

// Fetch devices and attach each one to its owner.
inline bool fetchDevices(SupabaseClient &sb, std::vector<User> &us,
                         const std::map<std::string, std::size_t> &uuidToIndex) {
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["owner_id"] = true;
  filter[0]["protocol"] = true;
  filter[0]["name"] = true;

  JsonDocument doc;
  if (!supabaseGet(sb, "devices", "select=id,owner_id,protocol,name&order=id",
                   filter, doc)) {
    return false;
  }

  std::size_t count = 0;
  for (JsonObject row : doc.as<JsonArray>()) {
    auto it = uuidToIndex.find(row["owner_id"].as<std::string>());
    if (it == uuidToIndex.end()) {
      continue; // owner inactive or unknown
    }
    User &owner = us[it->second];

    Protocol proto;
    if (!parseProtocol(row["protocol"] | (const char *)nullptr, proto)) {
      Serial.printf("Skipping device %d: unknown protocol\n",
                    row["id"].as<int>());
      continue;
    }

    Device d;
    d.set_id(row["id"].as<int>());
    d.set_owner_id(owner.id()); // int id, not the uuid
    d.set_name(row["name"] | "");
    d.set_protocol(proto);
    owner.devices().push_back(std::move(d));
    ++count;
  }
  Serial.printf("Fetched %u devices\n", (unsigned)count);
  return true;
}

// Fill every interface's device queue with all users' devices.
// Makes sure there is at least one interface.
inline void rebuildQueues(std::vector<Interface> &ifs,
                          const std::vector<User> &us) {
  if (ifs.empty()) {
    ifs.emplace_back();
  }
  for (Interface &in : ifs) {
    in.queue().clear();
    for (const User &u : us) {
      for (const Device &d : u.devices()) {
        in.queue().push_back(d);
      }
    }
    if (in.current() >= in.queue().size()) {
      in.set_current(0);
    }
  }
}

inline bool syncFromSupabase(SupabaseClient &sb, std::vector<User> &users,
                             std::vector<Interface> &interfaces) {
  std::vector<User> fresh;
  std::map<std::string, std::size_t> uuidToIndex;

  if (!fetchUsers(sb, fresh, uuidToIndex)) {
    return false;
  }
  if (!fetchDevices(sb, fresh, uuidToIndex)) {
    return false;
  }

  users = std::move(fresh);
  rebuildQueues(interfaces, users);

  for (const User &u : users) {
    Serial.printf("User %d (%s): %u device(s)\n", u.id(), u.name().c_str(),
                  (unsigned)u.devices().size());
  }
  return true;
}
