#pragma once

// CoreS3 power columns from raw AXP2101 and AW9523 register bytes (#166).
// Pure. Host tested by tools/telemetry_contract_fixture.cpp.
//
// M5Unified folds a failed I2C read to 0 (readRegister8 is value_or(0) and
// readRegister14 ignores the read status), so its power getters cannot tell a
// bus fault from "no USB, empty battery". The board reads each register
// through the status returning readRegister and passes the bytes here. A
// failed read leaves its column null. Decoding follows the pinned M5Unified
// AXP2101 and CoreS3 paths. A good read gives the same value as before, except
// battery_mv, which is now the exact ADC count. The M5Unified getter went
// through float volts and truncated, so it could read 1 mV lower.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>

namespace telemetry::power {

// AXP2101 registers, at I2C address 0x34.
inline constexpr std::uint8_t kAxpStatus = 0x00;  // bit 5 VBUS good
inline constexpr std::uint8_t kAxpBattery = 0x34; // 14 bit, mV
inline constexpr std::uint8_t kAxpVbus = 0x38;    // 14 bit, mV
inline constexpr std::uint8_t kAxpLevel = 0xA4;   // fuel gauge, percent
inline constexpr std::uint8_t kVbusGood = 0x20;
// REG 62H ICC charger setting, bits 4:0 the constant current limit (AXP2101
// datasheet V1.0 section 6.13.2.60). 25 mA steps to 200 mA (code 8), then
// 100 mA steps to 1000 mA (code 16). The power on value comes from EFUSE,
// section 6.7.1 lists 300 mA as the default. Bits 7:5 read 0.
inline constexpr std::uint8_t kAxpChargeCurrent = 0x62;
inline constexpr std::uint8_t kChargeCurrentMask = 0x1F;
// AW9523 output port 0, at I2C address 0x58, as M5Unified reads it.
inline constexpr std::uint8_t kAw9523Address = 0x58;
inline constexpr std::uint8_t kAwPort0 = 0x02;
inline constexpr std::uint8_t kExternal5vBit = 0x02; // BUS EN
inline constexpr std::uint8_t kUsbOutputBit = 0x20;  // USB OTG EN
// A 14 bit ADC channel with nothing on it reads near full scale. M5Unified
// reports such a VBUS reading as 0 mV, and so does this decoder.
inline constexpr std::uint16_t kAdcFullScale = 0x3FFF;
inline constexpr std::uint16_t kAdcInvalidMin = kAdcFullScale - 32;
// battery_mv plausible range from telemetry_semantics.inc. A reading outside
// it is not a single Li-ion cell (for example no battery fitted), so the
// column stays null. The fixture checks these against the .inc.
inline constexpr std::int32_t kBatteryMinMv = 2500;
inline constexpr std::int32_t kBatteryMaxMv = 4500;

struct Byte {
  bool ok = false;
  std::uint8_t value = 0;
};

struct Word14 {
  bool ok = false;
  std::uint8_t high = 0;
  std::uint8_t low = 0;
};

struct Registers {
  Byte status;
  Word14 vbus;
  Word14 battery;
  Byte level;
  Byte port0;
};

struct Reading {
  std::optional<std::int32_t> vbus_mv;
  std::optional<std::int32_t> battery_mv;
  std::optional<std::int32_t> battery_percent;
  std::optional<bool> external_5v;
  std::optional<bool> usb_output;
  // STATUS1 bit 5, the PMIC's own word that USB power is present. Null when
  // the status read failed. The battery stop uses it for external power.
  std::optional<bool> vbus_good;
};

[[nodiscard]] constexpr std::int32_t raw14(const Word14 &word) {
  return static_cast<std::int32_t>((word.high & 0x3F) << 8 | word.low);
}

[[nodiscard]] constexpr std::optional<std::int32_t>
vbus_mv_of(const Byte &status, const Word14 &vbus) {
  if (!status.ok)
    return std::nullopt;
  if ((status.value & kVbusGood) == 0)
    return 0; // the PMIC reports no USB input
  if (!vbus.ok)
    return std::nullopt;
  const auto raw = raw14(vbus);
  return raw >= kAdcInvalidMin ? 0 : raw;
}

[[nodiscard]] constexpr std::optional<std::int32_t>
battery_mv_of(const Word14 &battery) {
  if (!battery.ok)
    return std::nullopt;
  const auto raw = raw14(battery);
  if (raw < kBatteryMinMv || raw > kBatteryMaxMv)
    return std::nullopt;
  return raw;
}

// The fuel gauge reads 0 with no cell fitted, so a level counts only beside a
// battery voltage (#351). An empty cell keeps its 0.
[[nodiscard]] constexpr std::optional<std::int32_t>
battery_percent_of(const Byte &level,
                   const std::optional<std::int32_t> &battery_mv) {
  if (!level.ok || !battery_mv)
    return std::nullopt;
  const auto percent = static_cast<std::int32_t>(level.value);
  if (percent > 100)
    return std::nullopt;
  return percent;
}

[[nodiscard]] constexpr std::optional<bool> port_bit(const Byte &port,
                                                     std::uint8_t bit) {
  if (!port.ok)
    return std::nullopt;
  return (port.value & bit) != 0;
}

[[nodiscard]] constexpr Reading decode(const Registers &registers) {
  const auto battery = battery_mv_of(registers.battery);
  return {
      .vbus_mv = vbus_mv_of(registers.status, registers.vbus),
      .battery_mv = battery,
      .battery_percent = battery_percent_of(registers.level, battery),
      .external_5v = port_bit(registers.port0, kExternal5vBit),
      .usb_output = port_bit(registers.port0, kUsbOutputBit),
      .vbus_good = port_bit(registers.status, kVbusGood),
  };
}

// REG 62H code for a charge current, the largest datasheet step at or below
// `milliamps`, from 0 to 1000 mA. The datasheet table lists 0 mA and codes 4
// (100 mA) to 16 and marks the others reserved, and M5Unified treats code 4
// as the lowest step, so a request below 100 mA gives 0 mA, never code 1 to 3.
[[nodiscard]] constexpr std::uint8_t
charge_current_code(std::int32_t milliamps) {
  if (milliamps < 100)
    return 0;
  if (milliamps <= 200)
    return static_cast<std::uint8_t>(milliamps / 25);
  if (milliamps >= 1000)
    return 16;
  return static_cast<std::uint8_t>(8 + (milliamps - 200) / 100);
}

// The current a REG 62H byte selects, or null for a reserved code, 1 to 3
// or above 16.
[[nodiscard]] constexpr std::optional<std::int32_t>
charge_current_ma(std::uint8_t value) {
  const auto code = static_cast<std::int32_t>(value & kChargeCurrentMask);
  if (code == 0)
    return 0;
  if (code < 4)
    return std::nullopt;
  if (code <= 8)
    return code * 25;
  if (code <= 16)
    return 200 + (code - 8) * 100;
  return std::nullopt;
}
static_assert(charge_current_code(200) == 0x08 &&
                  charge_current_code(300) == 0x09 &&
                  charge_current_code(250) == 0x08 &&
                  charge_current_code(1000) == 0x10 &&
                  charge_current_code(100) == 0x04 &&
                  charge_current_code(99) == 0 && charge_current_code(0) == 0,
              "REG 62H codes from the AXP2101 datasheet table");
static_assert(charge_current_ma(0x08) == 200 &&
                  charge_current_ma(0x09) == 300 &&
                  charge_current_ma(0x10) == 1000 && !charge_current_ma(0x11) &&
                  charge_current_ma(0x00) == 0 &&
                  charge_current_ma(0x04) == 100 && !charge_current_ma(0x01) &&
                  !charge_current_ma(0x03),
              "REG 62H currents from the AXP2101 datasheet table");

// Whether USB power counts as external power for the battery stop (#167).
// With the USB OTG output on (AW9523 P0_5) the board's own boost drives VBUS
// from the cell, so VBUS good says nothing about a charger. Only VBUS good
// read with that output known to be off counts. Anything else is null, and
// the cell voltage alone decides. The firmware never turns OTG on today.
[[nodiscard]] constexpr std::optional<bool>
external_power_of(const Reading &reading) {
  if (reading.usb_output != false)
    return std::nullopt;
  return reading.vbus_good;
}

// Text for the DIAG power line and the device page (#199). An absent value
// prints as `null` on the serial line and `--` on the screen, never as 0.
inline constexpr std::size_t kIntTextBytes = 12; // "-2147483648" and NUL
using IntText = std::array<char, kIntTextBytes>;

[[nodiscard]] inline const char *int_text(const std::optional<std::int32_t> &v,
                                          IntText &buffer, const char *absent) {
  if (!v)
    return absent;
  std::snprintf(buffer.data(), buffer.size(), "%d", static_cast<int>(*v));
  return buffer.data();
}

[[nodiscard]] constexpr const char *bool_text(const std::optional<bool> &v,
                                              const char *on, const char *off,
                                              const char *absent) {
  return !v ? absent : (*v ? on : off);
}

} // namespace telemetry::power
