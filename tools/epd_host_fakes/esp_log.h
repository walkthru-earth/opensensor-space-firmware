#pragma once
// Compiled as a call, so a bad format or an unused variable still shows.
#include <cstdio>
#define ESP_LOGE(tag, ...)                                                     \
  static_cast<void>(tag),                                                      \
      static_cast<void>(std::snprintf(nullptr, 0, __VA_ARGS__))
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI ESP_LOGE
