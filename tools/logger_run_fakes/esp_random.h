#pragma once
#include <cstddef>
#include <cstdint>
// Fixed bytes, so each run of the test gives the same ids.
inline std::uint32_t fake_random_state = 71;
inline std::uint32_t esp_random() {
  return fake_random_state = fake_random_state * 1664525U + 1013904223U;
}
inline void esp_fill_random(void *output, std::size_t size) {
  auto *bytes = static_cast<std::uint8_t *>(output);
  for (std::size_t i = 0; i < size; ++i)
    bytes[i] = static_cast<std::uint8_t>(esp_random() >> 24);
}
