#pragma once

// The columns and the clock that the shared logger writes in every row, for
// the four board contract fixtures (decision 0008). It goes through the code
// collect() uses, runtime_columns, select_location, apply_cell, BootId and
// SampleClock, on the field table of the board. Include after the board
// telemetry_contract.h.

#include "footer_fixture.h"

#include <os_gnss.h>
#include <os_logger_boot_id.h>
#include <os_logger_columns.h>
#include <os_logger_location.h>
#include <os_logger_sample_clock.h>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace contractrows {
constexpr auto kRuntime =
    oslogger::runtime_columns(telemetry::contract::kFields);
static_assert(kRuntime.has_value(), "a column of the logger is missing");
static_assert(oslogger::field_ids_valid(telemetry::contract::kFields));

// The lookup must refuse a table with a runtime column that is gone, has
// another type or another logical type, and name that column. One of these
// that passed would store a null column in every row with no message.
constexpr bool lookup_refuses() {
  for (const char *name :
       {"event_time_utc_us", "boot_id", "sequence", "time_source", "h3_cell_id",
        "location_source", "geometry"}) {
    const auto refused = [name](auto change) {
      auto fields = std::to_array(telemetry::contract::kFields);
      const auto index = oslogger::find_field(fields, name);
      if (index == fields.size())
        return false;
      change(fields[index]);
      const auto found = oslogger::runtime_columns(fields);
      return !found && std::string_view{found.error()} == name;
    };
    using telemetry::PhysicalType;
    if (!refused([](auto &field) { field.name = "renamed"; }) ||
        !refused([](auto &field) { field.name = nullptr; }) ||
        !refused([](auto &field) { field.type = PhysicalType::Float; }) ||
        !refused([](auto &field) {
          field.type = field.type == PhysicalType::Int32 ? PhysicalType::Int64
                                                         : PhysicalType::Int32;
        }))
      return false;
  }
  // The same bytes without the UTC mark are no timestamp for a reader.
  auto fields = std::to_array(telemetry::contract::kFields);
  fields[oslogger::find_field(fields, "event_time_utc_us")].unit = "us";
  return !oslogger::runtime_columns(fields);
}
static_assert(lookup_refuses());

constexpr bool ids_refuse(std::int32_t id) {
  auto fields = std::to_array(telemetry::contract::kFields);
  fields.back().field_id = id;
  return !oslogger::field_ids_valid(fields);
}
static_assert(ids_refuse(0) && ids_refuse(-1) &&
              ids_refuse(telemetry::contract::kFields[0].field_id));

inline constexpr std::size_t kRows = 90;
inline constexpr std::int64_t kStepUs = 10000000;
inline constexpr std::int64_t kFirstUs = 20000000;
[[nodiscard]] constexpr std::int64_t mono_us(std::size_t row) {
  return kFirstUs + static_cast<std::int64_t>(row) * kStepUs;
}

struct Anchor {
  std::int64_t mono_us;
  std::int64_t utc_ns;
};
// One anchor, then two small corrections of +7000 us and -2500 us. They keep
// the epoch, so all rows stay in one file (corrected mode).
inline constexpr std::array<Anchor, 3> kAnchors{{
    {.mono_us = 15000000, .utc_ns = 1788890000000000000LL},
    {.mono_us = 315000000, .utc_ns = 1788890300007000000LL},
    {.mono_us = 615000000, .utc_ns = 1788890600004500000LL},
}};
[[nodiscard]] constexpr const Anchor &anchor(std::size_t row, bool corrected) {
  return kAnchors[corrected ? row / 30 : 0];
}

using Row = oslogger::LocationSample<oslogger::Row>;

inline void write(Row &row, std::size_t i, bool located, bool corrected) {
  using namespace telemetry::contract;
  if (located)
    row.location = {0x8828308281fffffULL, 8, "US"};
  // The same calls as collect(), with no receiver fix. The real collect() runs
  // in logger-run-test.
  const auto chosen =
      opensensor::gnss::select_location(row.location, std::nullopt, 0);
  oslogger::apply_cell(
      row, chosen.cell, chosen.source,
      {kRuntime->h3_cell_id, kRuntime->location_source, kRuntime->geometry});
  row.counter(kRuntime->boot_id, footerfixture::kBootId.column());
  row.integer(kRuntime->sequence, static_cast<std::int32_t>(i));
  const auto &from = anchor(i, corrected);
  row.clock = oslogger::sample_clock(mono_us(i), 1, from.mono_us, from.utc_ns);
  row.integer(kRuntime->time_source, kClockHost);
  row.counter(kRuntime->event_time_utc_us, oslogger::event_time_us(row.clock));
  // apply_clock of the board contract gives the same two columns.
  Sample same{};
  apply_clock(same, mono_us(i), from.mono_us, from.utc_ns, 1);
  assert(same.data[event_time_utc_us] == row.data[event_time_utc_us] &&
         same.data[time_source] == row.data[time_source]);
}

// The footer `clock`, the anchor of the last row.
template <std::size_t N>
[[nodiscard]] oslogger::footer::Clock clock_of(const Row (&rows)[N]) {
  return {.anchor_utc_us = rows[N - 1].clock.anchor_utc_us,
          .anchor_mono_us = rows[N - 1].clock.anchor_mono_us};
}

// sequence and the flag columns are INT32 in the file. Bit 31 of a uint32
// value survives as the sign, and `x & 0xFFFFFFFF` gives it back.
static_assert(static_cast<std::uint32_t>(
                  static_cast<std::int32_t>(0x80000001U)) == 0x80000001U);

// The boot self test (#40). begin() finds the column by its name, and the check
// passes at the first row where it is valid. A name that is not in the table
// would fail every boot, so no image would ever be marked valid.
inline void check_self_test(const Row &missing, const Row &good) {
  const std::span<const oslogger::Field> fields = telemetry::contract::kFields;
  const auto column =
      oslogger::find_field(fields, telemetry::contract::kSelfTestField);
  assert(column < fields.size());
  assert(fields[column].type == telemetry::PhysicalType::Float);
  assert(!missing.valid[column] && good.valid[column]);
}

// The rules apply_clock must keep for one board. A new anchor never changes a
// row that was already dated, an RTC or network anchor has its own code, and
// without an anchor the time is null.
inline void check_apply_clock() {
  using namespace telemetry::contract;
  Sample earlier{}, corrected{}, network{}, unanchored{};
  apply_clock(earlier, 30000000, 15000000, 1788890000000000000LL, 1);
  apply_clock(corrected, 30000000, 25000000, 1788889000000000000LL, 2);
  assert(earlier.data[event_time_utc_us] == 1788890015000000LL);
  assert(corrected.data[event_time_utc_us] == 1788889005000000LL);
  apply_clock(network, 30000000, 25000000, 1788889000123456000LL, 2,
              kClockNetwork);
  assert(network.data[time_source] == kClockNetwork &&
         network.data[event_time_utc_us] == 1788889005123456LL);
  apply_clock(unanchored, 30000000, 0, 0, 0, kClockNetwork);
  assert(unanchored.valid[time_source] &&
         unanchored.data[time_source] == kClockNone &&
         !unanchored.valid[event_time_utc_us]);
}
} // namespace contractrows
