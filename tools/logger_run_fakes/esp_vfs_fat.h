#pragma once
#include "esp_err.h"
#include <cstdint>
inline esp_err_t esp_vfs_fat_info(const char *, std::uint64_t *total,
                                  std::uint64_t *free) {
  *total = 32000000000ULL;
  *free = 16000000000ULL;
  return ESP_OK;
}
