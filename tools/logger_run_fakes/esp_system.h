#pragma once
#include "sdkconfig.h"
#include <cstdlib>
enum esp_reset_reason_t { ESP_RST_UNKNOWN, ESP_RST_POWERON };
inline esp_reset_reason_t esp_reset_reason() { return ESP_RST_POWERON; }
[[noreturn]] inline void esp_restart() { std::abort(); }
