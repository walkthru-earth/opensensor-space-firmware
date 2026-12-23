#pragma once
#include "FreeRTOS.h"
#include <cstddef>
#include <cstring>
#include <deque>
#include <vector>
// Copies the bytes of an item like the FreeRTOS queue.
struct FakeQueue {
  std::size_t capacity;
  std::size_t item_bytes;
  std::deque<std::vector<unsigned char>> items{};
};
using QueueHandle_t = FakeQueue *;
inline QueueHandle_t xQueueCreate(std::size_t capacity, std::size_t bytes) {
  static std::deque<FakeQueue> all;
  return &all.emplace_back(
      FakeQueue{.capacity = capacity, .item_bytes = bytes});
}
inline int xQueueSend(QueueHandle_t queue, const void *item, TickType_t) {
  if (queue->items.size() >= queue->capacity)
    return pdFALSE;
  const auto *bytes = static_cast<const unsigned char *>(item);
  queue->items.emplace_back(bytes, bytes + queue->item_bytes);
  return pdTRUE;
}
inline int xQueuePeek(QueueHandle_t queue, void *out, TickType_t) {
  if (queue->items.empty())
    return pdFALSE;
  std::memcpy(out, queue->items.front().data(), queue->item_bytes);
  return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t queue, void *out, TickType_t wait) {
  if (!xQueuePeek(queue, out, wait))
    return pdFALSE;
  queue->items.pop_front();
  return pdTRUE;
}
inline int xQueueReset(QueueHandle_t queue) {
  queue->items.clear();
  return pdPASS;
}
inline unsigned uxQueueMessagesWaiting(QueueHandle_t queue) {
  return static_cast<unsigned>(queue->items.size());
}
