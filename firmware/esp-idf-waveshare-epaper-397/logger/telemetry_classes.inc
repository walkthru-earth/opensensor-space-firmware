// CLASS(column, value, name, nodata).
// Written once from firmware/esp-idf-waveshare-epaper-397/logger/board.json by `pixi run plugin-new-board`.
// Hand kept from then on. The plugin gate compares every row with the
// manifests, and nothing rewrites this file.
// One row per value of each code and boolean column, grouped by column
// in value order. value is the manifest value. The board code may name
// it by its enum later, the gate compares names and nodata only.
CLASS(time_source, 0, "none", false)
CLASS(time_source, 1, "host", false)
CLASS(time_source, 2, "rtc", false)
CLASS(time_source, 3, "network", false)
CLASS(location_source, 0, "none", true)
CLASS(location_source, 1, "configured", false)
CLASS(location_source, 2, "gnss", false)
CLASS(location_source, 3, "phone", false)
CLASS(sensor_status, 0, "missing", true)
CLASS(sensor_status, 1, "warming", false)
CLASS(sensor_status, 2, "stale", false)
CLASS(sensor_status, 3, "sensor-error", false)
CLASS(sensor_status, 4, "valid", false)
