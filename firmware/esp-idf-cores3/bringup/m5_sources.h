#pragma once

// The CoreS3 hardware reads behind the sensor modules (sensor_modules.h).
// Each makes the same M5Unified calls in the same order as the collect before
// modules (#17 step 6), so the buses see no new traffic. Main task only.
// tools/cores3_collect_equality.cpp compiles these against a fake
// M5Unified.h and checks the rows they give.

#include "power_registers.h"
#include "sensor_modules.h"
#include "telemetry_contract.h"
#include <M5Unified.h>
#include <cstdint>

namespace telemetry::m5_sources {
namespace contract = telemetry::contract;

static_assert(board_modules::kImuAccel == m5::IMU_Class::sensor_mask_accel &&
                  board_modules::kImuGyro == m5::IMU_Class::sensor_mask_gyro &&
                  board_modules::kImuMag == m5::IMU_Class::sensor_mask_mag,
              "the module IMU bits are the M5Unified sensor_mask_t bits");

// Each power register through the status returning read, so a bus fault
// leaves its column null instead of M5Unified's folded 0 (#166).
[[nodiscard]] inline power::Byte read_axp_byte(std::uint8_t reg) {
  power::Byte byte;
  byte.ok = M5.Power.Axp2101.readRegister(reg, &byte.value, 1);
  return byte;
}

[[nodiscard]] inline power::Word14 read_axp_word(std::uint8_t reg) {
  std::uint8_t bytes[2] = {};
  const bool ok = M5.Power.Axp2101.readRegister(reg, bytes, sizeof bytes);
  return {.ok = ok, .high = bytes[0], .low = bytes[1]};
}

[[nodiscard]] inline power::Reading read_power() {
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
[[nodiscard]] constexpr contract::ChargingStatus
charging_status_of(m5::charge_state_t state) {
  if (m5::charge_states_any_charging.contains(state))
    return contract::kChargingCharging;
  if (m5::charge_states_any_not_charging.contains(state))
    return contract::kChargingDischarging;
  return contract::kChargingUnknown;
}
static_assert(charging_status_of(m5::charge_state_t::charging) ==
                      contract::kChargingCharging &&
                  charging_status_of(m5::charge_state_t::not_charging) ==
                      contract::kChargingDischarging &&
                  charging_status_of(m5::charge_state_t::full) ==
                      contract::kChargingDischarging &&
                  charging_status_of(m5::charge_state_t::disabled) ==
                      contract::kChargingDischarging &&
                  charging_status_of(m5::charge_state_t::discharging) ==
                      contract::kChargingDischarging &&
                  charging_status_of(m5::charge_state_t::idle) ==
                      contract::kChargingDischarging &&
                  charging_status_of(m5::charge_state_t::not_initialized) ==
                      contract::kChargingUnknown &&
                  charging_status_of(m5::charge_state_t::io_error) ==
                      contract::kChargingUnknown &&
                  charging_status_of(m5::charge_state_t::undetermined) ==
                      contract::kChargingUnknown &&
                  charging_status_of(m5::charge_state_t::unsupported) ==
                      contract::kChargingUnknown,
              "charging_status must follow the M5Unified charge state sets");

// update() only while the IMU is on. getImuData() runs either way, the mag
// raw counts only when fresh and getTemp() only while the IMU is on.
[[nodiscard]] inline board_modules::ImuRead read_imu() {
  const auto fresh =
      M5.Imu.isEnabled() ? M5.Imu.update() : m5::IMU_Class::sensor_mask_none;
  m5::IMU_Class::imu_data_t imu{};
  M5.Imu.getImuData(&imu);
  board_modules::ImuRead out{
      .fresh = static_cast<std::uint32_t>(fresh),
      .accel = {imu.accel.x, imu.accel.y, imu.accel.z},
      .gyro = {imu.gyro.x, imu.gyro.y, imu.gyro.z},
      .mag = {},
      .temperature = std::nullopt,
  };
  if (fresh & m5::IMU_Class::sensor_mask_mag)
    out.mag = {M5.Imu.getRawData(6), M5.Imu.getRawData(7),
               M5.Imu.getRawData(8)};
  float temperature;
  if (M5.Imu.isEnabled() && M5.Imu.getTemp(&temperature))
    out.temperature = temperature;
  return out;
}

// One read() of the light sensor, then whether begin() found it. A template
// so the host fixture can pass a fake in place of telemetry::Ltr553.
template <class Sensor>
[[nodiscard]] board_modules::LightRead read_light(const Sensor &sensor) {
  const auto reading = sensor.read();
  return {.available = sensor.available(), .reading = reading};
}

// The power registers, then the charge state.
[[nodiscard]] inline board_modules::PowerRead read_supply() {
  const auto supply = read_power();
  return {.supply = supply,
          .charging = charging_status_of(M5.Power.getChargeState())};
}

[[nodiscard]] inline board_modules::RtcRead read_rtc() {
  m5::rtc_datetime_t rtc{};
  if (!M5.Rtc.isEnabled() || !M5.Rtc.getDateTime(&rtc))
    return {};
  return {.ok = true,
          .year = rtc.date.year,
          .month = rtc.date.month,
          .date = rtc.date.date,
          .hours = rtc.time.hours,
          .minutes = rtc.time.minutes,
          .seconds = rtc.time.seconds};
}

[[nodiscard]] inline board_modules::TouchRead read_touch() {
  const std::int32_t count = M5.Touch.getCount();
  if (count == 0)
    return {};
  const auto &touch = M5.Touch.getDetail();
  return {.count = count, .x = touch.x, .y = touch.y};
}
} // namespace telemetry::m5_sources
