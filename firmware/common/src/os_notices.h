#pragma once

// The notices a Thing shows its owner (decision record 0005). Each notice is
// one bit of a u16 that STATUS sends as `nt` over BLE and LAN, so a phone in
// range or on the same network shows the same thing as the board screen.
// Bits are fixed and never reused. A new notice takes the next free bit, an
// entry in docs/shared/mobile-migration.md and a string on each screen.
// Pure C++23, no ESP-IDF include, so host tests compile it as is.

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace opensensor::notice {

// The enum value is the bit position. kAll lists them by priority, highest
// first, and the first raised one is what a one-line screen shows. Priority
// is not bit order. HoldFull outranks TimeNeeded because it only rises while
// TimeNeeded is raised too. BatteryLow comes first, since the cell can run
// out while the owner reads any other line. FlashFallback ranks after the
// recording notices, rows are still saved. UploadStopped ranks last, every
// row is on the card and only the copy in the owner's store waits for the
// app (#144).
enum class Notice : std::uint8_t {
  SetupNeeded = 0,    // Not recording until the app finishes setup.
  StorageStopped = 1, // Rows reach no file (card or flash fault).
  TimeNeeded = 2,     // No UTC yet, rows wait in memory.
  HoldFull = 3,       // Still no UTC, the oldest waiting rows drop.
  FlashFallback = 4,  // Rows go to the internal flash, not the card (#216).
  BatteryLow = 5,     // Critical battery on no external power, not recording.
  UploadStopped = 6,  // The uploader stopped until the app fixes its target.
};

inline constexpr std::array kAll = {
    Notice::BatteryLow,   Notice::SetupNeeded, Notice::StorageStopped,
    Notice::HoldFull,     Notice::TimeNeeded,  Notice::FlashFallback,
    Notice::UploadStopped};

struct Set {
  std::uint16_t bits = 0;
  constexpr void raise(Notice notice) {
    bits =
        static_cast<std::uint16_t>(bits | (1U << std::to_underlying(notice)));
  }
  [[nodiscard]] constexpr Set with(Notice notice) const {
    Set copy = *this;
    copy.raise(notice);
    return copy;
  }
  [[nodiscard]] constexpr bool has(Notice notice) const {
    return (bits >> std::to_underlying(notice)) & 1U;
  }
  [[nodiscard]] constexpr bool empty() const { return bits == 0; }
  bool operator==(const Set &) const = default;
};

// The raised notice with the highest priority, nullopt when none is raised.
[[nodiscard]] constexpr std::optional<Notice> top(Set set) {
  for (const auto notice : kAll)
    if (set.has(notice))
      return notice;
  return std::nullopt;
}

// Serial and log key, stable like the bit.
[[nodiscard]] constexpr std::string_view key(Notice notice) {
  switch (notice) {
  case Notice::SetupNeeded:
    return "setup_needed";
  case Notice::StorageStopped:
    return "storage_stopped";
  case Notice::TimeNeeded:
    return "time_needed";
  case Notice::HoldFull:
    return "hold_full";
  case Notice::FlashFallback:
    return "flash_fallback";
  case Notice::BatteryLow:
    return "battery_low";
  case Notice::UploadStopped:
    return "upload_stopped";
  }
  return "unknown";
}

// One line of English for a screen without a translation table. At most 52
// characters, the CoreS3 footer. The e-paper boards translate through their
// own string table.
[[nodiscard]] constexpr std::string_view english(Notice notice) {
  switch (notice) {
  case Notice::SetupNeeded:
    return "Not recording, finish setup in the OpenSensor app";
  case Notice::StorageStopped:
    return "Not saving, check the storage card";
  case Notice::TimeNeeded:
    return "Waiting for time, connect Wi-Fi or open the app";
  case Notice::HoldFull:
    return "Still no time, oldest waiting readings dropped";
  case Notice::FlashFallback:
    return "Saving to internal memory, check the storage card";
  case Notice::BatteryLow:
    return "Battery low, not recording, connect power";
  case Notice::UploadStopped:
    return "Upload stopped, fix it in the OpenSensor app";
  }
  return "";
}

} // namespace opensensor::notice
