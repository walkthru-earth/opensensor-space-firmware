#pragma once
// Host stand in for ESP-IDF esp_err.h, only what fat_capacity.h and its test
// use.
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_INVALID_STATE = 0x103;
