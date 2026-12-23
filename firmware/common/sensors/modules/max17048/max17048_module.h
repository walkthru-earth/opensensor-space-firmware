// clang-format off
// GENERATED from firmware/common/sensors/modules/max17048/module.json by tools/plugin_contract.py.
// Do not edit. Change the manifest and run `pixi run plugin-headers`.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace ossensor::max17048 {
inline constexpr std::string_view kProcedure = "max17048";
enum class [[nodiscard]] InitError : std::uint8_t { bus_unavailable };
enum class Column : std::uint8_t {
  battery_mv,
  battery_percent,
  battery_charge_rate_percent_per_h,
};
inline constexpr std::array<std::string_view, 3> kColumns{
    "battery_mv",
    "battery_percent",
    "battery_charge_rate_percent_per_h",
};
enum class Segment : std::uint8_t {
  core,
};
inline constexpr std::array<Segment, 3> kColumnSegments{
    Segment::core,
    Segment::core,
    Segment::core,
};
} // namespace ossensor::max17048
// clang-format on
