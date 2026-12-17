#include "os_notices.h"

#include <cassert>
#include <cstdio>
#include <string_view>

namespace {
using opensensor::notice::Notice;
using opensensor::notice::Set;

void bits_are_fixed() {
  // The phone reads these bits from STATUS `nt`. They are never reused.
  static_assert(Set{}.with(Notice::SetupNeeded).bits == 1U << 0);
  static_assert(Set{}.with(Notice::StorageStopped).bits == 1U << 1);
  static_assert(Set{}.with(Notice::TimeNeeded).bits == 1U << 2);
  static_assert(Set{}.with(Notice::HoldFull).bits == 1U << 3);
  static_assert(Set{}.with(Notice::FlashFallback).bits == 1U << 4);
  static_assert(Set{}.with(Notice::BatteryLow).bits == 1U << 5);
  static_assert(Set{}.with(Notice::UploadStopped).bits == 1U << 6);
  static_assert(opensensor::notice::kAll.size() == 7);
}

void top_follows_priority() {
  static_assert(!opensensor::notice::top(Set{}).has_value());
  constexpr auto both =
      Set{}.with(Notice::TimeNeeded).with(Notice::SetupNeeded);
  static_assert(*opensensor::notice::top(both) == Notice::SetupNeeded);
  // hold_full only ever rises beside time_needed, so it must outrank it or
  // no screen could show it (final review, 2026-12-15).
  constexpr auto time_and_full =
      Set{}.with(Notice::HoldFull).with(Notice::TimeNeeded);
  static_assert(*opensensor::notice::top(time_and_full) == Notice::HoldFull);
  constexpr auto storage =
      Set{}.with(Notice::TimeNeeded).with(Notice::StorageStopped);
  static_assert(*opensensor::notice::top(storage) == Notice::StorageStopped);
  // A battery stop outranks every other notice, setup included (#167).
  constexpr auto battery = Set{}
                               .with(Notice::SetupNeeded)
                               .with(Notice::StorageStopped)
                               .with(Notice::HoldFull)
                               .with(Notice::TimeNeeded)
                               .with(Notice::FlashFallback)
                               .with(Notice::UploadStopped)
                               .with(Notice::BatteryLow);
  static_assert(*opensensor::notice::top(battery) == Notice::BatteryLow);
  static_assert(opensensor::notice::key(Notice::BatteryLow) == "battery_low");
  // Rows on the internal flash are still saved, so every recording notice
  // outranks it (#216). Only upload_stopped ranks lower.
  for (const auto other : opensensor::notice::kAll) {
    if (other == Notice::FlashFallback || other == Notice::UploadStopped)
      continue;
    assert(*opensensor::notice::top(
               Set{}.with(Notice::FlashFallback).with(other)) == other);
  }
  static_assert(*opensensor::notice::top(Set{}.with(Notice::FlashFallback)) ==
                Notice::FlashFallback);
  // A stopped upload loses no row, every row is on the card, so every other
  // notice outranks it (#144).
  for (const auto other : opensensor::notice::kAll) {
    if (other == Notice::UploadStopped)
      continue;
    assert(*opensensor::notice::top(
               Set{}.with(Notice::UploadStopped).with(other)) == other);
  }
  static_assert(*opensensor::notice::top(Set{}.with(Notice::UploadStopped)) ==
                Notice::UploadStopped);
  static_assert(opensensor::notice::key(Notice::UploadStopped) ==
                "upload_stopped");
  static_assert(opensensor::notice::kAll.back() == Notice::UploadStopped);
}

void raise_is_idempotent() {
  Set set;
  assert(set.empty());
  set.raise(Notice::TimeNeeded);
  set.raise(Notice::TimeNeeded);
  assert(set.bits == 1U << 2);
  assert(set.has(Notice::TimeNeeded));
  assert(!set.has(Notice::SetupNeeded));
  assert(!set.empty());
}

void texts_are_screen_copy() {
  for (const auto notice : opensensor::notice::kAll) {
    const auto text = opensensor::notice::english(notice);
    const auto key = opensensor::notice::key(notice);
    assert(!text.empty() && !key.empty());
    // Screen copy uses no colon, semicolon or em dash (owner style rule).
    assert(text.find(':') == std::string_view::npos);
    assert(text.find(';') == std::string_view::npos);
    assert(text.find("\xE2\x80\x94") == std::string_view::npos);
    // The CoreS3 footer holds 52 characters at text size 1.
    assert(text.size() <= 52);
  }
}
} // namespace

int main() {
  bits_are_fixed();
  top_follows_priority();
  raise_is_idempotent();
  texts_are_screen_copy();
  std::puts("notices ok");
}
