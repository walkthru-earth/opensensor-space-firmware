#pragma once

// The latest PMSA003 frame the main loop hands to the logger. Pure, so the
// module table in sensor_modules.h and the host fixture use it without the
// BLE and logger headers of telemetry_logger.h.

#include <cstdint>

namespace telemetry {
struct PmsSnapshot {
  // cf1 PM1, PM2.5, PM10, atmospheric PM1, PM2.5, PM10, then the six particle
  // counts from 0.3 um up, in field order.
  std::uint16_t values[12]{};
  std::int64_t received_mono_us = 0;
  // Monotonic time of the last PMS wake (#39). Boot is 0, and a frame after a
  // silence moves it (contract::pms_wake_after_frame).
  std::int64_t last_wake_mono_us = 0;
  std::uint32_t frames = 0;
  std::uint32_t checksum_errors = 0;
  std::uint32_t length_errors = 0;
  std::uint8_t firmware = 0;
  std::uint8_t error = 0;
  bool present = false;
};
} // namespace telemetry
