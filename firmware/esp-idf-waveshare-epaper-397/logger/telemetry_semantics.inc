// SEM(name, ucum, role, cf_standard_name, aggregate, plausible_min,
//     plausible_max, settle_s, valid_when, property, sensor_vendor,
//     sensor_model).
// Written once from firmware/esp-idf-waveshare-epaper-397/logger/board.json by `pixi run plugin-new-board`.
// Hand kept from then on. The plugin gate compares every row with the
// manifests, and nothing rewrites this file.
// One row per FIELD row in telemetry_fields.inc, same order, same name.
// Not part of the dict digest, which hashes telemetry_fields.inc only.
SEM(event_time_utc_us, "us", coordinate, "time", point, , , 0, "", "http://vocab.nerc.ac.uk/collection/P07/current/CFSN0115/", "", "")
SEM(boot_id, "1", referenceInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:boot_identifier", "", "")
SEM(sequence, "{count}", referenceInformation, "", point, , , 0, "", "urn:walkthru-earth:property:sample_sequence_number", "", "")
SEM(time_source, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:clock_status", "", "")
SEM(h3_cell_id, "{h3_index}", referenceInformation, "", mode, , , 0, "finite", "urn:walkthru-earth:property:h3_cell_index", "", "")
SEM(location_source, "{code}", qualityInformation, "", mode, , , 0, "finite", "urn:walkthru-earth:property:location_source", "", "")
SEM(geometry, "", coordinate, "", mode, , , 0, "", "urn:walkthru-earth:property:h3_cell_center_point", "", "")
SEM(sensor_status, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:particle_sensor_status", "Sensirion", "SEN63C")
SEM(pm1_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm1_ambient_aerosol_particles_in_air", mean, 0, 1000, 30, "sensor_status == 4", "http://vocab.nerc.ac.uk/standard_name/mass_concentration_of_pm1_ambient_aerosol_particles_in_air/", "Sensirion", "SEN63C")
SEM(pm25_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm2p5_ambient_aerosol_particles_in_air", mean, 0, 1000, 30, "sensor_status == 4", "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/", "Sensirion", "SEN63C")
SEM(pm10_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm10_ambient_aerosol_particles_in_air", mean, 0, 1000, 30, "sensor_status == 4", "http://vocab.nerc.ac.uk/standard_name/mass_concentration_of_pm10_ambient_aerosol_particles_in_air/", "Sensirion", "SEN63C")
SEM(sensor_flags, "{bitmask}", qualityInformation, "", mode, , , 0, "finite", "urn:walkthru-earth:property:particle_sensor_device_status_flags", "Sensirion", "SEN63C")
SEM(pm4_ug_m3, "ug/m3", physicalMeasurement, "", mean, 0, 1000, 30, "sensor_status == 4", "urn:walkthru-earth:property:pm4_mass_concentration", "Sensirion", "SEN63C")
SEM(ambient_temperature_c, "Cel", physicalMeasurement, "air_temperature", mean, -40, 80, 0, "finite", "http://vocab.nerc.ac.uk/collection/P07/current/CFSN0023/", "Sensirion", "SEN63C")
SEM(relative_humidity_percent, "%", physicalMeasurement, "relative_humidity", mean, 0, 100, 0, "finite", "http://vocab.nerc.ac.uk/collection/P07/current/CFSN0413/", "Sensirion", "SEN63C")
SEM(co2_ppm, "[ppm]", physicalMeasurement, "mole_fraction_of_carbon_dioxide_in_air", mean, 380, 32000, 24, "sensor_status == 4", "http://vocab.nerc.ac.uk/standard_name/mole_fraction_of_carbon_dioxide_in_air/", "Sensirion", "SEN63C")
