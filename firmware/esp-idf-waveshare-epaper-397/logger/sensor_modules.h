#pragma once

// The ePaper-3.97 sensor module of the plugin contract (#17 step 5,
// docs/shared/plugins/README.md section 10). The board Hooks::collect loops
// over the static constexpr table that table() builds, one entry per module
// the board.json lists. The module writes only its own generated columns
// through ossensor::Writer. A column resolves by name at build time.
//
// Pure and host tested. The board task fills a Sen63cSnapshot from its 1 s
// SEN63C poll, and tools/test_epaper397_contract.cpp runs the same table
// with fake snapshots. reading_of() is the one place that decides the status
// and which values are good. The row and the e-paper both use it, so the
// screen never shows a value the file holds as null (#165).
//
// The board owns the sensor I2C bus. init_board starts it, sets
// Sources::bus_ready and runs the init entry through ossensor::init_all,
// which probes and starts the SEN63C through the board.

#include "telemetry_contract.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <embedded_sensor_codecs/sen6x.h>
#include <expected>
#include <optional>
#include <os_sensor_module.h>
#include <sen63c/sen63c_module.h>
#include <span>
#include <string_view>
#include <utility>

namespace board_modules {
namespace contract = telemetry::contract;
namespace sen63c = ossensor::sen63c;

// What the board task knows about the SEN63C. Board task only, the UI gets
// a copy of the derived Sen63cReading.
struct Sen63cSnapshot {
  // A SEN63C answered on the bus. Cleared after repeated failures.
  bool present = false;
  // The product name and firmware version the sensor reported at the last
  // probe, for the footer `sensors`. Its serial number is only logged and
  // shown, it never goes in a file (decision 0008, #172).
  std::array<char, 33> model{};
  std::array<char, 8> firmware{};
  // Continuous measurement was started and has not been lost since.
  bool measuring = false;
  // Monotonic time of the last successful start, the warm-up origin.
  std::int64_t start_mono_us = 0;
  // A measured values read succeeded since the last start.
  bool has_values = false;
  // Monotonic time of that read.
  std::int64_t received_mono_us = 0;
  embedded_sensor_codecs::Sen63cValues values{};
  // A device status read succeeded since boot.
  bool has_device_status = false;
  // Every status bit read since the last row, ORed, so an error bit the
  // board read and cleared between two rows still reaches the next one.
  std::uint32_t device_status = 0;
  // The most recent status read, what the latch restarts from.
  std::uint32_t device_status_latest = 0;
};

// Every SEN6x answers at the same address and each model has its own layout of
// the values, so this build reads the SEN63C only.
inline constexpr std::string_view kSensorModel = "SEN63C";

// Probe and start retries back off from 1 s to 60 s, and never end.
inline constexpr std::int64_t kRetryMinUs = 1000000;
inline constexpr std::int64_t kRetryMaxUs = 60000000;

// Why a probe took no sensor.
enum class ProbeError : std::uint8_t {
  NoAnswer,   // the name could not be read, SensorProbe::error says why
  NoName,     // the name is empty
  WrongModel, // another name, in SensorProbe::name
};

// The probe state of the board task, and what the last probe read.
struct SensorProbe {
  std::int64_t next_attempt_us = 0;
  std::int64_t retry_us = kRetryMinUs;
  embedded_sensor_codecs::Sen6xText name{};
  embedded_sensor_codecs::Sen6xError error{};
  // Of the last sensor taken, for the log and the screen. Empty when unread.
  std::array<char, 33> serial{};
  std::array<char, 8> version{};
  // The refusal the log holds already, so each reason is logged once per loss.
  std::optional<ProbeError> logged{};

  constexpr void back_off(std::int64_t now) {
    next_attempt_us = now + retry_us;
    retry_us = std::min(retry_us * 2, kRetryMaxUs);
  }
  // True when the log does not hold this reason yet.
  [[nodiscard]] constexpr bool log_once(ProbeError reason) {
    return std::exchange(logged, reason) != reason;
  }
};

// Looks for the SEN63C. It stops any measurement a warm reset left running and
// reads the product name. Only that name makes the sensor present. Anything
// else leaves the snapshot absent, so status 0 and null values, and the board
// tries again after the back-off. A read error or another sensor never locks
// out a SEN63C that answers later.
[[nodiscard]] inline std::expected<void, ProbeError>
probe_sensor(embedded_sensor_codecs::Sen6x &driver, Sen63cSnapshot &snapshot,
             SensorProbe &probe, std::int64_t now) {
  // An idle sensor may refuse the stop, so its result says nothing.
  static_cast<void>(driver.stop_measurement());
  const auto name = driver.product_name();
  if (!name) {
    probe.name = {};
    probe.error = name.error();
    probe.back_off(now);
    return std::unexpected(ProbeError::NoAnswer);
  }
  probe.name = *name;
  if (name->view() != kSensorModel) {
    probe.back_off(now);
    return std::unexpected(name->view().empty() ? ProbeError::NoName
                                                : ProbeError::WrongModel);
  }
  const auto serial = driver.serial_number();
  const auto version = driver.version();
  probe.serial = {};
  probe.version = {};
  if (serial)
    probe.serial = serial->chars;
  if (version)
    std::snprintf(probe.version.data(), probe.version.size(), "%u.%u",
                  static_cast<unsigned>(version->major),
                  static_cast<unsigned>(version->minor));
  probe.logged.reset();
  probe.next_attempt_us = now;
  snapshot.present = true;
  snapshot.model = name->chars;
  snapshot.firmware = probe.version;
  return {};
}

// One classification of a snapshot at `now`, everything the row and the
// screen need. An empty optional is a null cell and a dash on screen.
struct Sen63cReading {
  std::int32_t status = sen63c::kStatusMissing;
  std::optional<std::uint32_t> device_status;
  std::optional<float> pm1_ug_m3;
  std::optional<float> pm25_ug_m3;
  std::optional<float> pm4_ug_m3;
  std::optional<float> pm10_ug_m3;
  std::optional<float> temperature_c;
  std::optional<float> relative_humidity_percent;
  std::optional<std::int32_t> co2_ppm;
  // Whole seconds since the last start while measuring, for the warm-up
  // countdown on screen.
  std::optional<std::uint32_t> since_start_s;
};

// Datasheet operating range of the SEN63C RH and T outputs (#169). A value
// outside it is a decode or sensor fault and stays null.
inline constexpr float kTemperatureMinC = -40.0F;
inline constexpr float kTemperatureMaxC = 80.0F;
inline constexpr float kHumidityMinPercent = 0.0F;
inline constexpr float kHumidityMaxPercent = 100.0F;

// Age of the newest result. A result stamped after `now` counts as new.
[[nodiscard]] constexpr std::int64_t age_us(const Sen63cSnapshot &s,
                                            std::int64_t now) {
  return now > s.received_mono_us ? now - s.received_mono_us : 0;
}
// The sensor runs and its newest result is at most kSen6xStaleAfterUs old.
[[nodiscard]] constexpr bool fresh(const Sen63cSnapshot &s, std::int64_t now) {
  return s.present && s.measuring && s.has_values &&
         age_us(s, now) <= contract::kSen6xStaleAfterUs;
}
// Inside the PM warm-up after the last start. A start stamped after `now`
// counts as warming, so a row never reads valid before the window.
[[nodiscard]] constexpr bool warming(const Sen63cSnapshot &s,
                                     std::int64_t now) {
  return now < s.start_mono_us ||
         now - s.start_mono_us < contract::kSen6xPmWarmupUs;
}

// The sensor_status code, in the order of the legend checks.
[[nodiscard]] constexpr std::int32_t status_of(const Sen63cSnapshot &s,
                                               std::int64_t now) {
  if (!s.present || !s.measuring)
    return sen63c::kStatusMissing;
  if (warming(s, now))
    return sen63c::kStatusWarming;
  if (!fresh(s, now))
    return sen63c::kStatusStale;
  if (embedded_sensor_codecs::Sen6xStatus{.raw = s.device_status}
          .sen63c_error())
    return sen63c::kStatusSensorError;
  return sen63c::kStatusValid;
}

[[nodiscard]] constexpr std::optional<float>
in_range(std::optional<float> value, float low, float high) {
  if (value && *value >= low && *value <= high)
    return value;
  return std::nullopt;
}

[[nodiscard]] constexpr Sen63cReading reading_of(const Sen63cSnapshot &s,
                                                 std::int64_t now) {
  Sen63cReading r{};
  r.status = status_of(s, now);
  if (s.present && s.has_device_status)
    r.device_status = s.device_status;
  if (s.present && s.measuring && now >= s.start_mono_us)
    r.since_start_s =
        static_cast<std::uint32_t>((now - s.start_mono_us) / 1000000);
  // RH and T settle in seconds and stay good through the PM warm-up and a
  // PM, CO2 or fan error. Their own error bit nulls them.
  const embedded_sensor_codecs::Sen6xStatus device{.raw = s.device_status};
  if (fresh(s, now) && !device.rht_error()) {
    r.temperature_c =
        in_range(s.values.temperature_c, kTemperatureMinC, kTemperatureMaxC);
    r.relative_humidity_percent =
        in_range(s.values.relative_humidity_percent, kHumidityMinPercent,
                 kHumidityMaxPercent);
  }
  if (r.status != sen63c::kStatusValid)
    return r;
  r.pm1_ug_m3 = s.values.pm1_ug_m3;
  r.pm25_ug_m3 = s.values.pm25_ug_m3;
  r.pm4_ug_m3 = s.values.pm4_ug_m3;
  r.pm10_ug_m3 = s.values.pm10_ug_m3;
  if (s.values.co2_ppm)
    r.co2_ppm = *s.values.co2_ppm;
  return r;
}

// The board ships sen63c core only, so the numbers segment maps to kNoSlot
// and its writes compile to nothing.
inline constexpr auto kSlots = ossensor::resolve(
    sen63c::kColumns, sen63c::kColumnSegments,
    std::array{sen63c::Segment::core}, std::span{contract::kFields});

// sen63c core, the main sensor of this board, so its names have no prefix.
// The cast of the status register keeps all 32 bits. Apply only to a fresh,
// zeroed row.
inline void write_sen63c(oslogger::Row &row, const Sen63cReading &r) {
  using enum sen63c::Column;
  const ossensor::Writer<sen63c::Column, contract::kFields, kSlots> out{row};
  out.integer<sensor_status>(r.status);
  if (r.device_status)
    out.integer<sensor_flags>(static_cast<std::int32_t>(*r.device_status));
  if (r.pm1_ug_m3)
    out.number<pm1_ug_m3>(*r.pm1_ug_m3);
  if (r.pm25_ug_m3)
    out.number<pm25_ug_m3>(*r.pm25_ug_m3);
  if (r.pm4_ug_m3)
    out.number<pm4_ug_m3>(*r.pm4_ug_m3);
  if (r.pm10_ug_m3)
    out.number<pm10_ug_m3>(*r.pm10_ug_m3);
  if (r.temperature_c)
    out.number<ambient_temperature_c>(*r.temperature_c);
  if (r.relative_humidity_percent)
    out.number<relative_humidity_percent>(*r.relative_humidity_percent);
  if (r.co2_ppm)
    out.integer<co2_ppm>(*r.co2_ppm);
}

// The board reads behind the module. Board task only.
struct Sources {
  Sen63cSnapshot *sensor = nullptr;
  // The reading of the last row, kept for the screen.
  Sen63cReading last{};
  // Boot only, on the board task before logging starts. The board sets it
  // once it has started the sensor I2C bus.
  bool bus_ready = false;
  // The sen63c init. Probes the sensor and starts its measurement, true when
  // it answered, start_sen63c on the device. It logs its own result.
  bool (*start_sensor)() = nullptr;
};

// Module::collect entry. Writes the row from the snapshot, keeps the
// reading and restarts the status latch from the newest read.
inline void collect_sen63c(oslogger::Row &row, std::int64_t now,
                           void *context) {
  auto &sources = *static_cast<Sources *>(context);
  sources.last = reading_of(*sources.sensor, now);
  write_sen63c(row, sources.last);
  sources.sensor->device_status = sources.sensor->device_status_latest;
}

// Module::init entry. Boot only, on the board task. The board logs the
// probe, so a failed init adds no line, and the board poll keeps probing
// with its back-off.
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_sen63c(void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  if (!sources.bus_ready)
    return std::unexpected(
        ossensor::init_error(sen63c::InitError::bus_unavailable));
  if (!sources.start_sensor())
    return std::unexpected(ossensor::init_error(sen63c::InitError::absent));
  return {};
}

// The module table in board.json order. The board task owns the I2C bus,
// the module init probes and starts the sensor on it.
[[nodiscard]] consteval std::array<ossensor::Module, 1>
table(Sources &sources) {
  return {{
      {.procedure = sen63c::kProcedure,
       .init = init_sen63c,
       .collect = collect_sen63c,
       .context = &sources},
  }};
}

// Calls `report` with the oslogger::SensorReport of the sensor while it
// answers. It is the main sensor, so its prefix is empty.
template <class Report>
void each_sensor(const Sen63cSnapshot &s, Report &&report) {
  if (s.present)
    report(oslogger::SensorReport{
        .model = s.model.data(), .prefix = "", .firmware = s.firmware.data()});
}

// The board Hooks::collect body.
inline void collect(std::span<const ossensor::Module> modules,
                    oslogger::Row &row, std::int64_t now) {
  for (const auto &module : modules)
    module.collect(row, now, module.context);
}
} // namespace board_modules
