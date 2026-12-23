#pragma once

// The Waveshare V2 sensor modules of the plugin contract (#17 step 5,
// docs/shared/plugins/README.md section 10). The board Hooks::collect loops
// over the static constexpr table that table() builds, one entry per module
// the board.json lists. Each module writes only its own generated columns
// through ossensor::Writer. A column resolves by name at build time. The
// build stops when a write names a Column of another module, or uses another
// physical type than the board field.
//
// Pure and host tested. The board passes its hardware reads in as Sources
// callbacks, so tools/test_waveshare_contract.cpp runs the same table with
// fakes and compares its rows with the pre-module collect.
//
// The board owns the buses. init_board starts the gauge I2C bus, then runs
// every Module::init in table order through ossensor::init_all, then starts
// the PMS UART. The PMS5003T streams frames on the UART the board owns, so it
// has no init. The SEN63C and the
// SPS30 (#292) share the gauge bus. Their probe, start and 500 ms poll live in
// sensor_bringup.h, which fills the two snapshots below. sen63c_reading() and
// sps30_reading() are the one place that decides a status and which values
// are good.

#include "telemetry_contract.h"
#include <array>
#include <battery_health/battery_health_module.h>
#include <charconv>
#include <cstdint>
#include <embedded_sensor_codecs/sen6x.h>
#include <embedded_sensor_codecs/sps30.h>
#include <expected>
#include <max17048/max17048_module.h>
#include <optional>
#include <os_sensor_module.h>
#include <pms5003t/pms5003t_module.h>
#include <sen63c/sen63c_module.h>
#include <span>
#include <sps30/sps30_module.h>
#include <utility>

namespace board_modules {
namespace contract = telemetry::contract;
namespace pms5003t = ossensor::pms5003t;
namespace max17048 = ossensor::max17048;
namespace battery_health = ossensor::battery_health;
namespace sen63c = ossensor::sen63c;
namespace sps30 = ossensor::sps30;

// What the board task knows about one Sensirion sensor on the gauge bus.
// Board task only. Values is the driver's decoded result.
template <class Values> struct Snapshot {
  // The right sensor answered on the bus. Cleared after repeated failures.
  bool present = false;
  // Continuous measurement was started and has not been lost since.
  bool measuring = false;
  // The firmware version the sensor reported when it was found, for the footer.
  // Its serial number is only logged, it never goes in a file (#172).
  std::array<char, 8> firmware{};
  // Monotonic time of the last successful start, the warm-up origin.
  std::int64_t start_mono_us = 0;
  // A measured values read succeeded since the last start.
  bool has_values = false;
  // Monotonic time of that read.
  std::int64_t received_mono_us = 0;
  Values values{};
  // A device status read succeeded since the sensor was last found.
  bool has_device_status = false;
  // Every status bit read since the last row, ORed, so an error bit the
  // board read and cleared between two rows still reaches the next one.
  std::uint32_t device_status = 0;
  // The most recent status read, what the latch restarts from.
  std::uint32_t device_status_latest = 0;
  // Monotonic time of that read, or of the probe before the first one.
  std::int64_t status_mono_us = 0;
};
// The board reads the device status every 5 s. As with the readings, a value
// that is more than 3 s overdue is stale, and its column goes null. The last
// known error bits still gate the next row, a failed read clears no error.
inline constexpr std::int64_t kStatusReadUs = 5000000;
inline constexpr std::int64_t kStatusStaleAfterUs =
    kStatusReadUs + contract::kSen6xStaleAfterUs;
static_assert(contract::kSps30StaleAfterUs == contract::kSen6xStaleAfterUs);
template <class Values>
[[nodiscard]] constexpr bool status_fresh(const Snapshot<Values> &s,
                                          std::int64_t now) {
  return s.present && s.has_device_status &&
         now - s.status_mono_us <= kStatusStaleAfterUs;
}
// The SEN63C sends its number concentrations in a second command. They are
// empty when that read failed, never kept from an earlier result.
struct Sen63cResult {
  embedded_sensor_codecs::Sen63cValues mass{};
  embedded_sensor_codecs::Sen6xNumberConcentrations number{};
};
using Sen63cSnapshot = Snapshot<Sen63cResult>;
using Sps30Snapshot = Snapshot<embedded_sensor_codecs::Sps30Values>;

// The board reads behind the modules. Main loop only. The module table
// holds a non-const pointer to one instance, and collect_gauge writes its
// gauge member on every row, so no other task may touch it.
struct Sources {
  // The latest checksum-valid PMS5003T frame, from the UART poll.
  const contract::PmsSnapshot *latest = nullptr;
  // One MAX17048 read and classifier update, read_gauge on the device.
  contract::BatteryHealth (*read_gauge)(std::int64_t now_us) = nullptr;
  // The max17048 module stores its read here for battery_health, which runs
  // after it in the table.
  contract::BatteryHealth gauge{};
  // The two gauge bus sensors, from the sensor_bringup.h poll.
  Sen63cSnapshot *sen63c = nullptr;
  Sps30Snapshot *sps30 = nullptr;
  // Boot only, on the board task before logging starts. The board sets it
  // once it has started the gauge I2C bus and added the device.
  bool gauge_bus_ready = false;
  // The max17048 init. Reads the gauge reset indicator once, logs it and
  // clears it, check_gauge_reset on the device.
  void (*check_gauge_reset)() = nullptr;
  // The battery_health init. False after it logged invalid thresholds,
  // check_thresholds on the device.
  bool (*check_thresholds)() = nullptr;
  // The sen63c and sps30 inits. Each probes its sensor once and is true when
  // the right one answered. The board poll keeps probing an absent one.
  bool (*start_sen63c)() = nullptr;
  bool (*start_sps30)() = nullptr;
};

inline constexpr auto kPmsSlots =
    ossensor::resolve(pms5003t::kColumns, std::span{contract::kFields});
inline constexpr auto kGaugeSlots =
    ossensor::resolve(max17048::kColumns, std::span{contract::kFields});
inline constexpr auto kHealthSlots =
    ossensor::resolve(battery_health::kColumns, std::span{contract::kFields});
// The PMS5003T is the main sensor and has the plain names. The SEN63C module
// has the same names, so board.json renames all of them to `sen6x_`, and a
// plain name is never filled from the SEN63C (decision 0008). These renames
// must equal the board.json overrides, sensor-module-test compares the two.
inline constexpr std::array kSen63cRenames{
    embedded_sensor_codecs::Rename{.column = "sensor_status",
                                   .board_name = "sen6x_status"},
    embedded_sensor_codecs::Rename{.column = "pm1_ug_m3",
                                   .board_name = "sen6x_pm1_ug_m3"},
    embedded_sensor_codecs::Rename{.column = "pm25_ug_m3",
                                   .board_name = "sen6x_pm25_ug_m3"},
    embedded_sensor_codecs::Rename{.column = "pm10_ug_m3",
                                   .board_name = "sen6x_pm10_ug_m3"},
    embedded_sensor_codecs::Rename{.column = "sensor_flags",
                                   .board_name = "sen6x_flags"},
    embedded_sensor_codecs::Rename{.column = "pm4_ug_m3",
                                   .board_name = "sen6x_pm4_ug_m3"},
    embedded_sensor_codecs::Rename{.column = "ambient_temperature_c",
                                   .board_name = "sen6x_temperature_c"},
    embedded_sensor_codecs::Rename{.column = "relative_humidity_percent",
                                   .board_name = "sen6x_humidity_percent"},
};
inline constexpr auto kSen63cSlots = ossensor::resolve(
    sen63c::kColumns, kSen63cRenames, std::span{contract::kFields});
inline constexpr auto kSps30Slots =
    ossensor::resolve(sps30::kColumns, std::span{contract::kFields});
static_assert(embedded_sensor_codecs::slots_disjoint(kPmsSlots, kGaugeSlots,
                                                     kHealthSlots, kSen63cSlots,
                                                     kSps30Slots),
              "two modules write one board column, a rename is missing");

// The shared Plantower rule returns the generated sensor_status codes. The
// board enums in telemetry_contract.h take their values from the generated
// constants, so they need no check here.
static_assert(int(embedded_sensor_codecs::plantower::Reading::Missing) ==
                  pms5003t::kStatusMissing &&
              int(embedded_sensor_codecs::plantower::Reading::Warming) ==
                  pms5003t::kStatusWarming &&
              int(embedded_sensor_codecs::plantower::Reading::Stale) ==
                  pms5003t::kStatusStale &&
              int(embedded_sensor_codecs::plantower::Reading::SensorError) ==
                  pms5003t::kStatusSensorError &&
              int(embedded_sensor_codecs::plantower::Reading::Valid) ==
                  pms5003t::kStatusValid);

// The latest frame with its age at `now`, saturated so a sensor that went
// silent 49.7 days ago stays stale (#169).
[[nodiscard]] inline contract::PmsSnapshot
aged(const contract::PmsSnapshot &latest, std::int64_t now) {
  contract::PmsSnapshot snapshot = latest;
  if (snapshot.present)
    snapshot.age_ms = embedded_sensor_codecs::plantower::frame_age_ms(
        now, snapshot.received_mono_us);
  return snapshot;
}
// The shared Plantower rule (pms_status.h), then the model check. Warm-up runs
// from the last PMS wake (pms_warming), boot or the first frame after a
// silence (take_frame, #39). Status 5 means the
// parser was built for a model without the PMS5003T tail. The frame itself
// cannot tell a PMS5003T from a PMSA003, so a wired PMSA003 is not status 5.
// Its tail words only fail the range gates in write_pms (#169).
[[nodiscard]] inline std::int32_t status_of(const contract::PmsSnapshot &pms,
                                            std::int64_t now) {
  const auto &frame = pms.frame;
  const auto reading = embedded_sensor_codecs::plantower::classify(
      {.present = pms.present,
       .warming = contract::pms_warming(now, pms.last_wake_mono_us),
       .age_ms = pms.age_ms,
       .sensor_error = frame.sensor_error},
      contract::kPmsStaleAfterMs);
  if (reading != embedded_sensor_codecs::plantower::Reading::Valid)
    return static_cast<std::int32_t>(reading);
  return !frame.has_temperature_humidity || frame.particle_count_fields != 4
             ? pms5003t::kStatusModelMismatch
             : pms5003t::kStatusValid;
}

// pms5003t core. Apply only to a fresh, zeroed row.
inline void write_pms(oslogger::Row &row, const contract::PmsSnapshot &pms,
                      std::int64_t now) {
  using enum pms5003t::Column;
  const ossensor::Writer<pms5003t::Column, contract::kFields, kPmsSlots> out{
      row};
  const auto &frame = pms.frame;
  const auto status = status_of(pms, now);
  out.integer<sensor_status>(status);
  if (status != pms5003t::kStatusValid)
    return;
  out.number<pm1_cf1_ug_m3>(frame.cf1_pm1);
  out.number<pm25_cf1_ug_m3>(frame.cf1_pm25);
  out.number<pm10_cf1_ug_m3>(frame.cf1_pm10);
  out.number<pm1_ug_m3>(frame.atmospheric_pm1);
  out.number<pm25_ug_m3>(frame.atmospheric_pm25);
  out.number<pm10_ug_m3>(frame.atmospheric_pm10);
  out.integer<particles_gt03_per_01l>(frame.particle_counts[0]);
  out.integer<particles_gt05_per_01l>(frame.particle_counts[1]);
  out.integer<particles_gt10_per_01l>(frame.particle_counts[2]);
  out.integer<particles_gt25_per_01l>(frame.particle_counts[3]);
  if (frame.temperature_deci_c >= contract::kPmsTemperatureMinDeciC &&
      frame.temperature_deci_c <= contract::kPmsTemperatureMaxDeciC)
    out.number<ambient_temperature_c>(frame.temperature_deci_c / 10.0F);
  if (frame.humidity_deci_percent <= contract::kPmsHumidityMaxDeciPercent)
    out.number<relative_humidity_percent>(frame.humidity_deci_percent / 10.0F);
}

// max17048 core. Each value stays null when its own register failed or is
// implausible. A good VCELL with a bad SOC still writes battery_mv.
// battery_percent is the gauge SOC as it reads, up to about 120.
inline void write_gauge(oslogger::Row &row,
                        const contract::BatteryHealth &health) {
  using enum max17048::Column;
  const ossensor::Writer<max17048::Column, contract::kFields, kGaugeSlots> out{
      row};
  const auto &reading = health.reading;
  if (!health.battery_installed)
    return;
  if (reading.vcell_valid() && reading.millivolts > 0)
    out.integer<battery_mv>(reading.millivolts);
  if (reading.soc_valid())
    out.number<battery_percent>(static_cast<float>(
        embedded_sensor_codecs::Max17048::raw_soc_percent(reading.raw_soc)));
  if (const auto &ext = health.extended; ext.crate.ok)
    out.number<battery_charge_rate_percent_per_h>(
        static_cast<float>(ext.crate_milli_percent_per_hour()) / 1000.0F);
}

// battery_health. The state comes from VCELL alone and is always written
// when a battery is installed, Unknown when no voltage is classified.
inline void write_health(oslogger::Row &row,
                         const contract::BatteryHealth &health) {
  using enum battery_health::Column;
  const ossensor::Writer<battery_health::Column, contract::kFields,
                         kHealthSlots>
      out{row};
  if (!health.battery_installed)
    return;
  out.integer<battery_health_state>(
      static_cast<std::int32_t>(health.assessment.state));
}

// Age of the newest result. A result stamped after `now` counts as new.
template <class Values>
[[nodiscard]] constexpr std::int64_t age_us(const Snapshot<Values> &s,
                                            std::int64_t now) {
  return now > s.received_mono_us ? now - s.received_mono_us : 0;
}
// The sensor runs and its newest result is at most `stale_after_us` old.
template <class Values>
[[nodiscard]] constexpr bool fresh(const Snapshot<Values> &s, std::int64_t now,
                                   std::int64_t stale_after_us) {
  return s.present && s.measuring && s.has_values &&
         age_us(s, now) <= stale_after_us;
}
// Inside the warm-up after the last start. A start stamped after `now` counts
// as warming, so a row never reads valid before the window.
template <class Values>
[[nodiscard]] constexpr bool warming(const Snapshot<Values> &s,
                                     std::int64_t now, std::int64_t warmup_us) {
  return now < s.start_mono_us || now - s.start_mono_us < warmup_us;
}
// `value` when it is inside low to high. NaN is in no range.
[[nodiscard]] constexpr std::optional<float>
in_range(std::optional<float> value, float low, float high) {
  if (value && *value >= low && *value <= high)
    return value;
  return std::nullopt;
}

// The two status columns share their code order and their rule. Both
// generated headers must agree with it.
static_assert(sen63c::kStatusMissing == sps30::kStatusMissing &&
              sen63c::kStatusWarming == sps30::kStatusWarming &&
              sen63c::kStatusStale == sps30::kStatusStale &&
              sen63c::kStatusSensorError == sps30::kStatusSensorError &&
              sen63c::kStatusValid == sps30::kStatusValid);
template <class Values>
[[nodiscard]] constexpr std::int32_t
status_code(const Snapshot<Values> &s, std::int64_t now, std::int64_t warmup_us,
            std::int64_t stale_after_us, bool device_error) {
  if (!s.present || !s.measuring)
    return sen63c::kStatusMissing;
  if (warming(s, now, warmup_us))
    return sen63c::kStatusWarming;
  if (!fresh(s, now, stale_after_us))
    return sen63c::kStatusStale;
  return device_error ? sen63c::kStatusSensorError : sen63c::kStatusValid;
}

// The SEN63C as the row stores it. An empty optional is a null cell.
struct Sen63cReading {
  std::int32_t status = sen63c::kStatusMissing;
  std::optional<std::uint32_t> device_status;
  std::optional<float> temperature_c;
  std::optional<float> relative_humidity_percent;
  // PM, CO2 and the number concentrations, empty unless status is valid.
  Sen63cResult values{};
};
[[nodiscard]] constexpr Sen63cReading sen63c_reading(const Sen63cSnapshot &s,
                                                     std::int64_t now) {
  const embedded_sensor_codecs::Sen6xStatus device{.raw = s.device_status};
  Sen63cReading r{};
  r.status = status_code(s, now, contract::kSen6xPmWarmupUs,
                         contract::kSen6xStaleAfterUs, device.sen63c_error());
  if (status_fresh(s, now))
    r.device_status = s.device_status;
  // RH and T settle in seconds and stay good through the PM warm-up and a
  // PM, CO2 or fan error. Their own error bit nulls them. A value outside
  // the sensor's operating range is a fault and stays null (#169).
  if (fresh(s, now, contract::kSen6xStaleAfterUs) && !device.rht_error()) {
    r.temperature_c =
        in_range(s.values.mass.temperature_c, contract::kSen6xTemperatureMinC,
                 contract::kSen6xTemperatureMaxC);
    r.relative_humidity_percent =
        in_range(s.values.mass.relative_humidity_percent, 0.0F, 100.0F);
  }
  if (r.status == sen63c::kStatusValid)
    r.values = s.values;
  return r;
}

// sen63c, core and numbers. The columns are the module names, stored under
// the `sen6x_` names of kSen63cRenames. The cast of the status register keeps
// all 32 bits. Apply only to a fresh, zeroed row.
inline void write_sen63c(oslogger::Row &row, const Sen63cReading &r) {
  using enum sen63c::Column;
  const ossensor::Writer<sen63c::Column, contract::kFields, kSen63cSlots> out{
      row};
  const auto &mass = r.values.mass;
  const auto &number = r.values.number;
  out.integer<sensor_status>(r.status);
  if (r.device_status)
    out.integer<sensor_flags>(static_cast<std::int32_t>(*r.device_status));
  if (mass.pm1_ug_m3)
    out.number<pm1_ug_m3>(*mass.pm1_ug_m3);
  if (mass.pm25_ug_m3)
    out.number<pm25_ug_m3>(*mass.pm25_ug_m3);
  if (mass.pm4_ug_m3)
    out.number<pm4_ug_m3>(*mass.pm4_ug_m3);
  if (mass.pm10_ug_m3)
    out.number<pm10_ug_m3>(*mass.pm10_ug_m3);
  if (r.temperature_c)
    out.number<ambient_temperature_c>(*r.temperature_c);
  if (r.relative_humidity_percent)
    out.number<relative_humidity_percent>(*r.relative_humidity_percent);
  if (mass.co2_ppm)
    out.integer<co2_ppm>(*mass.co2_ppm);
  if (number.pm0p5_per_cm3)
    out.number<sen6x_nc05_per_cm3>(*number.pm0p5_per_cm3);
  if (number.pm1_per_cm3)
    out.number<sen6x_nc1_per_cm3>(*number.pm1_per_cm3);
  if (number.pm2p5_per_cm3)
    out.number<sen6x_nc25_per_cm3>(*number.pm2p5_per_cm3);
  if (number.pm4_per_cm3)
    out.number<sen6x_nc4_per_cm3>(*number.pm4_per_cm3);
  if (number.pm10_per_cm3)
    out.number<sen6x_nc10_per_cm3>(*number.pm10_per_cm3);
}

// The SPS30 as the row stores it. Every value is empty unless status is
// valid. Firmware before 2.2 has no status register, so device_status is then
// null and a fan or laser fault cannot raise sensor-error.
struct Sps30Reading {
  std::int32_t status = sps30::kStatusMissing;
  std::optional<std::uint32_t> device_status;
  embedded_sensor_codecs::Sps30Values values{};
};
[[nodiscard]] constexpr Sps30Reading sps30_reading(const Sps30Snapshot &s,
                                                   std::int64_t now) {
  const embedded_sensor_codecs::Sps30Status device{.raw = s.device_status};
  Sps30Reading r{};
  r.status = status_code(s, now, contract::kSps30WarmupUs,
                         contract::kSps30StaleAfterUs, device.error());
  if (status_fresh(s, now))
    r.device_status = s.device_status;
  if (r.status == sps30::kStatusValid)
    r.values = s.values;
  return r;
}

// sps30 core. Apply only to a fresh, zeroed row. A float outside
// 0 to kSps30MaxValue is no reading and stays null.
inline void write_sps30(oslogger::Row &row, const Sps30Reading &r) {
  using enum sps30::Column;
  const ossensor::Writer<sps30::Column, contract::kFields, kSps30Slots> out{
      row};
  out.integer<sps30_status>(r.status);
  if (r.device_status)
    out.integer<sps30_flags>(static_cast<std::int32_t>(*r.device_status));
  const auto good = [](std::optional<float> value) {
    return in_range(value, 0.0F, contract::kSps30MaxValue);
  };
  const auto &v = r.values;
  if (const auto value = good(v.pm1_ug_m3))
    out.number<sps30_pm1_ug_m3>(*value);
  if (const auto value = good(v.pm25_ug_m3))
    out.number<sps30_pm25_ug_m3>(*value);
  if (const auto value = good(v.pm4_ug_m3))
    out.number<sps30_pm4_ug_m3>(*value);
  if (const auto value = good(v.pm10_ug_m3))
    out.number<sps30_pm10_ug_m3>(*value);
  if (const auto value = good(v.pm0p5_per_cm3))
    out.number<sps30_nc05_per_cm3>(*value);
  if (const auto value = good(v.pm1_per_cm3))
    out.number<sps30_nc1_per_cm3>(*value);
  if (const auto value = good(v.pm2p5_per_cm3))
    out.number<sps30_nc25_per_cm3>(*value);
  if (const auto value = good(v.pm4_per_cm3))
    out.number<sps30_nc4_per_cm3>(*value);
  if (const auto value = good(v.pm10_per_cm3))
    out.number<sps30_nc10_per_cm3>(*value);
  if (const auto value = good(v.typical_particle_size_um))
    out.number<sps30_typical_particle_size_um>(*value);
}

// Module::collect entries. The context is the board Sources. The
// signature is fixed by ossensor::Module, so context stays non-const.
// cppcheck-suppress constParameterCallback
inline void collect_pms(oslogger::Row &row, std::int64_t now, void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  write_pms(row, aged(*sources.latest, now), now);
}
inline void collect_gauge(oslogger::Row &row, std::int64_t now, void *context) {
  auto &sources = *static_cast<Sources *>(context);
  sources.gauge = sources.read_gauge(now);
  write_gauge(row, sources.gauge);
}
inline void collect_health(oslogger::Row &row, std::int64_t, void *context) {
  write_health(row, static_cast<const Sources *>(context)->gauge);
}
// Both write the row, then restart the status latch from the newest read.
inline void collect_sen63c(oslogger::Row &row, std::int64_t now,
                           // cppcheck-suppress constParameterCallback
                           void *context) {
  auto &sensor = *static_cast<const Sources *>(context)->sen63c;
  write_sen63c(row, sen63c_reading(sensor, now));
  sensor.device_status = sensor.device_status_latest;
}
// cppcheck-suppress constParameterCallback
inline void collect_sps30(oslogger::Row &row, std::int64_t now, void *context) {
  auto &sensor = *static_cast<const Sources *>(context)->sps30;
  write_sps30(row, sps30_reading(sensor, now));
  sensor.device_status = sensor.device_status_latest;
}

// Module::init entries. Boot only, on the board task, in table order. The
// board read logs its own result, so a failed init adds no line and leaves
// the module columns to collect, which writes them null or invalid.
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_gauge(void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  if (!sources.gauge_bus_ready)
    return std::unexpected(
        ossensor::init_error(max17048::InitError::bus_unavailable));
  sources.check_gauge_reset();
  return {};
}
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_health(void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  if (!sources.check_thresholds())
    return std::unexpected(
        ossensor::init_error(battery_health::InitError::invalid_thresholds));
  return {};
}
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_sen63c(void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  if (!sources.gauge_bus_ready)
    return std::unexpected(
        ossensor::init_error(sen63c::InitError::bus_unavailable));
  if (!sources.start_sen63c())
    return std::unexpected(ossensor::init_error(sen63c::InitError::absent));
  return {};
}
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_sps30(void *context) {
  const auto &sources = *static_cast<const Sources *>(context);
  if (!sources.gauge_bus_ready)
    return std::unexpected(
        ossensor::init_error(sps30::InitError::bus_unavailable));
  if (!sources.start_sps30())
    return std::unexpected(ossensor::init_error(sps30::InitError::absent));
  return {};
}

// The module table in board.json order of first use. max17048 runs before
// battery_health, which reads its stored gauge read. The gauge inits run
// before the SEN63C and SPS30 ones, so a missing sensor never delays the
// gauge reset check.
[[nodiscard]] consteval std::array<ossensor::Module, 5>
table(Sources &sources) {
  return {{
      {.procedure = pms5003t::kProcedure,
       .init = nullptr,
       .collect = collect_pms,
       .context = &sources},
      {.procedure = max17048::kProcedure,
       .init = init_gauge,
       .collect = collect_gauge,
       .context = &sources},
      {.procedure = battery_health::kProcedure,
       .init = init_health,
       .collect = collect_health,
       .context = &sources},
      {.procedure = sen63c::kProcedure,
       .init = init_sen63c,
       .collect = collect_sen63c,
       .context = &sources},
      {.procedure = sps30::kProcedure,
       .init = init_sps30,
       .collect = collect_sps30,
       .context = &sources},
  }};
}

// Calls `report` with an oslogger::SensorReport for each sensor that answers
// now, the main one first. Every row calls it, so a sensor that was found late
// or changed is in the footer of the file.
template <class Report>
void each_sensor(const contract::PmsSnapshot &pms, const Sen63cSnapshot &sen63c,
                 const Sps30Snapshot &sps30, Report &&report) {
  if (pms.present) {
    std::array<char, 4> version{};
    std::to_chars(version.data(), version.data() + version.size() - 1,
                  unsigned{pms.frame.firmware_version});
    report(oslogger::SensorReport{.model = contract::kSensorModel,
                                  .prefix = "",
                                  .firmware = version.data()});
  }
  if (sen63c.present)
    report(oslogger::SensorReport{.model = contract::kSen6xModel,
                                  .prefix = contract::kSen6xPrefix,
                                  .firmware = sen63c.firmware.data()});
  if (sps30.present)
    report(oslogger::SensorReport{.model = contract::kSps30Model,
                                  .prefix = contract::kSps30Prefix,
                                  .firmware = sps30.firmware.data()});
}

// The board Hooks::collect body.
inline void collect(std::span<const ossensor::Module> modules,
                    oslogger::Row &row, std::int64_t now) {
  for (const auto &module : modules)
    module.collect(row, now, module.context);
}
} // namespace board_modules
