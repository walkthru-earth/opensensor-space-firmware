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
// Float decimals. The PMS5003T reports whole ug/m3, so 0, and temperature and
// humidity in steps of 0.1, so 1. MAX17048 state of charge steps about 1/256
// percent and a whole percent is enough in LIVE. The file keeps every digit.
// Charge rate steps 0.208 percent per hour, 1 is enough.
// PMS5003T has FOUR count bins; bytes 24/26 carry temperature and humidity.
// pm1_ug_m3, pm25_ug_m3 and pm10_ug_m3 are the main sensor on every board.
// Here that is the PMS5003T, and these names are null without one. A SEN63C or
// SPS30 on the gauge I2C bus (#292) writes only its own sen6x_ and sps30_
// names. co2_ppm has no prefix, since only a SEN63C measures it. SEN63C number
// concentrations and every SPS30 column but the status and PM2.5 stay out of
// LIVE. An absent sensor writes its status 0 and nulls.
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
FIELD(sensor_status, Int32, pms5003t, "uint8_code", always, "st", 0)
FIELD(pm1_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "pm1", 0)
FIELD(pm25_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "pm25", 0)
FIELD(pm10_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "pm10", 0)
FIELD(ambient_temperature_c, Float, pms5003t, "degC", pms_valid, "t", 1)
FIELD(relative_humidity_percent, Float, pms5003t, "%", pms_valid_range_0_100, "rh", 1)
FIELD(pm1_cf1_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "c1", 0)
FIELD(pm25_cf1_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "c25", 0)
FIELD(pm10_cf1_ug_m3, Float, pms5003t, "ug/m3", pms_valid, "c10", 0)
FIELD(particles_gt03_per_01l, Int32, pms5003t, "count/0.1L", pms_valid, "n03", 0)
FIELD(particles_gt05_per_01l, Int32, pms5003t, "count/0.1L", pms_valid, "n05", 0)
FIELD(particles_gt10_per_01l, Int32, pms5003t, "count/0.1L", pms_valid, "n1", 0)
FIELD(particles_gt25_per_01l, Int32, pms5003t, "count/0.1L", pms_valid, "n25", 0)
FIELD(battery_mv, Int32, max17048, "mV", battery_installed_vcell_read_ok, "bat", 0)
FIELD(battery_percent, Float, max17048, "%", battery_installed_soc_read_ok_uncapped, "pct", 0)
FIELD(battery_charge_rate_percent_per_h, Float, max17048, "%/h", battery_installed_crate_read_ok, "", 1)
FIELD(battery_health_state, Int32, battery_health, "uint8_code", battery_installed, "bstate", 0)
FIELD(sen6x_status, Int32, sen63c, "uint8_code", always, "sen", 0)
FIELD(sen6x_pm1_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "m1", 1)
FIELD(sen6x_pm25_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "m25", 1)
FIELD(sen6x_pm10_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "m10", 1)
FIELD(sen6x_flags, Int32, sen63c, "bitmask", sen6x_present, "", 0)
FIELD(sen6x_pm4_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "m4", 1)
FIELD(sen6x_temperature_c, Float, sen63c, "degC", sen6x_present, "", 1)
FIELD(sen6x_humidity_percent, Float, sen63c, "%", sen6x_present, "", 1)
FIELD(co2_ppm, Int32, sen63c, "ppm", sen6x_valid, "co2", 0)
FIELD(sen6x_nc05_per_cm3, Float, sen63c, "count/cm3", sen6x_valid, "", 1)
FIELD(sen6x_nc1_per_cm3, Float, sen63c, "count/cm3", sen6x_valid, "", 1)
FIELD(sen6x_nc25_per_cm3, Float, sen63c, "count/cm3", sen6x_valid, "", 1)
FIELD(sen6x_nc4_per_cm3, Float, sen63c, "count/cm3", sen6x_valid, "", 1)
FIELD(sen6x_nc10_per_cm3, Float, sen63c, "count/cm3", sen6x_valid, "", 1)
FIELD(sps30_status, Int32, sps30, "uint8_code", always, "sps", 0)
FIELD(sps30_flags, Int32, sps30, "bitmask", sps30_present, "", 0)
FIELD(sps30_pm1_ug_m3, Float, sps30, "ug/m3", sps30_valid, "", 1)
FIELD(sps30_pm25_ug_m3, Float, sps30, "ug/m3", sps30_valid, "s25", 1)
FIELD(sps30_pm4_ug_m3, Float, sps30, "ug/m3", sps30_valid, "", 1)
FIELD(sps30_pm10_ug_m3, Float, sps30, "ug/m3", sps30_valid, "", 1)
FIELD(sps30_nc05_per_cm3, Float, sps30, "count/cm3", sps30_valid, "", 1)
FIELD(sps30_nc1_per_cm3, Float, sps30, "count/cm3", sps30_valid, "", 1)
FIELD(sps30_nc25_per_cm3, Float, sps30, "count/cm3", sps30_valid, "", 1)
FIELD(sps30_nc4_per_cm3, Float, sps30, "count/cm3", sps30_valid, "", 1)
FIELD(sps30_nc10_per_cm3, Float, sps30, "count/cm3", sps30_valid, "", 1)
FIELD(sps30_typical_particle_size_um, Float, sps30, "um", sps30_valid, "", 2)
