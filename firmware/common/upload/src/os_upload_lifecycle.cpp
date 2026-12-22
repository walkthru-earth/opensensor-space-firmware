#include "os_upload_lifecycle.h"

#include "os_upload_policy.h"

#include <algorithm>
#include <limits>

namespace opensensor::upload {

bool Lifecycle::update(const Settings &settings) {
  if (settings == settings_)
    return false;
  if (settings.generation != settings_.generation ||
      settings.reloads != settings_.reloads) {
    // A new commit, a forget or the stored target checked again. An error of
    // the old target no longer holds, as in Engine::reload(). A running
    // engine clears its own on the next turn, or turn() does at the end.
    failures_ = 0;
    if (phase_ != Phase::Running) {
      status_.err = ErrClass::None;
      status_.code.clear();
    }
  }
  settings_ = settings;
  if (!upload_wanted())
    failures_ = 0;
  return phase_ == Phase::Running;
}

Lifecycle::Action Lifecycle::next(std::uint64_t mono_ms) {
  switch (phase_) {
  case Phase::Running:
    return Action::None;
  case Phase::Ended:
    return Action::Reap;
  case Phase::Idle:
    break;
  }
  const bool held = failures_ > 0 && mono_ms < retry_at_ms_;
  if (!test_pending_ && (!upload_wanted() || held))
    return Action::None;
  phase_ = Phase::Running;
  return Action::Start;
}

void Lifecycle::start_failed(std::uint64_t mono_ms, std::int64_t utc_s) {
  phase_ = Phase::Idle;
  if (test_pending_) {
    test_pending_ = test_active_ = false;
    status_.test = TestStatus{.state = TestState::Done,
                              .result = TestResult::Failed,
                              .err = ErrClass::Io,
                              .at = utc_s};
    lost_test_ = status_.test;
  }
  if (!upload_wanted())
    return;
  if (failures_ < std::numeric_limits<std::uint32_t>::max())
    ++failures_;
  retry_at_ms_ = mono_ms + backoff_ms(failures_);
  // Without a trusted clock the time of the error before it stays.
  if (utc_s != 0)
    status_.last_err = start_err_ = utc_s;
}

void Lifecycle::reaped() {
  if (phase_ == Phase::Ended)
    phase_ = Phase::Idle;
}

bool Lifecycle::request_test() {
  if (test_active_)
    return false;
  test_pending_ = test_active_ = true;
  return true;
}

void Lifecycle::request_retry() {
  retry_ = true;
  failures_ = 0;
}

Lifecycle::Turn Lifecycle::turn() {
  // The task runs, so its start worked.
  failures_ = 0;
  if (!wanted()) {
    phase_ = Phase::Ended;
    status_.state = State::Off;
    if (turn_generation_ != settings_.generation ||
        turn_reloads_ != settings_.reloads) {
      // The engine takes no more step to see the new commit or the forget.
      status_.err = ErrClass::None;
      status_.code.clear();
    }
    return {};
  }
  turn_generation_ = settings_.generation;
  turn_reloads_ = settings_.reloads;
  const Turn out{.run = true, .retry = retry_, .test = test_pending_};
  turn_test_ = test_pending_;
  retry_ = test_pending_ = false;
  return out;
}

void Lifecycle::publish(const Status &status) {
  if (turn_test_)
    lost_test_.reset();
  if (status.last_err != engine_err_)
    start_err_ = 0;
  engine_err_ = status.last_err;
  status_ = status;
  if (lost_test_)
    status_.test = *lost_test_;
  if (start_err_ != 0)
    status_.last_err = start_err_;
  // A test asked for after this turn began still waits.
  if (!test_pending_)
    test_active_ = false;
}

bool Lifecycle::wanted() const { return upload_wanted() || test_pending_; }

Status Lifecycle::snapshot(std::uint64_t mono_ms) const {
  Status out = status_;
  if (test_active_)
    out.test = TestStatus{.state = TestState::Running};
  // The stored state is off whenever no task runs, see turn().
  if (phase_ == Phase::Running || !settings_.on)
    return out;
  switch (settings_.target) {
  case TargetState::None:
    out.state = State::NoTarget;
    return out;
  case TargetState::Damaged:
    out.state = State::Stopped;
    out.err = ErrClass::Config;
    return out;
  case TargetState::Ready:
    break;
  }
  // The worker starts the task on its next pass.
  if (failures_ == 0)
    return out;
  const std::uint64_t left =
      retry_at_ms_ > mono_ms ? retry_at_ms_ - mono_ms : 0;
  out.state = State::Backoff;
  out.err = ErrClass::Io;
  out.code.clear();
  out.retry_s = static_cast<std::uint32_t>(
      std::min<std::uint64_t>((left + 999) / 1000, kBackoffMaxMs / 1000));
  return out;
}

} // namespace opensensor::upload
