#include "logger_run_board.h"

// The test runs the hooks and the config, not the boot code of the board. As
// internal functions nobody calls, these take no part in the link.
__attribute__((internal_linkage)) bool init_board();
__attribute__((internal_linkage)) void poll_board();
extern "C" __attribute__((internal_linkage)) void app_main();
#pragma clang diagnostic ignored "-Wunused-function"
#include "../firmware/esp-idf-waveshare-sim7670g/logger/main.cpp"

#include "logger_run_card.h"

namespace board {
bool gauge_read(void *, std::uint8_t, std::uint8_t, std::span<std::uint8_t>) {
  return false;
}
bool gauge_write(void *, std::uint8_t, std::uint8_t,
                 std::span<const std::uint8_t>) {
  return false;
}
int gauge_last_error() { return 0; }
} // namespace board
// The modem and its fix. The Thing of the test is fixed, so no fix is used.
bool opensensor::gnss::latest(Fix &) { return false; }
esp_err_t gpio_config(const gpio_config_t *) { return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t, std::uint32_t) { return ESP_OK; }

namespace runboard {
bool begin() {
  config::set_sensor_policy(kSensorPolicy);
  return oslogger::begin(kLoggerConfig, kHooks, true);
}
const char *label(bool changed) {
  return changed
             ? "thing.deployment_id=second\nsensor.serial=PMS5003T-202608012"
             : "thing.deployment_id=first\nsensor.vendor=Plantower\n"
               "sensor.model=PMS5003T\nsensor.serial=PMS5003T-202608011";
}
void sensors(std::int64_t now_us, bool answered) {
  latest = {};
  sen63c_snapshot = {};
  sps30_snapshot = {};
  // The parser counts errors with no good frame too.
  latest.checksum_errors = 5;
  latest.length_errors = 6;
  if (!answered)
    return;
  // A frame of firmware 145 through the parser of the board. PM2.5 is 5.
  std::array<std::uint8_t, 32> bytes{0x42, 0x4d, 0, 28};
  for (std::size_t i = 0; i < 10; ++i)
    bytes[5 + 2 * i] = static_cast<std::uint8_t>(i + 1);
  bytes[25] = 215; // 21.5 C
  bytes[26] = 1;
  bytes[27] = 149; // 40.5 %
  bytes[28] = 145;
  std::uint16_t sum = 0;
  for (std::size_t i = 0; i < 30; ++i)
    sum = static_cast<std::uint16_t>(sum + bytes[i]);
  bytes[30] = static_cast<std::uint8_t>(sum >> 8);
  bytes[31] = static_cast<std::uint8_t>(sum);
  for (const auto byte : bytes)
    if (const auto frame = parser.push(byte))
      take_frame(latest, *frame, now_us - 250000);
  latest.last_wake_mono_us = now_us - 120000000;
  std::snprintf(sen63c_snapshot.firmware.data(),
                sen63c_snapshot.firmware.size(), "4.0");
  std::snprintf(sps30_snapshot.firmware.data(), sps30_snapshot.firmware.size(),
                "2.3");
  sen63c_snapshot.present = sps30_snapshot.present = true;
}
void poll() { oslogger::poll(); }
bool restore(const char *) { return false; }
} // namespace runboard
