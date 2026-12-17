#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

// The device PIN check of the destructive serial commands (#171, owner
// decision 2026-12-17). `parquet erase-archive <pin>`, `parquet factory-reset
// <pin>` and `parquet config-hex <pin> <hex>` run only with the six digit
// `ble.pin`. The digits are compared in constant time and never echoed.
//
// After kFreeFailures wrong or malformed PINs in a row every attempt waits a
// lockout, kFirstLockoutUs doubled per further failure up to kMaxLockoutUs.
// A locked attempt is refused without a compare and does not count. The
// failure count lives in RTC_NOINIT memory (os_logger.cpp), so a chip reset
// from the cable's DTR or RTS line keeps it and the lockout starts again in
// full after the reset. A power cycle clears it, a bad magic or check word
// starts at zero. A good PIN clears it. Never stored in NVS, which would wear
// the flash.
//
// Pure and host tested (logger/tests/test_privacy.cpp). Times are
// esp_timer_get_time() microseconds since boot, never UTC.
namespace oslogger::pin_gate {

inline constexpr std::size_t kPinDigits = 6;
inline constexpr std::uint32_t kFreeFailures = 3;
inline constexpr std::int64_t kFirstLockoutUs = 30'000'000;
inline constexpr std::int64_t kMaxLockoutUs = 900'000'000;
// "OSPG", the word a valid retained state starts with.
inline constexpr std::uint32_t kMagic = 0x4f535047;

// Why a PIN was refused. Error only, there is no Ok value.
enum class [[nodiscard]] Refusal : std::uint8_t {
  Malformed, // not exactly six ASCII digits
  Wrong,     // six digits that are not the device PIN
  Locked,    // the lockout of earlier failures still runs, not compared
};

[[nodiscard]] constexpr const char *refusal_name(Refusal refusal) {
  using enum Refusal;
  switch (refusal) {
  case Malformed:
    return "malformed";
  case Wrong:
    return "wrong";
  case Locked:
    return "locked";
  }
  return "unknown";
}

// The lockout that follows `failures` failures in a row.
[[nodiscard]] constexpr std::int64_t lockout_us(std::uint32_t failures) {
  if (failures < kFreeFailures)
    return 0;
  std::int64_t lockout = kFirstLockoutUs;
  for (std::uint32_t i = kFreeFailures; i < failures; ++i) {
    lockout *= 2;
    if (lockout >= kMaxLockoutUs)
      return kMaxLockoutUs;
  }
  return lockout;
}

// True when `given` is the six digit form of `pin` (leading zeros kept). Every
// digit is compared, so the time does not depend on where the first wrong
// digit sits. The length is public, six digits, and is checked first. `touch`
// sees each compared position, so a host test can prove there is no early
// exit (logger/tests/test_privacy.cpp). Never return from inside the loop.
template <typename Touch>
[[nodiscard]] constexpr bool same_pin_each(std::string_view given,
                                           std::uint32_t pin, Touch &&touch) {
  if (given.size() != kPinDigits)
    return false;
  unsigned difference = pin > 999'999U ? 1U : 0U;
  std::uint32_t rest = pin;
  for (std::size_t i = kPinDigits; i-- > 0;) {
    const auto expected = static_cast<unsigned char>('0' + rest % 10U);
    rest /= 10U;
    touch(i);
    difference |= static_cast<unsigned char>(given[i]) ^ expected;
  }
  return difference == 0;
}

[[nodiscard]] constexpr bool same_pin(std::string_view given,
                                      std::uint32_t pin) {
  return same_pin_each(given, pin, [](std::size_t) {});
}

[[nodiscard]] constexpr bool well_formed(std::string_view given) {
  if (given.size() != kPinDigits)
    return false;
  return std::ranges::all_of(given,
                             [](char c) { return c >= '0' && c <= '9'; });
}

// The retained state, in RTC_NOINIT memory on the device. `check` guards
// against the random bytes of a cold start.
struct Retained {
  std::uint32_t magic;
  std::uint32_t failures;
  std::uint32_t check;
};

[[nodiscard]] constexpr std::uint32_t check_word(std::uint32_t failures) {
  return ~(kMagic ^ failures);
}

[[nodiscard]] constexpr bool intact(const Retained &state) {
  return state.magic == kMagic && state.check == check_word(state.failures);
}

class Gate {
public:
  // Restores the retained count at boot, or starts at zero when the state is
  // not intact. A restored count of kFreeFailures or more starts its lockout
  // again from `now_us`.
  Gate(Retained &state, std::int64_t now_us) : state_(state) {
    if (!intact(state_))
      store(0);
    const auto lockout = lockout_us(state_.failures);
    locked_until_us_ = lockout ? now_us + lockout : 0;
  }

  [[nodiscard]] std::uint32_t failures() const { return state_.failures; }

  // Seconds left of the running lockout, rounded up, 0 when none runs.
  [[nodiscard]] std::uint32_t retry_after_s(std::int64_t now_us) const {
    if (now_us >= locked_until_us_)
      return 0;
    return static_cast<std::uint32_t>((locked_until_us_ - now_us + 999'999) /
                                      1'000'000);
  }

  // Checks `given` against `pin`. The caller wipes both afterwards.
  [[nodiscard]] std::expected<void, Refusal>
  check(std::string_view given, std::uint32_t pin, std::int64_t now_us) {
    if (now_us < locked_until_us_)
      return std::unexpected(Refusal::Locked);
    const bool formed = well_formed(given);
    if (formed && same_pin(given, pin)) {
      store(0);
      locked_until_us_ = 0;
      return {};
    }
    const std::uint32_t count =
        state_.failures == UINT32_MAX ? UINT32_MAX : state_.failures + 1;
    store(count);
    const auto lockout = lockout_us(count);
    locked_until_us_ = lockout ? now_us + lockout : 0;
    return std::unexpected(formed ? Refusal::Wrong : Refusal::Malformed);
  }

  // A factory reset starts the count again.
  void clear() {
    store(0);
    locked_until_us_ = 0;
  }

private:
  void store(std::uint32_t count) {
    state_.magic = kMagic;
    state_.failures = count;
    state_.check = check_word(count);
  }

  Retained &state_;
  std::int64_t locked_until_us_ = 0;
};

} // namespace oslogger::pin_gate
