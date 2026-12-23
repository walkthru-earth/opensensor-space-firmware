#pragma once

#include "os_logger_emergency_close.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <os_battery_health.h>

// Pure power-state bookkeeping for the logger runtime. No IO, no clocks.
namespace oslogger::power {

struct Change {
  bool changed = false;  // first report or a different state
  bool finalize = false; // close the open file once for this critical entry
  bool resume = false;   // a recovery ended the pause that finalize started
};

// Tracks reported battery states. A critical entry asks for one finalize,
// so one discharge closes the open file once, and pauses recording (#167).
// Only a real recovery re-arms it and resumes, Ok (the cell rose past the
// low threshold plus hysteresis) or external power. A rebound to Low, an
// Unknown read or a Settling gauge does not, so a cell hovering near the
// critical threshold cannot cut many tiny files or flip recording on and
// off. Settling also covers a gauge reset seen while running, so a recovery
// in that window re-arms only once settling ends and Ok is reported.
class Tracker {
public:
  static bool rearms(opensensor::battery::State state) {
    using opensensor::battery::State;
    return state == State::Ok || state == State::ExternalPowerLikely;
  }

  Change observe(opensensor::battery::State state) {
    using opensensor::battery::State;
    Change change;
    change.changed = !seen_ || state != last_;
    if (state == State::Critical) {
      change.finalize = armed_;
      armed_ = false;
    } else if (rearms(state)) {
      change.resume = !armed_;
      armed_ = true;
    }
    seen_ = true;
    last_ = state;
    return change;
  }
  opensensor::battery::State last() const { return last_; }
  // True from a critical entry until Ok or external power. No row is stored
  // meanwhile, the board keeps sampling, showing and reporting.
  [[nodiscard]] bool paused() const { return !armed_; }

private:
  opensensor::battery::State last_ = opensensor::battery::State::Unknown;
  bool seen_ = false;
  bool armed_ = true;
};

// The worker side of a pause. The critical close runs at the top of a worker
// pass, so a row the worker took from its queue after that close opens a new
// file. Once per pause, when the queue is empty and no close is running, a
// worker still holding rows or an open file asks for one more close, so a
// pause never leaves a file open. `generation` counts pauses from 1 and the
// main loop moves it at each finalize.
class PauseSweep {
public:
  [[nodiscard]] bool due(std::uint32_t generation, bool paused, bool has_data,
                         bool queue_empty, bool close_busy) {
    if (!paused || !has_data || !queue_empty || close_busy ||
        generation == swept_)
      return false;
    swept_ = generation;
    return true;
  }

private:
  std::uint32_t swept_ = 0;
};

// The main loop side of report_battery(). A critical entry raises the
// storage worker's close intent and then wakes the worker. It never touches
// the card and there is no queue to fill.
template <class Wake>
Change report(Tracker &tracker, EmergencyClose &close,
              opensensor::battery::State state, Wake &&wake) {
  const Change change = tracker.observe(state);
  if (change.finalize) {
    close.request();
    wake();
  }
  return change;
}

// `POWER STATE state=<name> mv=<n>`, then ` gauge=<text>` when the board has a
// fuel gauge and passes its mode, then ` action=finalize` when a finalize was
// requested, which also pauses recording, and ` action=resume`
// when a recovery ended that pause (#167). A negative mV prints as
// `mv=null`. Returns the length without the NUL, or zero when `capacity` is
// too small.
inline std::size_t format_line(char *out, std::size_t capacity,
                               opensensor::battery::State state,
                               std::int32_t mv, const char *gauge,
                               const Change &change) {
  if (!out || capacity == 0)
    return 0;
  const char *action = change.finalize ? " action=finalize"
                       : change.resume ? " action=resume"
                                       : "";
  const char *name = opensensor::battery::state_name(state);
  char volts[16] = "null";
  if (mv >= 0)
    std::snprintf(volts, sizeof(volts), "%ld", static_cast<long>(mv));
  const int written =
      std::snprintf(out, capacity, "POWER STATE state=%s mv=%s%s%s%s", name,
                    volts, gauge ? " gauge=" : "", gauge ? gauge : "", action);
  if (written < 0 || static_cast<std::size_t>(written) >= capacity) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(written);
}

} // namespace oslogger::power
