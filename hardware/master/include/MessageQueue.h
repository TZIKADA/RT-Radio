#pragma once

#include "Config.h"
#include "Message.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <cstdint>
#include <memory>
#include <utility>

class MessageQueue {
public:
  using Item = std::pair<std::uint32_t, Message>; // frequency, message

  MessageQueue()
      : handle_(xQueueCreate(MESSAGE_QUEUE_LENGTH, sizeof(Item *))) {}
  MessageQueue(const MessageQueue &) = delete;
  MessageQueue &operator=(const MessageQueue &) = delete;

  bool enqueue(std::uint32_t frequency, Message message,
               TickType_t timeout = portMAX_DELAY) {
    auto item = std::make_unique<Item>(frequency, std::move(message));
    Item *raw = item.get();
    if (xQueueSend(handle_, &raw, timeout) != pdPASS) {
      return false;
    }
    item.release();
    return true;
  }

  std::unique_ptr<Item> dequeue(TickType_t timeout = portMAX_DELAY) {
    Item *raw = nullptr;
    if (xQueueReceive(handle_, &raw, timeout) != pdPASS) {
      return nullptr;
    }
    return std::unique_ptr<Item>(raw);
  }

private:
  QueueHandle_t handle_;
};
