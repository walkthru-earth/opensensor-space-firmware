// FIELD(name, physical_type, procedure, unit, validity, live_key, decimals).
// Written once from firmware/esp-idf-waveshare-epaper-397/logger/board.json by `pixi run plugin-new-board`.
// Hand kept from then on. The plugin gate compares every row with the
// manifests, and nothing rewrites this file.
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
// Float decimals. The SEN63C reports PM, temperature and humidity with one
// digit after the point.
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
FIELD(sensor_status, Int32, sen63c, "uint8_code", always, "st", 0)
FIELD(pm1_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "pm1", 1)
FIELD(pm25_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "pm25", 1)
FIELD(pm10_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "pm10", 1)
FIELD(sensor_flags, Int32, sen63c, "bitmask", sen6x_present, "", 0)
FIELD(pm4_ug_m3, Float, sen63c, "ug/m3", sen6x_valid, "pm4", 1)
FIELD(ambient_temperature_c, Float, sen63c, "degC", sen6x_present, "t", 1)
FIELD(relative_humidity_percent, Float, sen63c, "%", sen6x_present, "rh", 1)
FIELD(co2_ppm, Int32, sen63c, "ppm", sen6x_valid, "co2", 0)
