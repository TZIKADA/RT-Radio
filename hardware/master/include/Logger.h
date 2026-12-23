#pragma once

#include <Arduino.h>

#include <cstddef>
#include <cstdio>

enum class LogLevel {
  Info,
  Warn,
  Error,
};
constexpr LogLevel LOG_LEVEL = LogLevel::Info;
constexpr std::size_t LOG_BUFFER_SIZE = 256;

class Log {
private:
  template <typename... Args>
  static void write(LogLevel level, const char *tag, const char *fmt,
                    Args... args) {
    if (level < LOG_LEVEL) {
      return;
    }
    char buffer[LOG_BUFFER_SIZE];
    snprintf(buffer, sizeof(buffer), fmt, args...);
    Serial.printf("[%s] %s\n", tag, buffer);
  }

public:
  template <typename... Args> static void info(const char *fmt, Args... args) {
    write(LogLevel::Info, "INFO", fmt, args...);
  }

  template <typename... Args> static void warn(const char *fmt, Args... args) {
    write(LogLevel::Warn, "WARN", fmt, args...);
  }

  template <typename... Args> static void error(const char *fmt, Args... args) {
    write(LogLevel::Error, "ERROR", fmt, args...);
  }
};
