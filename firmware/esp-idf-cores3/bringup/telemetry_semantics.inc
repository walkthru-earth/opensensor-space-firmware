// SEM(name, ucum, role, cf_standard_name, aggregate, plausible_min,
//     plausible_max, settle_s, valid_when, property, sensor_vendor,
//     sensor_model).
// One row per FIELD row in telemetry_fields.inc, same order, same name. The
// static_assert in telemetry_contract.h fails the build when they drift.
// This file is NOT part of the dict digest, which hashes telemetry_fields.inc
// only, so editing a row never moves the digest. The property column does
// reach the FIELD table, the `parquet schema` console output and the host
// dictionary JSON.
// Values follow the stac-opensensor v0.1.0 column profile and feed the
// generated board template (#85). Labels, display step and scales (WHO, AQI)
// belong to the app profile and the scale registry, never to this file.
//
// Column meanings.
//   ucum           UCUM code. Annotations like {code} mark unitless labels.
//   role           ACDD coverage_content_type.
//   aggregate      CF cell method a daily or hourly roll up should use.
//   plausible      Bounds outside which a value is suspect, never masked.
//                  Both empty when no sourced bound exists.
//   settle_s       Seconds after the sensor wakes, not after boot, before
//                  the column is trusted. A duty cycled sensor (#39) settles
//                  again on every wake.
//   valid_when     "" no gate, "finite" the value itself must be finite,
//                  or "<column> == <n>". A gate that needs more than one
//                  column becomes "finite", since the firmware writes null
//                  whenever its own validity rule fails. A row that passes
//                  its gate within settle_s of the sensor waking counts but
//                  is flagged as settling.
//   property       Board neutral id, and the single source of the FIELD
//                  property_uri in telemetry_contract.h. A NERC P07 term
//                  first, then the NERC CF standard_name URI for an exact CF
//                  match, else urn:walkthru-earth:property:<quantity>. Never
//                  a board or sensor name, those go in opensensor:procedure.
//                  The same quantity has the same id on every board.
//
// Sources.
//   Units, gates and settle times are copied from opensensor-space-mobile
//   core/history Metrics.kt (7f70fb72), so the mobile parity tests (#184)
//   keep passing. tools/test_column_semantics.cpp checks each copied value
//   against its Metrics.kt line. LiveProfile.kt carries only LIVE keys and
//   digests, no semantic values. A Kotlin null gate is "finite" here for
//   measurements, since MetricSpec.valueOf drops a non-finite value.
//   PMS_SETTLE_S = 180 was measured on the
//   bench over 14 boots on 2026-09-17. The PMSA003 datasheet only promises
//   30 s, and the firmware already nulls those 30 s itself.
//   Status codes come from sensor_modules.h. light_status uses 3 for valid
//   and sensor_status uses 4.
//   PMSA003 datasheet V2.5 (docs/boards/m5stack-cores3/addon-air-quality.md)
//   gives PM 0 to 1000 ug/m3 as the maximum range. Counts are one unsigned
//   16 bit frame word, so 0 to 65535.
//   Chips per docs/boards/m5stack-cores3/cores3-hardware.md. BMI270 and
//   BMM150 (Bosch Sensortec), LTR-553ALS-WA (Lite-On), AXP2101
//   (X-Powers). LTR-553 ALS is 16 bit and PS is 11 bit.
//   imu_temperature_c uses -40 to 85, the BMI270 operating range from the
//   Bosch Sensortec BMI270 datasheet. The stac-opensensor
//   cores3-telemetry-v5.json example says -20 to 85, and the sensor fact wins.
//   CF names come from the CF standard name table v86. Property ids follow
//   stac-opensensor PROFILE.md (a017edf), and the five PM and count ids its
//   cores3-telemetry-v5.json template assigns are copied verbatim. P07
//   CFSN0115 is time, CFSN0023 air_temperature, CFSN0413 relative_humidity.
//
// New, not in Metrics.kt.
//   Every plausible range, every aggregate, every property id not in the
//   template, and the gate and settle of columns Metrics.kt does not list.
//   Particle columns Metrics.kt does not list take PMS_VALID and
//   PMS_SETTLE_S, which Metrics.kt shares with every particle metric.
//
// Estimated, not sourced.
//   vbus_mv 0 to 5500 and battery_mv 2500 to 4500 are bench estimates for a
//   5 V USB rail and a single Li-ion cell behind the AXP2101, not datasheet
//   limits. Their rows carry an "estimate" comment.
//   Every aggregate is a choice for this table, not a vendor value.
SEM(event_time_utc_us, "us", coordinate, "time", point, , , 0, "", "http://vocab.nerc.ac.uk/collection/P07/current/CFSN0115/", "", "")
SEM(boot_id, "1", referenceInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:boot_identifier", "", "")
SEM(sequence, "{count}", referenceInformation, "", point, , , 0, "", "urn:walkthru-earth:property:sample_sequence_number", "", "")
SEM(time_source, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:clock_status", "", "")
SEM(h3_cell_id, "{h3_index}", referenceInformation, "", mode, , , 0, "finite", "urn:walkthru-earth:property:h3_cell_index", "", "")
SEM(location_source, "{code}", qualityInformation, "", mode, , , 0, "finite", "urn:walkthru-earth:property:location_source", "", "")
SEM(geometry, "", coordinate, "", mode, , , 0, "", "urn:walkthru-earth:property:h3_cell_center_point", "", "")
SEM(sensor_status, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:particle_sensor_status", "Plantower", "PMSA003")
SEM(pm1_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm1_ambient_aerosol_particles_in_air", mean, 0, 1000, 180, "sensor_status == 4", "http://vocab.nerc.ac.uk/standard_name/mass_concentration_of_pm1_ambient_aerosol_particles_in_air/", "Plantower", "PMSA003")
SEM(pm25_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm2p5_ambient_aerosol_particles_in_air", mean, 0, 1000, 180, "sensor_status == 4", "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/", "Plantower", "PMSA003")
SEM(pm10_ug_m3, "ug/m3", physicalMeasurement, "mass_concentration_of_pm10_ambient_aerosol_particles_in_air", mean, 0, 1000, 180, "sensor_status == 4", "http://vocab.nerc.ac.uk/standard_name/mass_concentration_of_pm10_ambient_aerosol_particles_in_air/", "Plantower", "PMSA003")
SEM(pm1_cf1_ug_m3, "ug/m3", physicalMeasurement, "", mean, 0, 1000, 180, "sensor_status == 4", "urn:walkthru-earth:property:pm1_cf1_mass_concentration", "Plantower", "PMSA003")
SEM(pm25_cf1_ug_m3, "ug/m3", physicalMeasurement, "", mean, 0, 1000, 180, "sensor_status == 4", "urn:walkthru-earth:property:pm25_cf1_mass_concentration", "Plantower", "PMSA003")
SEM(pm10_cf1_ug_m3, "ug/m3", physicalMeasurement, "", mean, 0, 1000, 180, "sensor_status == 4", "urn:walkthru-earth:property:pm10_cf1_mass_concentration", "Plantower", "PMSA003")
SEM(particles_gt03_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_0p3um", "Plantower", "PMSA003")
SEM(particles_gt05_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_0p5um", "Plantower", "PMSA003")
SEM(particles_gt10_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_1um", "Plantower", "PMSA003")
SEM(particles_gt25_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_2p5um", "Plantower", "PMSA003")
SEM(particles_gt50_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_5um", "Plantower", "PMSA003")
SEM(particles_gt100_per_01l, "{particles}/dL", physicalMeasurement, "", mean, 0, 65535, 180, "sensor_status == 4", "urn:walkthru-earth:property:particle_count_gt_10um", "Plantower", "PMSA003")
SEM(accel_x_g, "[g]", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:acceleration_x", "Bosch Sensortec", "BMI270")
SEM(accel_y_g, "[g]", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:acceleration_y", "Bosch Sensortec", "BMI270")
SEM(accel_z_g, "[g]", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:acceleration_z", "Bosch Sensortec", "BMI270")
SEM(gyro_x_dps, "deg/s", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:angular_rate_x", "Bosch Sensortec", "BMI270")
SEM(gyro_y_dps, "deg/s", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:angular_rate_y", "Bosch Sensortec", "BMI270")
SEM(gyro_z_dps, "deg/s", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:angular_rate_z", "Bosch Sensortec", "BMI270")
SEM(mag_x_raw, "{raw_count}", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:magnetic_field_x_raw", "Bosch Sensortec", "BMM150")
SEM(mag_y_raw, "{raw_count}", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:magnetic_field_y_raw", "Bosch Sensortec", "BMM150")
SEM(mag_z_raw, "{raw_count}", auxiliaryInformation, "", mean, , , 0, "finite", "urn:walkthru-earth:property:magnetic_field_z_raw", "Bosch Sensortec", "BMM150")
SEM(imu_temperature_c, "Cel", auxiliaryInformation, "", mean, -40, 85, 0, "finite", "urn:walkthru-earth:property:board_temperature", "Bosch Sensortec", "BMI270")
SEM(light_ch0_raw, "{raw_count}", physicalMeasurement, "", mean, 0, 65535, 0, "light_status == 3", "urn:walkthru-earth:property:ambient_light_visible_and_infrared_raw", "Lite-On", "LTR-553ALS-WA")
SEM(light_ch1_raw, "{raw_count}", physicalMeasurement, "", mean, 0, 65535, 0, "light_status == 3", "urn:walkthru-earth:property:ambient_light_infrared_raw", "Lite-On", "LTR-553ALS-WA")
SEM(proximity_raw, "{raw_count}", physicalMeasurement, "", mean, 0, 2047, 0, "finite", "urn:walkthru-earth:property:proximity_raw", "Lite-On", "LTR-553ALS-WA")
SEM(light_status, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:ambient_light_status", "Lite-On", "LTR-553ALS-WA")
// Estimate, see the header.
SEM(vbus_mv, "mV", auxiliaryInformation, "", mean, 0, 5500, 0, "", "urn:walkthru-earth:property:usb_bus_voltage", "X-Powers", "AXP2101")
// Estimate, see the header.
SEM(battery_mv, "mV", auxiliaryInformation, "", mean, 2500, 4500, 0, "", "urn:walkthru-earth:property:battery_voltage", "X-Powers", "AXP2101")
SEM(battery_percent, "%", auxiliaryInformation, "", point, 0, 100, 0, "", "urn:walkthru-earth:property:battery_state_of_charge", "X-Powers", "AXP2101")
SEM(charging_status, "{code}", auxiliaryInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:battery_charging_status", "X-Powers", "AXP2101")
