#pragma once

// The CoreS3 logger collect from before the module split (#17 step 6), kept
// verbatim as the reference of the row equality fixture in
// cores3_collect_equality.cpp. Test only. Never include it in firmware.
// Change it only to follow a contract change the modules make on purpose.
// The only edits are the namespace, inline on the power reads, and the
// collect signature, which takes the snapshot and the light sensor that were
// file globals.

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
  row.integer(pms_status, status);
  if (pms.present) {
    row.counter(pms_age_ms, embedded_sensor_codecs::plantower::frame_age_ms(
                                now, pms.received_mono_us));
    row.counter(pms_received_mono_us, pms.received_mono_us);
    row.integer(pms_firmware, pms.firmware);
    row.integer(pms_error, pms.error);
  }
  if (status == kPmsValid)
    for (std::size_t i = 0; i < 12; ++i)
      row.integer(static_cast<Field>(pm1_cf1_ug_m3 + i), pms.values[i]);
  row.counter(pms_frames, pms.frames);
  row.counter(pms_checksum_errors, pms.checksum_errors);
  row.counter(pms_length_errors, pms.length_errors);
  const auto fresh =
      M5.Imu.isEnabled() ? M5.Imu.update() : m5::IMU_Class::sensor_mask_none;
  row.integer(imu_fresh_mask, fresh);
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
  row.integer(proximity_status, !light_sensor.available()
                                    ? kProximityUnavailable
                                : light.io_error         ? kProximityIoError
                                : !light.proximity_fresh ? kProximityNotFresh
                                : light.proximity_valid  ? kProximityValid
                                                         : kProximitySaturated);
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
    row.integer(battery_percent, *supply.battery_percent);
  row.integer(charging_status, charging_status_of(M5.Power.getChargeState()));
  // CoreS3 getBatteryCurrent() is an unsupported constant zero. Leave null.
  if (supply.external_5v)
    row.integer(external_5v_enabled, *supply.external_5v);
  if (supply.usb_output)
    row.integer(usb_output_enabled, *supply.usb_output);
  m5::rtc_datetime_t rtc{};
  const bool rtc_ok = M5.Rtc.isEnabled() && M5.Rtc.getDateTime(&rtc);
  row.integer(rtc_read_ok, rtc_ok);
  if (rtc_ok) {
    row.integer(rtc_date_yyyymmdd,
                rtc.date.year * 10000 + rtc.date.month * 100 + rtc.date.date);
    row.integer(rtc_time_hhmmss, rtc.time.hours * 10000 +
                                     rtc.time.minutes * 100 + rtc.time.seconds);
  }
  row.integer(touch_points, M5.Touch.getCount());
  if (M5.Touch.getCount()) {
    const auto &touch = M5.Touch.getDetail();
    row.integer(touch_x_px, touch.x);
    row.integer(touch_y_px, touch.y);
  }
}
} // namespace reference
