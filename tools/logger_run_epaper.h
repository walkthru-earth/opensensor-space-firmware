#pragma once

// The two e-paper boards have the same sensor and the same hooks. Include
// after the main.cpp of the board.
#include "logger_run_board.h"
#include "logger_run_card.h"

#include <cstdio>

namespace runboard {
bool begin() { return oslogger::begin(kLoggerConfig, kHooks, true); }
void sensors(std::int64_t now_us, bool answered) {
  snapshot = {};
  if (!answered)
    return;
  snapshot.present = true;
  std::snprintf(snapshot.model.data(), snapshot.model.size(), "SEN63C");
  std::snprintf(snapshot.firmware.data(), snapshot.firmware.size(), "4.0");
  snapshot.measuring = snapshot.has_values = snapshot.has_device_status = true;
  snapshot.start_mono_us = now_us - 120000000;
  snapshot.received_mono_us = now_us - 250000;
  snapshot.values.pm1_ug_m3 = 1.5F;
  // A different value in each row, so a chart point names its row.
  snapshot.values.pm25_ug_m3 = static_cast<float>(now_us / 10000000);
  snapshot.values.pm4_ug_m3 = 5.5F;
  snapshot.values.pm10_ug_m3 = 7.5F;
  snapshot.values.temperature_c = 21.5F;
  snapshot.values.relative_humidity_percent = 40.5F;
  snapshot.values.co2_ppm = std::int16_t{612};
}
const char *label(bool changed) {
  return changed ? "thing.deployment_id=second" : "thing.deployment_id=first";
}
void poll() { oslogger::poll(); }
} // namespace runboard
