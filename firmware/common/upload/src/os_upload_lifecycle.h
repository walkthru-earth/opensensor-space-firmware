#pragma once

// When the upload task runs (#297). The task holds a 12 KiB internal stack,
// so it exists only while upload is on with a complete target, or for one
// up.test. Pure and without a lock, the device glue (os_upload_task.cpp)
// calls every method inside one critical section.
//
// Two callers. The storage worker is the only one that creates and deletes
// the task, takes the settings and takes up.test and up.retry. The upload
// task asks for its next turn and publishes its status. The task never ends
// inside a turn, so a PUT in flight, its ledger record and a worker job
// always finish first. It ends when turn() says so, and turn() and update()
// see the same state, so a change that races the end is never lost. The
// worker reaps the ended task and starts a new one on a later pass.

#include "os_upload_status.h"

#include <cstdint>

namespace opensensor::upload {

// What the stored target is worth, conf::Config::target_state().
enum class TargetState : std::uint8_t { None, Damaged, Ready };

// The settings the lifecycle follows, from the config side.
struct Settings {
  // up.on.
  bool on = false;
  TargetState target = TargetState::None;
  // TargetSource::generation() and reloads().
  std::uint32_t generation = 0;
  std::uint32_t reloads = 0;

  bool operator==(const Settings &) const = default;
};

class Lifecycle {
public:
  // What the storage worker does next.
  enum class [[nodiscard]] Action : std::uint8_t {
    None,
    // Create the task. Then call start_failed() if that did not work.
    Start,
    // The task ended. Delete it, then call reaped().
    Reap,
  };
  // What the upload task does next.
  struct Turn {
    // False ends the task. It may not touch anything shared after this.
    bool run = false;
    bool retry = false;
    bool test = false;
  };

  // ---- Storage worker ----

  // Takes the settings. True when they changed and a running task should
  // look at once.
  [[nodiscard]] bool update(const Settings &settings);
  // Start counts as running from here on, so the new task may take its first
  // turn before the create call returns.
  Action next(std::uint64_t mono_ms);
  // The task did not start for want of memory. A pending test fails with io,
  // and upload backs off with io from 30 s, doubling to 1 h. `utc_s` is 0
  // without a trusted clock.
  void start_failed(std::uint64_t mono_ms, std::int64_t utc_s);
  void reaped();
  // up.test. False while one is pending or runs.
  [[nodiscard]] bool request_test();
  // up.retry. Clears a start backoff, and a stop or backoff of the engine on
  // the next turn, also one of a later start.
  void request_retry();

  // ---- Upload task ----

  [[nodiscard]] Turn turn();
  // The engine status after a turn.
  void publish(const Status &status);
  // False when the next turn would end the task, so it must not sleep first.
  [[nodiscard]] bool wanted() const;

  // ---- Any task ----

  // The page 11 status. Without a task it is the last engine status with the
  // state the settings give.
  [[nodiscard]] Status snapshot(std::uint64_t mono_ms) const;
  // True from Start until the task ended.
  [[nodiscard]] bool running() const { return phase_ == Phase::Running; }
  // Failed starts in a row.
  [[nodiscard]] std::uint32_t failures() const { return failures_; }

private:
  enum class Phase : std::uint8_t { Idle, Running, Ended };

  [[nodiscard]] bool upload_wanted() const {
    return settings_.on && settings_.target == TargetState::Ready;
  }

  Phase phase_ = Phase::Idle;
  Settings settings_{};
  Status status_{};
  bool retry_ = false;
  // A test waits for a turn, and a test waits or runs.
  bool test_pending_ = false;
  bool test_active_ = false;
  std::uint32_t failures_ = 0;
  std::uint64_t retry_at_ms_ = 0;
};

} // namespace opensensor::upload
