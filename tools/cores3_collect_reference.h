#pragma once

// The CoreS3 logger collect from before the module split (#17 step 6), kept
// verbatim as the reference of the row equality fixture in
// cores3_collect_equality.cpp. Test only. Never include it in firmware.
// Change it only to follow a contract change the modules make on purpose.
// The only edits are the namespace, inline on the power reads, and the
// collect signature, which takes the snapshot and the light sensor that were
// file globals. Decision 0008 dropped columns here and in the modules, and
// renamed the main sensor columns.

#include "../firmware/esp-idf-cores3/bringup/pms_snapshot.h"
#include "../firmware/esp-idf-cores3/bringup/power_registers.h"
#include "../firmware/esp-idf-cores3/bringup/telemetry_contract.h"
#include <M5Unified.h>
#include <cstddef>
#include <cstdint>

namespace reference {
using namespace telemetry;
using namespace telemetry::contract;

// Each power register through the status returning read, so a bus fault
// leaves its column null instead of M5Unified's folded 0 (#166).
inline power::Byte read_axp_byte(std::uint8_t reg) {
  power::Byte byte;
  byte.ok = M5.Power.Axp2101.readRegister(reg, &byte.value, 1);
  return byte;
}

inline power::Word14 read_axp_word(std::uint8_t reg) {
  std::uint8_t bytes[2] = {};
  const bool ok = M5.Power.Axp2101.readRegister(reg, bytes, sizeof bytes);
  return {.ok = ok, .high = bytes[0], .low = bytes[1]};
}

inline power::Reading read_power() {
  constexpr std::uint32_t kAw9523Frequency = 100000;
  power::Registers registers{
      .status = read_axp_byte(power::kAxpStatus),
      .vbus = {},
      .battery = {},
      .level = {},
      .port0 = {},
  };
  // The VBUS status and its ADC are read back to back, as M5Unified does.
  if (registers.status.ok && (registers.status.value & power::kVbusGood))
    registers.vbus = read_axp_word(power::kAxpVbus);
  registers.battery = read_axp_word(power::kAxpBattery);
  registers.level = read_axp_byte(power::kAxpLevel);
  registers.port0.ok =
      M5.In_I2C.readRegister(power::kAw9523Address, power::kAwPort0,
                             &registers.port0.value, 1, kAw9523Frequency);
  return power::decode(registers);
}

// charging_status maps M5Unified charge_state_t through the library's own
// state sets, so a model that learns a finer state keeps its code. States that
// were not read (not initialized, I2C error, undetermined, unsupported) are
// unknown. telemetry_classes.inc names the codes through ChargingStatus.
constexpr ChargingStatus charging_status_of(m5::charge_state_t state) {
  if (m5::charge_states_any_charging.contains(state))
    return kChargingCharging;
  if (m5::charge_states_any_not_charging.contains(state))
    return kChargingDischarging;
  return kChargingUnknown;
}
static_assert(
    charging_status_of(m5::charge_state_t::charging) == kChargingCharging &&
        charging_status_of(m5::charge_state_t::not_charging) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::full) == kChargingDischarging &&
        charging_status_of(m5::charge_state_t::disabled) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::discharging) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::idle) == kChargingDischarging &&
        charging_status_of(m5::charge_state_t::not_initialized) ==
            kChargingUnknown &&
        charging_status_of(m5::charge_state_t::io_error) == kChargingUnknown &&
        charging_status_of(m5::charge_state_t::undetermined) ==
            kChargingUnknown &&
        charging_status_of(m5::charge_state_t::unsupported) == kChargingUnknown,
    "charging_status must follow the M5Unified charge state sets");

template <class LightSensor>
void collect(oslogger::Row &row, std::int64_t now, const PmsSnapshot &latest,
             const LightSensor &light_sensor) {
  const auto &pms = latest;
  const PmsStatus status = contract::pms_status_of(
      pms.present, now, pms.received_mono_us, pms.last_wake_mono_us, pms.error);
  row.integer(sensor_status, status);
  if (status == kPmsValid) {
    // Frame order, the CF=1 mass, the atmospheric mass and the counts. The
    // atmospheric mass has the plain names (decision 0008).
    constexpr Field kFrame[12] = {pm1_cf1_ug_m3,
                                  pm25_cf1_ug_m3,
                                  pm10_cf1_ug_m3,
                                  pm1_ug_m3,
                                  pm25_ug_m3,
                                  pm10_ug_m3,
                                  particles_gt03_per_01l,
                                  particles_gt05_per_01l,
                                  particles_gt10_per_01l,
                                  particles_gt25_per_01l,
                                  particles_gt50_per_01l,
                                  particles_gt100_per_01l};
    for (std::size_t i = 0; i < 6; ++i)
      row.number(kFrame[i], pms.values[i]);
    for (std::size_t i = 6; i < 12; ++i)
      row.integer(kFrame[i], pms.values[i]);
  }
  const auto fresh =
      M5.Imu.isEnabled() ? M5.Imu.update() : m5::IMU_Class::sensor_mask_none;
  m5::IMU_Class::imu_data_t imu{};
  M5.Imu.getImuData(&imu);
  if (fresh & m5::IMU_Class::sensor_mask_accel) {
    row.number(accel_x_g, imu.accel.x);
    row.number(accel_y_g, imu.accel.y);
    row.number(accel_z_g, imu.accel.z);
  }
  if (fresh & m5::IMU_Class::sensor_mask_gyro) {
    row.number(gyro_x_dps, imu.gyro.x);
    row.number(gyro_y_dps, imu.gyro.y);
    row.number(gyro_z_dps, imu.gyro.z);
  }
  if (fresh & m5::IMU_Class::sensor_mask_mag) {
    row.integer(mag_x_raw, M5.Imu.getRawData(6));
    row.integer(mag_y_raw, M5.Imu.getRawData(7));
    row.integer(mag_z_raw, M5.Imu.getRawData(8));
  }
  float temperature;
  if (M5.Imu.isEnabled() && M5.Imu.getTemp(&temperature))
    row.number(imu_temperature_c, temperature);
  const auto light = light_sensor.read();
  row.integer(light_status, !light_sensor.available() ? kLightUnavailable
                            : light.io_error          ? kLightIoError
                            : !light.als_fresh        ? kLightNotFresh
                            : light.als_valid         ? kLightValid
                                                      : kLightInvalid);
  if (light.als_valid) {
    row.integer(light_ch0_raw, light.als_ch0);
    row.integer(light_ch1_raw, light.als_ch1);
  }
  if (light.proximity_valid)
    row.integer(proximity_raw, light.proximity);
  const auto supply = read_power();
  if (supply.vbus_mv)
    row.integer(vbus_mv, *supply.vbus_mv);
  if (supply.battery_mv)
    row.integer(battery_mv, *supply.battery_mv);
  if (supply.battery_percent)
    row.number(battery_percent, static_cast<float>(*supply.battery_percent));
  row.integer(charging_status, charging_status_of(M5.Power.getChargeState()));
}
} // namespace reference
