// Host test for the shared Plantower warm-up rule measured from wake (#39).
// It drives pms_status.h from walkthru-earth/embedded-sensor-codecs the way
// both PMS boards do, one accepted frame at a time, and checks the row status
// a board writes. The board paths themselves (CoreS3 pms_status_of, Waveshare
// take_frame and indicator_state) are checked in telemetry-contract-test and
// waveshare-contract-test. No UART, power rail or sensor is involved.

#include <embedded_sensor_codecs/pms_status.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
namespace plantower = embedded_sensor_codecs::plantower;
using plantower::Reading;
using plantower::wake_after_frame;

// The numbers the OpenSensor PMS boards pass.
constexpr std::int64_t kWarmupUs = 30000000;
constexpr std::uint32_t kStaleAfterMs = 5000;
constexpr std::uint32_t kRewakeAfterMs = kStaleAfterMs;
constexpr std::int64_t kSecond = 1000000;

// The first frame since boot keeps the boot wake, whatever the delay.
static_assert(wake_after_frame(0, false, 0, 2 * kSecond, kRewakeAfterMs) == 0);
static_assert(wake_after_frame(0, false, 0, 3600 * kSecond, kRewakeAfterMs) ==
              0);
// A gap up to the limit is no new wake. frame_age_ms floors to whole ms, so
// 5000.999 ms is still 5000 ms, the same edge as the stale check.
static_assert(wake_after_frame(0, true, 10 * kSecond, 15 * kSecond + 999,
                               kRewakeAfterMs) == 0);
// Exactly 5001 ms ends the silence and the frame is a wake.
static_assert(wake_after_frame(0, true, 10 * kSecond, 15 * kSecond + 1000,
                               kRewakeAfterMs) == 15 * kSecond + 1000);
// A frame stamped at or before the previous one is no gap.
static_assert(wake_after_frame(7, true, 20 * kSecond, 20 * kSecond,
                               kRewakeAfterMs) == 7);
static_assert(wake_after_frame(7, true, 20 * kSecond, 10 * kSecond,
                               kRewakeAfterMs) == 7);
// The stamp never moves back, even after a gap.
static_assert(wake_after_frame(90 * kSecond, true, 10 * kSecond, 60 * kSecond,
                               kRewakeAfterMs) == 90 * kSecond);
// Zero stamps. A frame at 0 after a frame at 0 is no gap, and a wake at 0
// moves to a frame well after a previous frame at 0.
static_assert(wake_after_frame(0, true, 0, 0, kRewakeAfterMs) == 0);
static_assert(wake_after_frame(0, true, 0, 6 * kSecond, kRewakeAfterMs) ==
              6 * kSecond);
// Monotonic extremes. esp_timer is a signed 64 bit microsecond count that
// does not wrap in service. A silence longer than 2^32 ms saturates the age
// and still counts as a gap, and the window stays exact near the top.
constexpr auto kTop = std::numeric_limits<std::int64_t>::max();
static_assert(wake_after_frame(0, true, 0, kTop, kRewakeAfterMs) == kTop);
static_assert(plantower::warming(kTop, kTop, kWarmupUs));
static_assert(plantower::warming(kTop - 1, kTop - kWarmupUs, kWarmupUs));
static_assert(!plantower::warming(kTop, kTop - kWarmupUs, kWarmupUs));
// A wake stamped after the row time is warming, never valid.
static_assert(plantower::warming(0, 1, kWarmupUs));
// The clock check comes first, so a clock far below the wake never reaches
// the subtraction, which would overflow. Constant evaluation refuses
// overflow, so this fails to build without the check.
static_assert(plantower::warming(std::numeric_limits<std::int64_t>::min(), 1,
                                 kWarmupUs));

// The PMS state a board keeps, fed the way poll_pms and poll_board feed it.
struct Board {
  bool present = false;
  std::int64_t received_us = 0;
  std::int64_t wake_us = 0; // boot
  std::uint8_t sensor_error = 0;

  void frame(std::int64_t at_us) {
    wake_us =
        wake_after_frame(wake_us, present, received_us, at_us, kRewakeAfterMs);
    present = true;
    received_us = at_us;
  }
  // Frames each second from `from_us` up to and including `to_us`.
  void frames(std::int64_t from_us, std::int64_t to_us) {
    for (auto at = from_us; at <= to_us; at += kSecond)
      frame(at);
  }
  [[nodiscard]] Reading status(std::int64_t now_us) const {
    return plantower::classify(
        {.present = present,
         .warming = plantower::warming(now_us, wake_us, kWarmupUs),
         .age_ms = plantower::frame_age_ms(now_us, received_us),
         .sensor_error = sensor_error},
        kStaleAfterMs);
  }
};

// Rows at boot are what the uptime gate gave. Warming below 30 s, valid from
// exactly 30 s.
void boot_rows_unchanged() {
  Board board;
  assert(board.status(10 * kSecond) == Reading::Missing);
  board.frames(kSecond, 60 * kSecond);
  assert(board.wake_us == 0);
  assert(board.status(29 * kSecond) == Reading::Warming);
  assert(board.status(kWarmupUs - 1) == Reading::Warming);
  assert(board.status(kWarmupUs) == Reading::Valid);
  assert(board.status(60 * kSecond) == Reading::Valid);
}

// A sensor heard first well after boot still counts from boot, so the boot
// rows of a slow UART start do not move.
void late_first_frame_keeps_boot_wake() {
  Board board;
  board.frames(40 * kSecond, 45 * kSecond);
  assert(board.wake_us == 0);
  assert(board.status(45 * kSecond) == Reading::Valid);
}

// The sensor loses its own power at 60 s while the ESP32 keeps running and
// sends again at 70.5 s. Rows go stale, then warming for 30 s from the first
// frame after the silence, then valid.
void silence_restarts_warmup() {
  Board board;
  board.frames(kSecond, 60 * kSecond);
  assert(board.status(65 * kSecond) == Reading::Valid);
  assert(board.status(65 * kSecond + 1000) == Reading::Stale);
  assert(board.status(70 * kSecond) == Reading::Stale);
  constexpr std::int64_t back = 70 * kSecond + 500000;
  board.frames(back, 130 * kSecond + 500000);
  assert(board.wake_us == back);
  // Fresh frames, but warming for the whole window after the new wake.
  assert(board.status(back) == Reading::Warming);
  assert(board.status(80 * kSecond) == Reading::Warming);
  assert(board.status(back + kWarmupUs - 1) == Reading::Warming);
  // Exactly 30 s after the wake the row is valid again.
  assert(board.status(back + kWarmupUs) == Reading::Valid);
  assert(board.status(130 * kSecond) == Reading::Valid);
  // Warming outranks the sensor error byte, as at boot.
  board.sensor_error = 3;
  assert(board.status(back + kWarmupUs - 1) == Reading::Warming);
  assert(board.status(back + kWarmupUs) == Reading::SensorError);
}

// A gap of 5000 ms or less, after flooring, does not restart warm-up.
void short_gap_keeps_wake() {
  Board board;
  board.frames(kSecond, 40 * kSecond);
  board.frame(45 * kSecond); // 5000 ms after the last frame, the stale edge
  assert(board.wake_us == 0);
  assert(board.status(45 * kSecond) == Reading::Valid);
  board.frame(50 * kSecond + 999); // 5000.999 ms, floors to 5000 ms
  assert(board.wake_us == 0);
  board.frame(55 * kSecond + 1000); // 5000.001 ms floors to 5000 ms as well
  assert(board.wake_us == 0);
  board.frame(60 * kSecond + 2000); // 5001 ms, a new wake
  assert(board.wake_us == 60 * kSecond + 2000);
  assert(board.status(62 * kSecond) == Reading::Warming);
}

// Two silences in a row each restart the window from their own first frame.
void repeated_silences() {
  Board board;
  board.frames(kSecond, 40 * kSecond);
  board.frames(50 * kSecond, 60 * kSecond);
  assert(board.wake_us == 50 * kSecond);
  board.frames(70 * kSecond, 75 * kSecond);
  assert(board.wake_us == 70 * kSecond);
  assert(board.status(75 * kSecond) == Reading::Warming);
  board.frames(76 * kSecond, 100 * kSecond);
  assert(board.status(100 * kSecond) == Reading::Valid);
}
} // namespace

int main() {
  boot_rows_unchanged();
  late_first_frame_keeps_boot_wake();
  silence_restarts_warmup();
  short_gap_keeps_wake();
  repeated_silences();
  std::puts("PASS pms warm-up rule");
  return 0;
}
