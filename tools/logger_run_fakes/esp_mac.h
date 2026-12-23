#pragma once
#include "esp_err.h"
#include <cstdint>
#include <cstring>
constexpr int ESP_MAC_WIFI_STA = 0;
constexpr int ESP_MAC_EFUSE_FACTORY = 3;
inline esp_err_t esp_read_mac(std::uint8_t *mac, int) {
  constexpr std::uint8_t kBytes[6] = {2, 0, 0, 0, 0, 1};
  std::memcpy(mac, kBytes, sizeof(kBytes));
  return ESP_OK;
}
