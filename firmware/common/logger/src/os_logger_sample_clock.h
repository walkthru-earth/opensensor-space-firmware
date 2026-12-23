#pragma once

// The clock of one sample (decision record 0008). These four values were
// columns before. The logger still needs them in RAM, to date a held row, to
// split files by clock epoch and to write the footer `clock`, so they travel
// with the row as plain members and never reach the file as columns.

#include <cstdint>
#include <utc_clock.h>

namespace oslogger {
struct SampleClock {
  // Time since boot of the sample, esp_timer microseconds.
  std::int64_t mono_us = 0;
  // The anchor the row was dated from, both parts in microseconds. 0 while the
  // row has no UTC time.
  std::int64_t anchor_mono_us = 0;
  std::int64_t anchor_utc_us = 0;
  // Counts the clock epochs of a boot from 1. 0 while there is no anchor.
  std::int32_t epoch = 0;
  bool operator==(const SampleClock &) const = default;
};

// The clock of a sample taken at `mono_us`, dated from one anchor. Generation
// 0 means there is no anchor yet. collect() and the hold drain both use it, so
// a held row is dated exactly as a row taken after the anchor.
[[nodiscard]] constexpr SampleClock sample_clock(std::int64_t mono_us,
                                                 std::int32_t generation,
                                                 std::int64_t anchor_mono_us,
                                                 std::int64_t anchor_utc_ns) {
  if (!generation)
    return {.mono_us = mono_us};
  return {.mono_us = mono_us,
          .anchor_mono_us = anchor_mono_us,
          .anchor_utc_us = opensensor::utc::ns_to_us(anchor_utc_ns),
          .epoch = generation};
}

// event_time_utc_us of a dated sample. Anchors are whole microseconds, so this
// is opensensor::utc::estimate_us and it turns around with no rounding. A
// reader gets mono_us back from the footer `clock` as
// event_time_utc_us - anchor_utc_us + anchor_mono_us.
[[nodiscard]] constexpr std::int64_t event_time_us(const SampleClock &clock) {
  return clock.anchor_utc_us + (clock.mono_us - clock.anchor_mono_us);
}
} // namespace oslogger
