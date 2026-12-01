#pragma once
// Host stand in for ESP-IDF esp_vfs_fat.h. The test scripts the next
// esp_vfs_fat_info result and reads back the path it was asked for.
#include "esp_err.h"

#include <cstdint>

namespace fat_host_fake {
inline esp_err_t result = ESP_OK;
inline std::uint64_t total_bytes = 0;
inline std::uint64_t free_bytes = 0;
inline const char *last_base = nullptr;
inline int calls = 0;
} // namespace fat_host_fake

inline esp_err_t esp_vfs_fat_info(const char *base, std::uint64_t *total,
                                  std::uint64_t *free) {
  ++fat_host_fake::calls;
  fat_host_fake::last_base = base;
  *total = fat_host_fake::total_bytes;
  *free = fat_host_fake::free_bytes;
  return fat_host_fake::result;
}
