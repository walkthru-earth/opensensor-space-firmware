#pragma once

// Probe, start and poll of the two Sensirion sensors on the gauge I2C bus
// (#292), the SEN63C at 0x6B and the SPS30 at 0x69. Each fills one Snapshot
// that sensor_modules.h turns into a row.
//
// Board task only, like every other user of that bus. Pure and host tested.
// The bus, the clock and the log come in as callbacks, so
// tools/test_waveshare_contract.cpp runs both against fake sensors.
//
// Both sensors are optional. An absent one costs a few NACKed transactions
// per retry, the retries back off from 1 s to 60 s, and its columns stay
// null. Neither can stop the gauge, the PMS5003T or the logger.

#include "sensor_modules.h"
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <embedded_sensor_codecs/sen6x.h>
#include <embedded_sensor_codecs/sps30.h>
#include <expected>

namespace board_modules {

// What the board lends to both sensors besides the bus.
struct Host {
  // Monotonic microseconds, esp_timer_get_time on the device.
  std::int64_t (*now_us)() = nullptr;
  // Writes one finished log line, newline included.
  void (*print)(const char *line) = nullptr;
  // The error code of the last bus transaction, for the log only.
  int (*bus_error)() = nullptr;
};

// Both sensors make one result per second. Polling twice as often keeps the
// newest result well inside the 3 s stale limit.
inline constexpr std::int64_t kSensorPollUs = 500000;
// The device status is read every 10th poll, every 5 s.
inline constexpr unsigned kStatusEveryPolls = 10;
static_assert(kSensorPollUs * kStatusEveryPolls == kStatusReadUs);
// A probe, a stop or a start can hold the bus task for about 1.5 s, most of it
// the wait after a SEN63C stop. None begins this close before a sample is due.
inline constexpr std::int64_t kQuietBeforeSampleUs = 2000000;
// True when such a step may begin. `due_us` is the next sample deadline. One
// that has passed, as when no sample was taken yet, holds nothing back.
[[nodiscard]] constexpr bool may_block(std::int64_t now, std::int64_t due_us) {
  return due_us < now || due_us - now > kQuietBeforeSampleUs;
}
// Consecutive failed transactions before a sensor counts as gone.
inline constexpr unsigned kLostAfterFailures = 5;
inline constexpr std::int64_t kRetryMinUs = 1000000;
inline constexpr std::int64_t kRetryMaxUs = 60000000;
// A running sensor with no new result for this long is stopped and started
// again. The SPS30 gives no new values during its automatic 10 s fan
// cleaning (datasheet 4.2), so its limit is longer than that.
inline constexpr std::int64_t kSen6xRestartAfterUs = 10000000;
inline constexpr std::int64_t kSps30RestartAfterUs = 15000000;
static_assert(kSps30RestartAfterUs >
              embedded_sensor_codecs::Sps30::kFanCleaningMs * 1000LL);

// The part both sensors share, the poll timer, the retry back-off, the
// failure count, the restart rule and the status latch.
template <class Values> class SensorBase {
public:
  constexpr SensorBase(const char *name, const Host &host,
                       Snapshot<Values> &snapshot)
      : name_(name), host_(host), snapshot_(snapshot) {}

protected:
  [[gnu::format(printf, 2, 3)]] void log(const char *format, ...) const {
    std::array<char, 224> line{};
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line.data(), line.size(), format, arguments);
    va_end(arguments);
    host_.print(line.data());
  }
  [[nodiscard]] std::int64_t now() const { return host_.now_us(); }
  [[nodiscard]] std::uint32_t now_ms() const {
    return static_cast<std::uint32_t>(now() / 1000);
  }
  void back_off() {
    next_attempt_us_ = now() + retry_us_;
    retry_us_ = std::min(retry_us_ * 2, kRetryMaxUs);
  }
  // Counts one failed transaction. After kLostAfterFailures in a row the
  // sensor is gone, and the next probe has to find it again.
  void failed(const char *operation, const char *error) {
    if (++failures_ < kLostAfterFailures)
      return;
    log("OS %s lost operation=%s error=%s i2c_error=%d\n", name_, operation,
        error, host_.bus_error());
    snapshot_ = {};
    stop_pending_ = false;
    failures_ = 0;
    refusal_logged_ = false;
    back_off();
  }
  // The probe found no sensor, or the wrong one. Logged once per loss.
  void refused(const char *reason, const char *detail, std::uint8_t address) {
    if (!refusal_logged_)
      log("OS %s absent reason=%s detail=%s i2c_error=%d addr=0x%02x\n", name_,
          reason, detail, host_.bus_error(), address);
    refusal_logged_ = true;
    back_off();
  }
  void found() {
    snapshot_ = {};
    snapshot_.present = true;
    snapshot_.status_mono_us = now();
    stop_pending_ = false;
    status_logged_ = false;
    status_retry_ = false;
    status_stale_logged_ = false;
    refusal_logged_ = false;
    failures_ = 0;
    polls_ = 0;
    next_attempt_us_ = now();
  }
  // For the footer `sensors`, after found().
  void set_firmware(unsigned major, unsigned minor) {
    std::snprintf(snapshot_.firmware.data(), snapshot_.firmware.size(), "%u.%u",
                  major, minor);
  }
  void started() {
    snapshot_.measuring = true;
    snapshot_.start_mono_us = now();
    snapshot_.has_values = false;
    retry_us_ = kRetryMinUs;
    failures_ = 0;
    log("OS %s started mono_us=%lld\n", name_,
        static_cast<long long>(snapshot_.start_mono_us));
  }
  void store(const Values &values) {
    snapshot_.values = values;
    snapshot_.has_values = true;
    snapshot_.received_mono_us = now();
  }
  // Latches `raw` for the next row. `latest` is what the latch restarts from
  // after that row.
  void latch_status(std::uint32_t raw, std::uint32_t latest) {
    if (!status_logged_ || raw != logged_status_)
      log("OS %s status=0x%08lx\n", name_, static_cast<unsigned long>(raw));
    status_logged_ = true;
    logged_status_ = raw;
    snapshot_.device_status |= raw;
    snapshot_.device_status_latest = latest;
    snapshot_.has_device_status = true;
    snapshot_.status_mono_us = now();
    status_retry_ = false;
    if (status_stale_logged_)
      log("OS %s status_read=ok\n", name_);
    status_stale_logged_ = false;
  }
  // The status read failed while the readings still arrive, so the sensor is
  // not lost. It is tried again at the next poll. Once the last good read is
  // stale the column goes null, and that change is logged once.
  void status_failed(const char *error) {
    status_retry_ = true;
    const auto age = now() - snapshot_.status_mono_us;
    if (status_stale_logged_ || age <= kStatusStaleAfterUs)
      return;
    log("OS %s status_read=stale age_us=%lld error=%s i2c_error=%d\n", name_,
        static_cast<long long>(age), error, host_.bus_error());
    status_stale_logged_ = true;
  }
  // True once a running sensor gave no new result for `limit_us`. Rows go
  // null at once and the next start sends the stop first.
  void restart_when_silent(std::int64_t limit_us) {
    if (!snapshot_.measuring)
      return;
    const auto at = now();
    const auto since = snapshot_.has_values ? snapshot_.received_mono_us
                                            : snapshot_.start_mono_us;
    if (at - since <= limit_us)
      return;
    log("OS %s stale age_us=%lld action=restart\n", name_,
        static_cast<long long>(at - since));
    snapshot_.measuring = false;
    snapshot_.has_values = false;
    stop_pending_ = true;
    next_attempt_us_ = at;
  }
  [[nodiscard]] bool attempt_due() const { return now() >= next_attempt_us_; }
  [[nodiscard]] bool poll_due() {
    const auto at = now();
    if (at < next_poll_us_)
      return false;
    next_poll_us_ = at + kSensorPollUs;
    return true;
  }
  // One poll with no failed transaction. True when the status is due.
  [[nodiscard]] bool polled() {
    failures_ = 0;
    return ++polls_ % kStatusEveryPolls == 0 || status_retry_;
  }

  const char *name_;
  const Host &host_;
  Snapshot<Values> &snapshot_;
  std::int64_t next_attempt_us_ = 0;
  // A measurement may still run in the sensor. It is stopped before the next
  // start, which takes idle mode only.
  bool stop_pending_ = false;

private:
  std::int64_t next_poll_us_ = 0;
  std::int64_t retry_us_ = kRetryMinUs;
  unsigned failures_ = 0;
  unsigned polls_ = 0;
  bool refusal_logged_ = false;
  bool status_logged_ = false;
  bool status_retry_ = false;
  bool status_stale_logged_ = false;
  std::uint32_t logged_status_ = 0;
};

class Sen63cSensor : SensorBase<Sen63cResult> {
  using Driver = embedded_sensor_codecs::Sen6x;
  using Error = embedded_sensor_codecs::Sen6xError;

public:
  constexpr Sen63cSensor(const embedded_sensor_codecs::Sen6xIo &io,
                         const Host &host, Sen63cSnapshot &snapshot)
      : SensorBase("SEN6X", host, snapshot), driver_(io) {}

  // The module init. One probe, true when a SEN63C answered. poll() starts
  // the measurement, so boot does not wait for the CO2 window below.
  [[nodiscard]] bool begin() {
    probe();
    return snapshot_.present;
  }

  // Call on every main loop pass. It does nothing until a poll is due. With
  // `blocking` false it reads a running sensor and begins no probe or start.
  void poll(bool blocking = true) {
    if (!poll_due())
      return;
    if (!snapshot_.present) {
      if (blocking && attempt_due())
        probe();
    } else if (!snapshot_.measuring) {
      if (blocking && attempt_due())
        start();
    } else {
      measure();
    }
  }

private:
  static const char *text(Error error) {
    return embedded_sensor_codecs::sen6x_error_name(error);
  }

  // The same steps as the two e-paper boards, a stop and then Get Product Name
  // (0xD014), which both of their SEN63C answered. It never calls the driver's
  // identify(). A real SEN63C with firmware 5.2 answers Get Product Type
  // (0xD002) with "00085700" (#292, 2026-12-21). codecs v1.2.0 does not match
  // that text, so it would name no variant and refuse the values reads. The
  // SEN6x family shares one address and each member has its own layout, so
  // another name is refused, not stored.
  void probe() {
    // An ESP32 reset does not reset the sensor, so it may still measure, and
    // its last start is unknown. The driver then holds the next start back
    // for the 24 s CO2 conditioning window (datasheet 4.8.1). An idle sensor
    // may refuse the stop, so its result says nothing. A later probe knows
    // the last start and needs only the plain stop.
    if (first_probe_)
      static_cast<void>(driver_.stop_after_warm_reboot(now_ms()));
    else
      static_cast<void>(driver_.stop_measurement());
    first_probe_ = false;
    const auto name = driver_.product_name();
    if (!name) {
      refused("no-answer", text(name.error()), Driver::kAddress);
      return;
    }
    if (name->view() != "SEN63C") {
      refused("wrong-model", name->c_str(), Driver::kAddress);
      return;
    }
    const auto serial = driver_.serial_number();
    const auto version = driver_.version();
    log("OS SEN6X present product=%s serial=%s version=%u.%u\n", name->c_str(),
        serial ? serial->c_str() : "unknown",
        version ? unsigned{version->major} : 0U,
        version ? unsigned{version->minor} : 0U);
    found();
    if (version)
      set_firmware(version->major, version->minor);
    read_status();
  }

  void start() {
    if (stop_pending_) {
      if (const auto stopped = driver_.stop_measurement(); !stopped) {
        failed("stop", text(stopped.error()));
        back_off();
        return;
      }
      stop_pending_ = false;
    }
    if (const auto left_ms = driver_.conditioning_left_ms(now_ms());
        left_ms != 0) {
      next_attempt_us_ = now() + std::int64_t{left_ms} * 1000;
      return;
    }
    if (const auto done = driver_.start_continuous_measurement(now_ms());
        !done) {
      // The sensor may have taken the command and lost the answer.
      stop_pending_ = true;
      failed("start", text(done.error()));
      back_off();
      return;
    }
    started();
  }

  void measure() {
    const auto ready = driver_.data_ready();
    if (!ready) {
      failed("data-ready", text(ready.error()));
      return;
    }
    if (*ready) {
      const auto mass = driver_.read_sen63c_values();
      if (!mass) {
        failed("read-values", text(mass.error()));
        return;
      }
      const auto number = driver_.read_number_concentrations();
      // Mass and climate are good on their own, so they are stored either
      // way and only the number concentrations go null.
      store({.mass = *mass,
             .number =
                 number ? *number
                        : embedded_sensor_codecs::Sen6xNumberConcentrations{}});
      if (!number) {
        failed("read-numbers", text(number.error()));
        return;
      }
    }
    if (polled())
      read_status();
    restart_when_silent(kSen6xRestartAfterUs);
  }

  // Error bits are sticky, so the board clears them after it has read them,
  // and an error that went away leaves the rows after the next one.
  void read_status() {
    const auto status = driver_.read_device_status();
    if (!status) {
      status_failed(text(status.error()));
      return;
    }
    auto raw = status->raw;
    auto latest = raw;
    if (status->sen63c_error()) {
      if (const auto clear = driver_.read_and_clear_device_status(); clear) {
        raw |= clear->raw;
        latest =
            clear->raw & ~embedded_sensor_codecs::Sen6xStatus::kSen63cErrors;
      } else {
        failed("clear-status", text(clear.error()));
        if (!snapshot_.present)
          return;
      }
    }
    latch_status(raw, latest);
  }

  Driver driver_;
  bool first_probe_ = true;
};

class Sps30Sensor : SensorBase<embedded_sensor_codecs::Sps30Values> {
  using Driver = embedded_sensor_codecs::Sps30;
  using Error = embedded_sensor_codecs::Sps30Error;
  using Status = embedded_sensor_codecs::Sps30Status;

public:
  constexpr Sps30Sensor(const embedded_sensor_codecs::Sps30Io &io,
                        const Host &host, Sps30Snapshot &snapshot)
      : SensorBase("SPS30", host, snapshot), driver_(io) {}

  // The module init. One probe, true when an SPS30 answered.
  [[nodiscard]] bool begin() {
    probe();
    return snapshot_.present;
  }

  // Call on every main loop pass. It does nothing until a poll is due. With
  // `blocking` false it reads a running sensor and begins no probe or start.
  void poll(bool blocking = true) {
    if (!poll_due())
      return;
    if (!snapshot_.present) {
      if (blocking && attempt_due())
        probe();
    } else if (!snapshot_.measuring) {
      if (blocking && attempt_due())
        start();
    } else {
      measure();
    }
  }

private:
  static const char *text(Error error) {
    return embedded_sensor_codecs::sps30_error_name(error);
  }

  // Read Version is a firmware 1.0 command and opens the driver's firmware
  // gates, so it decides that a sensor is there. The product type is
  // "00080000" on every SPS30 (datasheet 6.3.9). Another readable one is
  // refused, because a SEN5x shares address 0x69. A product type that cannot
  // be read is only logged, since no SPS30 has answered it on this bus yet.
  void probe() {
    const auto version = driver_.version();
    if (!version) {
      refused("no-answer", text(version.error()), Driver::kAddress);
      return;
    }
    const auto type = driver_.product_type();
    if (type && type->view() != Driver::kProductType) {
      refused("wrong-model", type->c_str(), Driver::kAddress);
      return;
    }
    const auto serial = driver_.serial_number();
    log("OS SPS30 present product=%s serial=%s version=%u.%u "
        "status_register=%u\n",
        type ? type->c_str() : text(type.error()),
        serial ? serial->c_str() : "unknown", unsigned{version->major},
        unsigned{version->minor}, driver_.supports(Driver::kReadDeviceStatus));
    found();
    set_firmware(version->major, version->minor);
    // An ESP32 reset does not reset the sensor, so it may still measure. A
    // stop is for measurement mode only (datasheet table 8), and an idle
    // sensor may refuse it, so its result says nothing.
    static_cast<void>(driver_.stop_measurement());
    read_status();
    if (snapshot_.present)
      start();
  }

  void start() {
    if (stop_pending_) {
      if (const auto stopped = driver_.stop_measurement(); !stopped) {
        failed("stop", text(stopped.error()));
        back_off();
        return;
      }
      stop_pending_ = false;
    }
    if (const auto done = driver_.start_measurement(); !done) {
      // The sensor may have taken the command and lost the answer.
      stop_pending_ = true;
      failed("start", text(done.error()));
      back_off();
      return;
    }
    started();
  }

  void measure() {
    const auto ready = driver_.data_ready();
    if (!ready) {
      failed("data-ready", text(ready.error()));
      return;
    }
    if (*ready) {
      const auto values = driver_.read_measured_values();
      if (!values) {
        failed("read-values", text(values.error()));
        return;
      }
      store(*values);
    }
    if (polled())
      read_status();
    restart_when_silent(kSps30RestartAfterUs);
  }

  // Firmware below 2.2 has no status register, so nothing is read and the
  // column stays null. The fan error never clears itself (datasheet 4.4), so
  // the board clears it after it has read it. A fan that still stands sets
  // it again.
  void read_status() {
    if (!driver_.supports(Driver::kReadDeviceStatus))
      return;
    const auto status = driver_.read_device_status();
    if (!status) {
      status_failed(text(status.error()));
      return;
    }
    auto latest = status->raw;
    if (status->error()) {
      if (const auto clear = driver_.clear_device_status(); clear) {
        latest &= ~Status::kErrors;
      } else {
        failed("clear-status", text(clear.error()));
        if (!snapshot_.present)
          return;
      }
    }
    latch_status(status->raw, latest);
  }

  Driver driver_;
};

} // namespace board_modules
