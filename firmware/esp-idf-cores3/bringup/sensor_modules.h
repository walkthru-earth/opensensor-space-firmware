#pragma once

// The CoreS3 sensor modules of the plugin contract (#17 step 6,
// docs/shared/plugins/README.md section 10). The board Hooks::collect loops
// over the static constexpr table that table() builds, one entry per module
// the board.json lists. Each module writes only its own generated columns
// through ossensor::Writer. A column resolves by name at build time. The
// build stops when a write names a Column of another module, or uses another
// physical type than the board field.
//
// Pure and host tested. The board passes its hardware reads in as Sources
// callbacks (m5_sources.h on the device), so tools/cores3_collect_equality.cpp
// runs the same table with a fake M5 and compares its rows with the
// pre-module collect.
//
// The board owns the buses. M5.begin starts the internal I2C bus with the
// IMU and the PMIC on it, so those two modules have no init. board_begin
// installs the PMS UART, then runs every Module::init in table order through
// telemetry::init_modules, the PMSA003 first frame wait and then the LTR-553
// start.

#include "pms_snapshot.h"
#include "power_registers.h"
#include "telemetry_contract.h"
#include <array>
#include <cstdint>
#include <embedded_sensor_codecs/ltr553.h>
#include <expected>
#include <ltr553/ltr553_module.h>
#include <optional>
#include <os_sensor_module.h>
#include <pmsa003/pmsa003_module.h>
#include <span>

#include "modules/axp2101/axp2101_module.h"
#include "modules/m5_imu/m5_imu_module.h"

namespace board_modules {
namespace contract = telemetry::contract;
namespace pmsa003 = ossensor::pmsa003;
namespace m5_imu = ossensor::m5_imu;
namespace ltr553 = ossensor::ltr553;
namespace axp2101 = ossensor::axp2101;

// The M5Unified IMU_Class::sensor_mask_t bits, checked against the library in
// m5_sources.h.
inline constexpr std::uint32_t kImuAccel = 1;
inline constexpr std::uint32_t kImuGyro = 2;
inline constexpr std::uint32_t kImuMag = 4;

// One IMU read. `fresh` is the update() mask, none when the IMU is off. The
// accel and gyro values are the getImuData() floats, and mag the raw counts,
// read only when their bit is fresh. temperature is set when getTemp() read.
struct ImuRead {
  std::uint32_t fresh = 0;
  std::array<float, 3> accel{};
  std::array<float, 3> gyro{};
  std::array<std::int16_t, 3> mag{};
  std::optional<float> temperature;
};

// One LTR-553 read and whether begin() found the sensor.
struct LightRead {
  bool available = false;
  embedded_sensor_codecs::Ltr553Reading reading{};
};

// The status returning power reads (#166) and the M5Unified charge state.
struct PowerRead {
  telemetry::power::Reading supply{};
  contract::ChargingStatus charging = contract::kChargingUnknown;
};

// The board reads behind the modules. Main loop only, in table order, so the
// buses see the same reads in the same order as the collect before modules.
struct Sources {
  // The latest checksum-valid PMSA003 frame, from the UART poll.
  const telemetry::PmsSnapshot *latest = nullptr;
  ImuRead (*read_imu)() = nullptr;
  LightRead (*read_light)() = nullptr;
  PowerRead (*read_power)() = nullptr;
  // Boot only, on the board task before logging starts. The board sets it
  // once it has installed the PMS UART driver.
  bool pms_uart_ready = false;
  // The pmsa003 init. Waits up to 5 s for the first frame and logs it,
  // telemetry::probe_pms on the device. no_valid_frame when none arrived,
  // sensor_error for a first frame whose sensor error byte is not zero.
  std::expected<void, pmsa003::InitError> (*probe_pms)() = nullptr;
  // The ltr553 init. Starts the LTR-553 on the internal I2C bus and logs
  // whether it answered, start_light on the device.
  bool (*start_light)() = nullptr;
};

inline constexpr auto kPmsSlots =
    ossensor::resolve(pmsa003::kColumns, std::span{contract::kFields});
inline constexpr auto kImuSlots =
    ossensor::resolve(m5_imu::kColumns, std::span{contract::kFields});
inline constexpr auto kLightSlots =
    ossensor::resolve(ltr553::kColumns, std::span{contract::kFields});
inline constexpr auto kPowerSlots =
    ossensor::resolve(axp2101::kColumns, std::span{contract::kFields});

// The board status enums name the same codes as the generated constants,
// because telemetry_classes.inc spells its CLASS rows with the enums.
static_assert(contract::kPmsMissing == pmsa003::kStatusMissing &&
              contract::kPmsWarming == pmsa003::kStatusWarming &&
              contract::kPmsStale == pmsa003::kStatusStale &&
              contract::kPmsSensorError == pmsa003::kStatusSensorError &&
              contract::kPmsValid == pmsa003::kStatusValid);
static_assert(contract::kLightUnavailable == ltr553::kStatusUnavailable &&
              contract::kLightNotFresh == ltr553::kStatusNotFresh &&
              contract::kLightInvalid == ltr553::kStatusInvalid &&
              contract::kLightValid == ltr553::kStatusValid &&
              contract::kLightIoError == ltr553::kStatusIoError);

// pmsa003 core. The status is the shared Plantower rule
// (pms_status_of), warm-up from the last PMS wake (#39). Apply only to a
// fresh, zeroed row.
inline void write_pms(oslogger::Row &row, const telemetry::PmsSnapshot &pms,
                      std::int64_t now) {
  using enum pmsa003::Column;
  const ossensor::Writer<pmsa003::Column, contract::kFields, kPmsSlots> out{
      row};
  const auto status = contract::pms_status_of(
      pms.present, now, pms.received_mono_us, pms.last_wake_mono_us, pms.error);
  out.integer<sensor_status>(status);
  if (status != pmsa003::kStatusValid)
    return;
  const auto &v = pms.values;
  out.number<pm1_cf1_ug_m3>(v[0]);
  out.number<pm25_cf1_ug_m3>(v[1]);
  out.number<pm10_cf1_ug_m3>(v[2]);
  out.number<pm1_ug_m3>(v[3]);
  out.number<pm25_ug_m3>(v[4]);
  out.number<pm10_ug_m3>(v[5]);
  out.integer<particles_gt03_per_01l>(v[6]);
  out.integer<particles_gt05_per_01l>(v[7]);
  out.integer<particles_gt10_per_01l>(v[8]);
  out.integer<particles_gt25_per_01l>(v[9]);
  out.integer<particles_gt50_per_01l>(v[10]);
  out.integer<particles_gt100_per_01l>(v[11]);
}

// m5_imu. Each vector is written only when its bit in the mask is fresh.
inline void write_imu(oslogger::Row &row, const ImuRead &imu) {
  using enum m5_imu::Column;
  const ossensor::Writer<m5_imu::Column, contract::kFields, kImuSlots> out{row};
  if (imu.fresh & kImuAccel) {
    out.number<accel_x_g>(imu.accel[0]);
    out.number<accel_y_g>(imu.accel[1]);
    out.number<accel_z_g>(imu.accel[2]);
  }
  if (imu.fresh & kImuGyro) {
    out.number<gyro_x_dps>(imu.gyro[0]);
    out.number<gyro_y_dps>(imu.gyro[1]);
    out.number<gyro_z_dps>(imu.gyro[2]);
  }
  if (imu.fresh & kImuMag) {
    out.integer<mag_x_raw>(imu.mag[0]);
    out.integer<mag_y_raw>(imu.mag[1]);
    out.integer<mag_z_raw>(imu.mag[2]);
  }
  if (imu.temperature)
    out.number<imu_temperature_c>(*imu.temperature);
}

[[nodiscard]] constexpr std::int32_t light_status_of(const LightRead &light) {
  const auto &r = light.reading;
  return !light.available ? ltr553::kStatusUnavailable
         : r.io_error     ? ltr553::kStatusIoError
         : !r.als_fresh   ? ltr553::kStatusNotFresh
         : r.als_valid    ? ltr553::kStatusValid
                          : ltr553::kStatusInvalid;
}

// ltr553. The status is always written, the raw counts only when valid.
inline void write_light(oslogger::Row &row, const LightRead &light) {
  using enum ltr553::Column;
  const ossensor::Writer<ltr553::Column, contract::kFields, kLightSlots> out{
      row};
  const auto &r = light.reading;
  out.integer<light_status>(light_status_of(light));
  if (r.als_valid) {
    out.integer<light_ch0_raw>(r.als_ch0);
    out.integer<light_ch1_raw>(r.als_ch1);
  }
  if (r.proximity_valid)
    out.integer<proximity_raw>(r.proximity);
}

// axp2101 (m5_power). A failed register read leaves its column null (#166).
inline void write_power(oslogger::Row &row, const PowerRead &power) {
  using enum axp2101::Column;
  const ossensor::Writer<axp2101::Column, contract::kFields, kPowerSlots> out{
      row};
  const auto &supply = power.supply;
  if (supply.vbus_mv)
    out.integer<vbus_mv>(*supply.vbus_mv);
  if (supply.battery_mv)
    out.integer<battery_mv>(*supply.battery_mv);
  if (supply.battery_percent)
    out.number<battery_percent>(static_cast<float>(*supply.battery_percent));
  out.integer<charging_status>(power.charging);
}

// Module::collect entries. The context is the board Sources. The signature
// is fixed by ossensor::Module, so context stays non-const.
[[nodiscard]] inline const Sources &sources_of(const void *context) {
  return *static_cast<const Sources *>(context);
}
// cppcheck-suppress constParameterCallback
inline void collect_pms(oslogger::Row &row, std::int64_t now, void *context) {
  write_pms(row, *sources_of(context).latest, now);
}
// cppcheck-suppress constParameterCallback
inline void collect_imu(oslogger::Row &row, std::int64_t, void *context) {
  write_imu(row, sources_of(context).read_imu());
}
// cppcheck-suppress constParameterCallback
inline void collect_light(oslogger::Row &row, std::int64_t, void *context) {
  write_light(row, sources_of(context).read_light());
}
// cppcheck-suppress constParameterCallback
inline void collect_power(oslogger::Row &row, std::int64_t, void *context) {
  write_power(row, sources_of(context).read_power());
}

// Module::init entries. Boot only, on the board task, in table order. The
// board read logs its own result, so a failed init adds no line and leaves
// the module columns to collect.
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_pms(void *context) {
  const auto &sources = sources_of(context);
  if (!sources.pms_uart_ready)
    return std::unexpected(
        ossensor::init_error(pmsa003::InitError::bus_unavailable));
  if (const auto probed = sources.probe_pms(); !probed)
    return std::unexpected(ossensor::init_error(probed.error()));
  return {};
}
// cppcheck-suppress constParameterCallback
inline std::expected<void, ossensor::InitErrorCode> init_light(void *context) {
  if (!sources_of(context).start_light())
    return std::unexpected(
        ossensor::init_error(ltr553::InitError::unavailable));
  return {};
}

// The module table in board.json order, which is also the read order of the
// collect before modules. The init order, PMSA003 then LTR-553, is the
// bring-up order of the board before modules.
[[nodiscard]] consteval std::array<ossensor::Module, 4>
table(Sources &sources) {
  return {{
      {.procedure = pmsa003::kProcedure,
       .init = init_pms,
       .collect = collect_pms,
       .context = &sources},
      {.procedure = m5_imu::kProcedure,
       .init = nullptr,
       .collect = collect_imu,
       .context = &sources},
      {.procedure = ltr553::kProcedure,
       .init = init_light,
       .collect = collect_light,
       .context = &sources},
      {.procedure = axp2101::kProcedure,
       .init = nullptr,
       .collect = collect_power,
       .context = &sources},
  }};
}

// The board Hooks::collect body.
inline void collect(std::span<const ossensor::Module> modules,
                    oslogger::Row &row, std::int64_t now) {
  for (const auto &module : modules)
    module.collect(row, now, module.context);
}
} // namespace board_modules
