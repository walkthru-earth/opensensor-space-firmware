// clang-format off
// GENERATED from firmware/common/sensors/modules/pms5003t/module.json by tools/plugin_contract.py.
// Do not edit. Change the manifest and run `pixi run plugin-headers`.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace ossensor::pms5003t {
inline constexpr std::string_view kProcedure = "pms5003t";
enum class Column : std::uint8_t {
  sensor_status,
  pm1_ug_m3,
  pm25_ug_m3,
  pm10_ug_m3,
  ambient_temperature_c,
  relative_humidity_percent,
  pm1_cf1_ug_m3,
  pm25_cf1_ug_m3,
  pm10_cf1_ug_m3,
  particles_gt03_per_01l,
  particles_gt05_per_01l,
  particles_gt10_per_01l,
  particles_gt25_per_01l,
};
inline constexpr std::array<std::string_view, 13> kColumns{
    "sensor_status",
    "pm1_ug_m3",
    "pm25_ug_m3",
    "pm10_ug_m3",
    "ambient_temperature_c",
    "relative_humidity_percent",
    "pm1_cf1_ug_m3",
    "pm25_cf1_ug_m3",
    "pm10_cf1_ug_m3",
    "particles_gt03_per_01l",
    "particles_gt05_per_01l",
    "particles_gt10_per_01l",
    "particles_gt25_per_01l",
};
enum class Segment : std::uint8_t {
  core,
};
inline constexpr std::array<Segment, 13> kColumnSegments{
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
    Segment::core,
};
inline constexpr Column kStatusColumn = Column::sensor_status;
inline constexpr std::int32_t kStatusMissing = 0;
inline constexpr std::int32_t kStatusWarming = 1;
inline constexpr std::int32_t kStatusStale = 2;
inline constexpr std::int32_t kStatusSensorError = 3;
inline constexpr std::int32_t kStatusValid = 4;
inline constexpr std::int32_t kStatusModelMismatch = 5;
inline constexpr std::int32_t kStatusSleeping = 6;
} // namespace ossensor::pms5003t
// clang-format on
