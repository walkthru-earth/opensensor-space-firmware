#pragma once

// The board `opensensor` footer (#88) through the firmware's own
// oslogger::footer::build, with the Config fields the board passes to
// oslogger::begin. Include after the board telemetry_contract.h. Ids are
// placeholders, never a real thing.

#include <os_logger_boot_id.h>
#include <os_logger_footer.h>
#include <os_logger_sensors.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>

namespace footerfixture {
inline constexpr const char *kDevice = "0123456789ab";
inline constexpr const char *kThing = "00000000-0000-4000-8000-000000000000";
// The top bit is set, so the column boot_id of this boot is negative.
inline constexpr oslogger::BootId kBootId{.high = 0xf123456789abcdefULL,
                                          .low = 0x0123456789abcdefULL};
inline constexpr auto kBootText = kBootId.text();
inline constexpr const char *kBoot = kBootText.data();
// What the owner typed for the main sensor, and a clock for the `footer` mode.
inline constexpr const char *kTypedSerial = "fixture-serial-1";
inline constexpr oslogger::footer::Clock kClock{
    .anchor_utc_us = 1788890000000000, .anchor_mono_us = 15000000};

// What the board reports beside its constants.
struct Setup {
  oslogger::SensorList sensors;
  // True on a board whose main sensor is a Plantower.
  bool plantower = false;
};

// The fields of the board's oslogger::Config that the footer reads.
inline oslogger::Config board_config() {
  using namespace telemetry::contract;
  return {
      .schema_version = kSchemaVersion,
      .schema_name = kSchemaName,
      .firmware = kFirmware,
      .dictionary_version = kDictionaryVersion,
      .dictionary_uri = kDictionaryUri,
      .dictionary_sha256 = kDictionarySha256,
      .configuration_id = kConfigurationId,
      .configuration = kConfiguration,
      .time_semantics = kTimeSemantics,
      .board = kBoard,
      .descriptor = kTemplateJson,
      .descriptor_bytes = sizeof(kTemplateJson) - 1,
      .descriptor_sha256 = kDescriptorSha256,
      .template_href = kTemplateHref,
  };
}

// Keeps a report the way oslogger::report_sensor() does, or aborts.
inline void report(oslogger::SensorList &list,
                   const oslogger::SensorReport &sensor) {
  if (!list.report(sensor)) {
    std::fprintf(stderr, "sensor report refused\n");
    std::abort();
  }
}

// Builds into `out` or aborts, so a fixture never writes a file without it.
inline const char *build(std::span<char> out, const Setup &setup,
                         std::size_t row_groups, bool compressed,
                         const oslogger::footer::Clock &clock = kClock) {
  oslogger::footer::Health health{.heap_min_free_bytes = 151552,
                                  .psram_free_bytes = 7340032,
                                  .rows_dropped = 1,
                                  .sample_deadlines_missed = 2,
                                  .storage_errors = 3,
                                  .queue_high_water = 4,
                                  .sensor = std::nullopt};
  if (setup.plantower)
    health.sensor =
        oslogger::SensorErrors{.checksum = 5, .length = 6, .last_error = 7};
  const auto length = oslogger::footer::build(
      out, board_config(),
      {.device = kDevice, .thing = kThing, .boot = kBoot, .mobility = "fixed"},
      {.clock = clock,
       .sensors = setup.sensors.entries(),
       .typed_serial = kTypedSerial,
       .health = health},
      {.counter = 0,
       .row_groups = row_groups,
       .compression = compressed ? "LZ4_RAW" : "UNCOMPRESSED",
       .benchmark = false});
  if (!length || *length != std::strlen(out.data())) {
    std::fprintf(stderr, "footer build failed\n");
    std::abort();
  }
  return out.data();
}

// The `geo` key of the written rows, built by the firmware code from the
// writer's bounds of `column`, or aborts.
inline const char *geo(std::span<char> out, const telemetry::Writer &writer,
                       std::size_t column) {
  const auto length =
      oslogger::footer::build_geo(out, writer.point_bounds(column));
  if (!length || *length != std::strlen(out.data())) {
    std::fprintf(stderr, "geo build failed\n");
    std::abort();
  }
  return out.data();
}

// `footer` mode, the JSON the board writes for a full LZ4 file.
inline void print(const Setup &setup) {
  static char json[oslogger::footer::kMaxJsonBytes + 1];
  std::fputs(build(json, setup, 1, true), stdout);
}
} // namespace footerfixture
