#pragma once

#include "os_logger_cadence.h"

#include <cstddef>
#include <cstdint>

namespace oslogger {
// The UTC slot of a row, its UTC seconds / 900.
constexpr std::int64_t rotation_window(std::int64_t seconds) {
  return seconds / cadence::kRotationSeconds;
}

constexpr bool same_rotation_window(std::int32_t epoch, std::int64_t window,
                                    std::int32_t reference_epoch,
                                    std::int64_t reference_window) {
  return epoch == reference_epoch && window == reference_window;
}

// Row count is a RAM/row-group bound, not a UTC file boundary. An offset
// refresh near a boundary can leave one extra sample in the same window.
constexpr bool finalize_after_group(bool explicit_finalize,
                                    std::size_t row_groups,
                                    std::size_t maximum_row_groups) {
  return explicit_finalize || row_groups >= maximum_row_groups;
}

// Whether a row that did not fit the RAM batch may join it. A batch from
// another window leaves RAM only through a write, tried only while the card
// can take one. A commit can report failure after its rows left RAM, when the
// finalize or the free space read failed, so the answer comes from the batch
// and file left afterwards, never from the commit result alone (#178).
template <typename Commit, typename Fits>
constexpr bool admit_unfitted_row(bool writable, Commit &&commit, Fits &&fits) {
  if (writable)
    static_cast<void>(commit());
  return fits();
}
} // namespace oslogger
