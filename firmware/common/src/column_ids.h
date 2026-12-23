// clang-format off
// GENERATED from tools/stac_opensensor/registry/columns.json by tools/plugin_contract.py.
// Do not edit. Pin a newer stac-opensensor commit and run `pixi run plugin-headers`.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

// The Parquet field ids of all boards (decision 0008). Every board takes the
// id of a column from here, so one id is one column in every file.
namespace opensensor::columns {
struct ColumnId {
  std::string_view name;
  std::int32_t id;
};
inline constexpr std::array<ColumnId, 70> kColumnIds{{
    {"event_time_utc_us", 1},
    {"boot_id", 2},
    {"sequence", 3},
    {"time_source", 4},
    {"h3_cell_id", 5},
    {"location_source", 6},
    {"geometry", 7},
    {"sensor_status", 8},
    {"pm1_ug_m3", 9},
    {"pm25_ug_m3", 10},
    {"pm10_ug_m3", 11},
    {"sensor_flags", 12},
    {"pm4_ug_m3", 13},
    {"ambient_temperature_c", 14},
    {"relative_humidity_percent", 15},
    {"co2_ppm", 16},
    {"pm1_cf1_ug_m3", 17},
    {"pm25_cf1_ug_m3", 18},
    {"pm10_cf1_ug_m3", 19},
    {"particles_gt03_per_01l", 20},
    {"particles_gt05_per_01l", 21},
    {"particles_gt10_per_01l", 22},
    {"particles_gt25_per_01l", 23},
    {"particles_gt50_per_01l", 24},
    {"particles_gt100_per_01l", 25},
    {"accel_x_g", 26},
    {"accel_y_g", 27},
    {"accel_z_g", 28},
    {"gyro_x_dps", 29},
    {"gyro_y_dps", 30},
    {"gyro_z_dps", 31},
    {"mag_x_raw", 32},
    {"mag_y_raw", 33},
    {"mag_z_raw", 34},
    {"imu_temperature_c", 35},
    {"light_ch0_raw", 36},
    {"light_ch1_raw", 37},
    {"proximity_raw", 38},
    {"light_status", 39},
    {"vbus_mv", 40},
    {"battery_mv", 41},
    {"battery_percent", 42},
    {"charging_status", 43},
    {"battery_charge_rate_percent_per_h", 44},
    {"battery_health_state", 45},
    {"sen6x_status", 46},
    {"sen6x_flags", 47},
    {"sps30_status", 48},
    {"sps30_flags", 49},
    {"sen6x_pm1_ug_m3", 50},
    {"sen6x_pm25_ug_m3", 51},
    {"sen6x_pm4_ug_m3", 52},
    {"sen6x_pm10_ug_m3", 53},
    {"sps30_pm1_ug_m3", 54},
    {"sps30_pm25_ug_m3", 55},
    {"sps30_pm4_ug_m3", 56},
    {"sps30_pm10_ug_m3", 57},
    {"sen6x_temperature_c", 58},
    {"sen6x_humidity_percent", 59},
    {"sen6x_nc05_per_cm3", 60},
    {"sen6x_nc1_per_cm3", 61},
    {"sen6x_nc25_per_cm3", 62},
    {"sen6x_nc4_per_cm3", 63},
    {"sen6x_nc10_per_cm3", 64},
    {"sps30_nc05_per_cm3", 65},
    {"sps30_nc1_per_cm3", 66},
    {"sps30_nc25_per_cm3", 67},
    {"sps30_nc4_per_cm3", 68},
    {"sps30_nc10_per_cm3", 69},
    {"sps30_typical_particle_size_um", 70},
}};

// Not constexpr, so a call in field_id() stops the build with this name.
std::int32_t column_is_not_in_registry_columns_json();

// The id of a column. A name that is not in the list does not compile.
consteval std::int32_t field_id(std::string_view name) {
  for (const auto &column : kColumnIds)
    if (column.name == name)
      return column.id;
  return column_is_not_in_registry_columns_json();
}
} // namespace opensensor::columns
// clang-format on
