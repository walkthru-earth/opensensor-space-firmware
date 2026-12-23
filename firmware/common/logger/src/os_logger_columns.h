#pragma once

// The columns the shared logger writes itself, found by name in the table of
// the board. A name that is missing or has another type would leave a column
// null in every row with no message, so begin() resolves them all once and
// refuses to log without them. Pure, so a host test runs it on every board.

#include "os_logger.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <telemetry_logical.h>

namespace oslogger {
struct RuntimeColumns {
  std::size_t event_time_utc_us = 0;
  std::size_t boot_id = 0;
  std::size_t sequence = 0;
  std::size_t time_source = 0;
  std::size_t h3_cell_id = 0;
  std::size_t location_source = 0;
  std::size_t geometry = 0;
};

// The index of `name`, or fields.size() when the table has no such column.
[[nodiscard]] constexpr std::size_t find_field(std::span<const Field> fields,
                                               std::string_view name) {
  for (std::size_t i = 0; i < fields.size(); ++i)
    if (fields[i].name != nullptr && name == fields[i].name)
      return i;
  return fields.size();
}

// The columns, or the name of the first one that is missing or has another
// type.
[[nodiscard]] constexpr std::expected<RuntimeColumns, const char *>
runtime_columns(std::span<const Field> fields) {
  using telemetry::LogicalType;
  using telemetry::PhysicalType;
  struct Wanted {
    const char *name;
    PhysicalType type;
    LogicalType logical;
    std::size_t RuntimeColumns::*index;
  };
  constexpr std::array<Wanted, 7> kWanted{{
      {"event_time_utc_us", PhysicalType::Int64,
       LogicalType::TimestampMicrosUtc, &RuntimeColumns::event_time_utc_us},
      {"boot_id", PhysicalType::Int64, LogicalType::None,
       &RuntimeColumns::boot_id},
      {"sequence", PhysicalType::Int32, LogicalType::None,
       &RuntimeColumns::sequence},
      {"time_source", PhysicalType::Int32, LogicalType::Uint8,
       &RuntimeColumns::time_source},
      {"h3_cell_id", PhysicalType::Int64, LogicalType::None,
       &RuntimeColumns::h3_cell_id},
      {"location_source", PhysicalType::Int32, LogicalType::Uint8,
       &RuntimeColumns::location_source},
      {"geometry", PhysicalType::ByteArray, LogicalType::Geometry,
       &RuntimeColumns::geometry},
  }};
  RuntimeColumns found;
  for (const auto &wanted : kWanted) {
    const auto index = find_field(fields, wanted.name);
    if (index == fields.size() || fields[index].type != wanted.type ||
        telemetry::logical_for(fields[index].type, fields[index].unit) !=
            wanted.logical)
      return std::unexpected(wanted.name);
    found.*wanted.index = index;
  }
  return found;
}

// Every field id is above 0 and used once (column_ids.h).
[[nodiscard]] constexpr bool field_ids_valid(std::span<const Field> fields) {
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (fields[i].field_id <= 0)
      return false;
    for (std::size_t j = 0; j < i; ++j)
      if (fields[j].field_id == fields[i].field_id)
        return false;
  }
  return true;
}
} // namespace oslogger
