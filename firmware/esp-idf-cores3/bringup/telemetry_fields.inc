// FIELD(name, physical_type, procedure, unit, validity, live_key, decimals).
// live_key is the short LIVE JSON key, or "" for fields that stay out of
// LIVE. decimals is the number of digits after the point when a Float prints,
// chosen from the sensor resolution, and 0 for integer fields. Both are part
// of the digest, so the app keeps one LIVE profile per dictionary SHA-256.
// The Parquet and Iceberg field_id of a column comes from its name, through
// column_ids.h and registry/columns.json of stac-opensensor (decision 0008).
// This table is a new baseline. From it, append new fields only and never
// reorder, remove or rename one.
// The property id of each field comes from telemetry_semantics.inc, board
// neutral, looked up by name (#99).
// Procedure identifiers describe code paths, not instrument serial numbers.
// Float decimals. The PMSA003 reports whole ug/m3, so 0, and so does the
// AXP2101 for percent. BMI270 accel steps about 1/4096 g at 8 g, 3 is enough.
// Gyro steps about 0.061 deg/s at 2000 deg/s, 2 is enough. The IMU die
// temperature is not ambient air, so 1.
// pm1_ug_m3, pm25_ug_m3 and pm10_ug_m3 are the main sensor on every board.
// boot_id is the first 64 bits of the random boot id in the footer, as a
// signed number. A top bit that is set gives a negative number.
// Optional owner-provisioned H3 cell. location_source says where it came from
// and geometry is a native Parquet GEOMETRY 2D WKB Point at the cell centre,
// never the raw fix. All three are null when there is no location.
FIELD(event_time_utc_us, Int64, clock, "us_since_unix_epoch", clock_anchored, "utc", 0)
FIELD(boot_id, Int64, identity, "1", always, "", 0)
FIELD(sequence, Int32, logger, "count", always, "seq", 0)
FIELD(time_source, Int32, clock, "uint8_code", always, "", 0)
FIELD(h3_cell_id, Int64, h3_grid, "h3_index", location_present, "", 0)
FIELD(location_source, Int32, h3_grid, "uint8_code", location_present, "", 0)
FIELD(geometry, ByteArray, h3_grid_center, "wkb_point_crs84", location_present, "", 0)
FIELD(sensor_status, Int32, pmsa003, "uint8_code", always, "st", 0)
FIELD(pm1_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "pm1", 0)
FIELD(pm25_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "pm25", 0)
FIELD(pm10_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "pm10", 0)
FIELD(pm1_cf1_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "c1", 0)
FIELD(pm25_cf1_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "c25", 0)
FIELD(pm10_cf1_ug_m3, Float, pmsa003, "ug/m3", pms_valid, "c10", 0)
FIELD(particles_gt03_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n03", 0)
FIELD(particles_gt05_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n05", 0)
FIELD(particles_gt10_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n1", 0)
FIELD(particles_gt25_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n25", 0)
FIELD(particles_gt50_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n5", 0)
FIELD(particles_gt100_per_01l, Int32, pmsa003, "count/0.1L", pms_valid, "n10", 0)
FIELD(accel_x_g, Float, m5_imu, "g", accel_fresh_finite, "", 3)
FIELD(accel_y_g, Float, m5_imu, "g", accel_fresh_finite, "", 3)
FIELD(accel_z_g, Float, m5_imu, "g", accel_fresh_finite, "", 3)
FIELD(gyro_x_dps, Float, m5_imu, "deg/s", gyro_fresh_finite, "", 2)
FIELD(gyro_y_dps, Float, m5_imu, "deg/s", gyro_fresh_finite, "", 2)
FIELD(gyro_z_dps, Float, m5_imu, "deg/s", gyro_fresh_finite, "", 2)
FIELD(mag_x_raw, Int32, m5_imu_aux, "raw_count", mag_fresh, "", 0)
FIELD(mag_y_raw, Int32, m5_imu_aux, "raw_count", mag_fresh, "", 0)
FIELD(mag_z_raw, Int32, m5_imu_aux, "raw_count", mag_fresh, "", 0)
FIELD(imu_temperature_c, Float, m5_imu, "degC", imu_temperature_read_finite, "imu_t", 1)
FIELD(light_ch0_raw, Int32, ltr553, "raw_count", light_valid, "als", 0)
FIELD(light_ch1_raw, Int32, ltr553, "raw_count", light_valid, "", 0)
FIELD(proximity_raw, Int32, ltr553, "raw_count", proximity_valid, "", 0)
FIELD(light_status, Int32, ltr553, "uint8_code", always, "lst", 0)
FIELD(vbus_mv, Int32, m5_power, "mV", api_report_unqualified, "vbus", 0)
FIELD(battery_mv, Int32, m5_power, "mV", api_report_unqualified, "bat", 0)
FIELD(battery_percent, Float, m5_power, "%", battery_range_0_100, "pct", 0)
FIELD(charging_status, Int32, m5_power, "uint8_code", api_report_unqualified, "chg", 0)
