#include "../firmware/esp-idf-cores3/bringup/telemetry_logger.cpp"

#include "logger_run_board.h"

// main.cpp owns the card and the PMS UART. Neither is under test here.
namespace telemetry {
bool remount_sd() { return true; }
std::uint32_t sd_cluster_bytes() { return 32768; }
std::uint32_t sd_volume_serial() { return 7; }
bool sd_present() { return true; }
bool sd_free_bytes(std::uint64_t &free_bytes) {
  free_bytes = 16000000000ULL;
  return true;
}
std::expected<void, ossensor::pmsa003::InitError> probe_pms() { return {}; }
} // namespace telemetry

namespace runboard {
namespace {
telemetry::PmsSnapshot pms;
}
bool begin() { return telemetry::begin_logger(true, nullptr); }
void sensors(std::int64_t now_us, bool answered) {
  pms = {};
  // The parser counts errors with no good frame too.
  pms.checksum_errors = 5;
  pms.length_errors = 6;
  if (!answered)
    return;
  pms.present = true;
  pms.firmware = 151;
  pms.received_mono_us = now_us - 250000;
  pms.last_wake_mono_us = now_us - 120000000;
  for (std::uint16_t i = 0; i < 12; ++i)
    pms.values[i] = static_cast<std::uint16_t>(10 + i);
}
const char *label(bool changed) {
  return changed ? "thing.deployment_id=second" : "thing.deployment_id=first";
}
void poll() { telemetry::poll_logger(pms); }
bool restore(const char *) { return false; }
} // namespace runboard
