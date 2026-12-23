#pragma once
#include "esp_err.h"
#include <cstdint>
esp_err_t esp_flash_get_size(void *chip, std::uint32_t *bytes);
