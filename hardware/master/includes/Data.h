#pragma once

#include "Status.h"

#include <cstdint>
#include <string>

// ======
// Device
// ======

class Device {
private:
  uint64_t id_;
  std::string name_;

public:
  Device(std::uint64_t id, std::string name)
      : id_(id), name_(std::move(name)) {}

  std::uint64_t id() const { return id_; }

  const std::string &name() const { return name_; }
};

// ====
// User
// ====

enum class Protocol {
  Mistry,
  RadioHead,
  RadioLib,
};
class User {
private:
  std::uint64_t id_;
  std::string name_;
  Protocol protocol_;
  std::vector<Device> devices_;
  Status status_;

public:
  User(std::uint64_t id, std::string name, Protocol protocol,
       std::vector<Device> devices)
      : id_(id), name_(std::move(name)), protocol_(protocol),
        devices_(std::move(devices)) {}

  std::uint64_t id() const { return id_; }

  const std::string &name() const { return name_; }

  Protocol protocol() const { return protocol_; }

  const std::vector<Device> &devices() const { return devices_; }

  const Status &status() const { return status_; }
  Status &status() { return status_; }
};
