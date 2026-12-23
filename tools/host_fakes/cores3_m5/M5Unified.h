#pragma once

// Host fake of the few M5Unified calls the CoreS3 collect makes (#17 step 6).
// Test only. The types keep the M5Unified names, enum values and member
// types of the pinned library, and each read returns what the test scripted.
// Every call that reaches a bus appends its name to m5_fake::trace, so the
// row equality fixture can compare the read order of two collects. Cached
// accessor isEnabled leaves no trace.

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>

namespace m5_fake {
inline std::string trace;
inline void call(const std::string &name) { trace += name + ' '; }
} // namespace m5_fake

namespace m5 {
enum class charge_state_t : std::int8_t {
  not_initialized = -3,
  io_error = -2,
  undetermined = -1,
  unsupported = 0,
  charging = 1,
  not_charging = 2,
  full = 3,
  disabled = 4,
  discharging = 5,
  idle = 6,
};

class charge_state_set_t {
public:
  constexpr charge_state_set_t() = default;
  constexpr bool contains(charge_state_t state) const {
    return (bits_ & bit_of(state)) != 0;
  }
  friend constexpr charge_state_set_t operator|(charge_state_set_t set,
                                                charge_state_t state) {
    set.bits_ |= bit_of(state);
    return set;
  }

private:
  static constexpr std::uint16_t bit_of(charge_state_t state) {
    return static_cast<std::uint16_t>(
        1U << (static_cast<int>(state) -
               static_cast<int>(charge_state_t::not_initialized)));
  }
  std::uint16_t bits_ = 0;
};

inline constexpr charge_state_set_t charge_states_any_charging =
    charge_state_set_t() | charge_state_t::charging;
inline constexpr charge_state_set_t charge_states_any_not_charging =
    charge_state_set_t() | charge_state_t::not_charging | charge_state_t::full |
    charge_state_t::disabled | charge_state_t::discharging |
    charge_state_t::idle;

class IMU_Class {
public:
  struct imu_3d_t {
    float x;
    float y;
    float z;
  };
  struct imu_data_t {
    std::uint32_t usec;
    imu_3d_t accel;
    imu_3d_t gyro;
    imu_3d_t mag;
  };
  enum sensor_mask_t {
    sensor_mask_none = 0,
    sensor_mask_accel = 1 << 0,
    sensor_mask_gyro = 1 << 1,
    sensor_mask_mag = 1 << 2,
  };

  bool isEnabled() const { return enabled; }
  sensor_mask_t update() {
    m5_fake::call("imu.update");
    return fresh;
  }
  void getImuData(imu_data_t *out) {
    m5_fake::call("imu.data");
    *out = data;
  }
  std::int16_t getRawData(std::size_t index) {
    m5_fake::call("imu.raw" + std::to_string(index));
    return raw[index];
  }
  bool getTemp(float *out) {
    m5_fake::call("imu.temp");
    if (temperature_ok)
      *out = temperature;
    return temperature_ok;
  }

  // Scripted by the test.
  bool enabled = false;
  sensor_mask_t fresh = sensor_mask_none;
  imu_data_t data{};
  std::array<std::int16_t, 9> raw{};
  bool temperature_ok = false;
  float temperature = 0;
};

struct rtc_datetime_t {
  rtc_datetime_t() = default;
  explicit rtc_datetime_t(const std::tm &) {}
  struct {
    std::int16_t year = 0;
    std::int8_t month = 0, date = 0;
  } date;
  struct {
    std::int8_t hours = 0, minutes = 0, seconds = 0;
  } time;
};

} // namespace m5

namespace m5_fake {
struct AxpFake {
  bool readRegister(std::uint8_t reg, std::uint8_t *out,
                    std::size_t length) const {
    call("axp." + std::to_string(reg));
    if (!ok[reg])
      return false;
    for (std::size_t i = 0; i < length; ++i)
      out[i] = registers[(reg + i) & 0xFF];
    return true;
  }
  bool writeRegister8(std::uint8_t, std::uint8_t) { return false; }
  std::array<std::uint8_t, 256> registers{};
  std::array<bool, 256> ok{};
};

struct PowerFake {
  m5::charge_state_t getChargeState() {
    call("power.charge");
    return charge;
  }
  AxpFake Axp2101;
  m5::charge_state_t charge = m5::charge_state_t::not_initialized;
};

struct I2cFake {
  bool readRegister(std::uint8_t address, std::uint8_t reg, std::uint8_t *out,
                    std::size_t length, std::uint32_t frequency) const {
    call("i2c." + std::to_string(address) + "." + std::to_string(reg) + "@" +
         std::to_string(frequency));
    if (!ok)
      return false;
    for (std::size_t i = 0; i < length; ++i)
      out[i] = value;
    return true;
  }
  bool writeRegister8(std::uint8_t, std::uint8_t, std::uint8_t,
                      std::uint32_t) const {
    return ok;
  }
  bool ok = false;
  std::uint8_t value = 0;
};

// A CoreS3 whose clock was never set.
struct RtcFake {
  bool isEnabled() const { return false; }
  bool getVoltLow() const { return true; }
  bool getDateTime(m5::rtc_datetime_t *) const { return false; }
  bool setDateTime(const m5::rtc_datetime_t &) const { return false; }
};

struct Device {
  m5::IMU_Class Imu;
  PowerFake Power;
  I2cFake In_I2C;
  RtcFake Rtc;
};
} // namespace m5_fake

inline m5_fake::Device M5;
