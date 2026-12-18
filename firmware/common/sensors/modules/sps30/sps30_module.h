// clang-format off
// GENERATED from firmware/common/sensors/modules/sps30/module.json by tools/plugin_contract.py.
// Do not edit. Change the manifest and run `pixi run plugin-headers`.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace ossensor::sps30 {
inline constexpr std::string_view kProcedure = "sps30";
enum class [[nodiscard]] InitError : std::uint8_t { bus_unavailable, absent };
enum class Column : std::uint8_t {
  sps30_status,
  sps30_device_status,
  sps30_pm1_mass_ug_m3,
  sps30_pm25_mass_ug_m3,
  sps30_pm4_mass_ug_m3,
  sps30_pm10_mass_ug_m3,
  sps30_nc05_per_cm3,
  sps30_nc1_per_cm3,
  sps30_nc25_per_cm3,
  sps30_nc4_per_cm3,
  sps30_nc10_per_cm3,
  sps30_typical_particle_size_um,
};
inline constexpr std::array<std::string_view, 12> kColumns{
    "sps30_status",
    "sps30_device_status",
    "sps30_pm1_mass_ug_m3",
    "sps30_pm25_mass_ug_m3",
    "sps30_pm4_mass_ug_m3",
    "sps30_pm10_mass_ug_m3",
    "sps30_nc05_per_cm3",
    "sps30_nc1_per_cm3",
    "sps30_nc25_per_cm3",
    "sps30_nc4_per_cm3",
    "sps30_nc10_per_cm3",
    "sps30_typical_particle_size_um",
};
enum class Segment : std::uint8_t {
  core,
};
inline constexpr std::array<Segment, 12> kColumnSegments{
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
inline constexpr Column kStatusColumn = Column::sps30_status;
inline constexpr std::int32_t kStatusMissing = 0;
inline constexpr std::int32_t kStatusWarming = 1;
inline constexpr std::int32_t kStatusStale = 2;
inline constexpr std::int32_t kStatusSensorError = 3;
inline constexpr std::int32_t kStatusValid = 4;
} // namespace ossensor::sps30
// clang-format on
