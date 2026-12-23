// CLASS(column, value, name, nodata).
// The classification:classes of each code and boolean column in the board
// template (#85), one row per value, grouped by column in value order. value
// is the enum or bool the code writes, so a renumbered code moves the table
// with it. nodata marks the value that means no reading.
// This file is NOT part of the dict digest, which hashes telemetry_fields.inc
// only. The static_asserts in telemetry_contract.h fail the build when a code
// or boolean column has no classes, when a boolean lacks its 0 or 1 row, when
// a row names an unknown column, and when a status legend or the board's
// clock sources list other pairs.
//
// Sources.
//   time_source rows are exactly kClockSources in telemetry_contract.h, the
//   sources this board writes, named by opensensor::utc::source_name.
//   sensor_status and battery_health_state names are the status legends in
//   telemetry_contract.h. The modules in sensor_modules.h write them through
//   generated status constants equal to the enums named here.
//   sen6x_status and sps30_status names are kSensirionStatusLegend, written
//   by the sen63c and sps30 modules.
//   location_source names are telemetry::LocationSource, the stac-opensensor
//   profile codes the shared logger writes in apply_cell.
// No classes.
//   sen6x_flags and sps30_flags are the raw registers.
//   kClasslessColumns in telemetry_contract.h lists them.
CLASS(time_source, kClockNone, "none", false)
CLASS(time_source, kClockHost, "host", false)
CLASS(time_source, kClockNetwork, "network", false)
CLASS(location_source, telemetry::LocationSource::None, "none", true)
CLASS(location_source, telemetry::LocationSource::Configured, "configured", false)
CLASS(location_source, telemetry::LocationSource::Gnss, "gnss", false)
CLASS(location_source, telemetry::LocationSource::Phone, "phone", false)
CLASS(sensor_status, kPmsMissing, "missing", true)
CLASS(sensor_status, kPmsWarming, "warming", false)
CLASS(sensor_status, kPmsStale, "stale", false)
CLASS(sensor_status, kPmsSensorError, "sensor-error", false)
CLASS(sensor_status, kPmsValid, "valid", false)
CLASS(sensor_status, kPmsModelMismatch, "model-mismatch", false)
CLASS(sensor_status, kPmsSleeping, "sleeping", false)
CLASS(battery_health_state, opensensor::battery::State::Unknown, "unknown", true)
CLASS(battery_health_state, opensensor::battery::State::ExternalPowerLikely,
      "external-power-likely", false)
CLASS(battery_health_state, opensensor::battery::State::Ok, "ok", false)
CLASS(battery_health_state, opensensor::battery::State::Low, "low", false)
CLASS(battery_health_state, opensensor::battery::State::Critical, "critical", false)
CLASS(battery_health_state, opensensor::battery::State::Settling, "settling", false)
CLASS(sen6x_status, ossensor::sen63c::kStatusMissing, "missing", true)
CLASS(sen6x_status, ossensor::sen63c::kStatusWarming, "warming", false)
CLASS(sen6x_status, ossensor::sen63c::kStatusStale, "stale", false)
CLASS(sen6x_status, ossensor::sen63c::kStatusSensorError, "sensor-error", false)
CLASS(sen6x_status, ossensor::sen63c::kStatusValid, "valid", false)
CLASS(sps30_status, ossensor::sps30::kStatusMissing, "missing", true)
CLASS(sps30_status, ossensor::sps30::kStatusWarming, "warming", false)
CLASS(sps30_status, ossensor::sps30::kStatusStale, "stale", false)
CLASS(sps30_status, ossensor::sps30::kStatusSensorError, "sensor-error", false)
CLASS(sps30_status, ossensor::sps30::kStatusValid, "valid", false)
