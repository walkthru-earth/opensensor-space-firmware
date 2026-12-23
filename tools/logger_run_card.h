#pragma once

// The card of a board, always mounted and half full, and a sensor bus on which
// nothing answers. The test hands over what the sensors said.
#include <cstdint>
#include <span>

namespace board {
bool remount_card() { return true; }
bool sd_buffer_unavailable_once() { return false; }
bool sd_bus_unavailable_once() { return false; }
bool card_present() { return true; }
std::uint32_t cluster_bytes() { return 32768; }
std::uint32_t volume_serial() { return 7; }
std::uint64_t storage_total_bytes() { return 32000000000ULL; }
std::uint64_t storage_used_bytes() { return 16000000000ULL; }
bool storage_free_bytes(std::uint64_t &free_bytes) {
  free_bytes = 16000000000ULL;
  return true;
}
bool sensor_write(void *, std::uint8_t, std::span<const std::uint8_t>) {
  return false;
}
bool sensor_read(void *, std::uint8_t, std::span<std::uint8_t>) {
  return false;
}
void sensor_delay_ms(void *, std::uint32_t) {}
int sensor_last_error() { return 0; }
} // namespace board
