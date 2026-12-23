# 0008 Store only what is necessary

**Accepted on 2026-12-22. Built on 2026-12-23**, bench tests still open. What the
build showed is under [Measured in the build](#measured-in-the-build), and what boards
showed is under [Bench state on 2026-12-23](#bench-state-on-2026-12-23).

| | |
| --- | --- |
| Request | Owner, 2026-12-22, store only what is necessary, with no backward compatibility |
| Decided by | The lead, after a measured report and an independent review of 2,470 real files |
| Spec | OD-2026-12-22-2, [stac-opensensor #42](https://github.com/walkthru-earth/stac-opensensor/pull/42) |
| Ships with | [0007](0007-predictable-names-and-day-index.md), so boards and app change once |

## The rule

1. A row holds the time, the place, what the sensors measured and why a value is
   missing. Facts of the file, the boot or the board go once in the footer.
2. A name has one meaning, type, unit and `field_id` on every board.
3. The main sensor has plain names. A second sensor has a prefix, `sen6x_` or
   `sps30_`. **No plain name is ever filled from a second sensor**, since the
   series would change instrument with no mark in the row.

| Board | Columns | Full file of 90 rows | Day of 96 files |
| --- | --- | --- | --- |
| CoreS3 | 81 to **38** | 23,044 to 13,989 B, 39.3 % less | 1.34 MB |
| ePaper-3.97 | 39 to **16** | 12,390 to 7,442 B, 39.9 % less | 0.71 MB |
| CrowPanel | 39 to **16** | Not measured, same columns as ePaper-3.97 | |
| Waveshare V2 | 88 to **50** | About 31 % less, estimated on made-up files | |

CoreS3 and ePaper-3.97 are the rows of 299 and 2,039 real files, with the old and the
new columns and the same footer text.

## The columns

`registry/columns.json` in the spec holds this list for machines, with units and
properties. **B** all boards, **C** CoreS3, **E** the two e-paper boards, **V**
Waveshare V2. A code is an INT32 with the UINT8 annotation, as `location_source`
is today.

| Id | Column | Type | Unit | Boards |
| --- | --- | --- | --- | --- |
| 1 | `event_time_utc_us` | INT64 TIMESTAMP(MICROS, UTC) | us | B |
| 2 | `boot_id` | INT64, first 64 bits of the boot id | | B |
| 3 | `sequence` | INT32 | count since boot | B |
| 4 | `time_source` | code | 1 phone, 2 RTC, 3 network | B |
| 5 | `h3_cell_id` | INT64 | H3 index, resolution 8 | B |
| 6 | `location_source` | code | 1 configured, 2 GNSS, 3 phone | B |
| 7 | `geometry` | GEOMETRY point | degrees | B |
| 8 | `sensor_status` | code | see below | B |
| 9 to 11 | `pm1_ug_m3`, `pm25_ug_m3`, `pm10_ug_m3` | FLOAT | ug/m3, atmospheric on a Plantower | B |
| 12 | `sensor_flags` | INT32 | status register of the main sensor | E |
| 13 | `pm4_ug_m3` | FLOAT | ug/m3 | E |
| 14, 15 | `ambient_temperature_c`, `relative_humidity_percent` | FLOAT | degC, % | E V |
| 16 | `co2_ppm` | INT32 | ppm | E V |
| 17 to 19 | `pm1_cf1_ug_m3`, `pm25_cf1_ug_m3`, `pm10_cf1_ug_m3` | FLOAT | ug/m3 | C V |
| 20 to 23 | `particles_gt03_per_01l`, `gt05`, `gt10`, `gt25` | INT32 | count per 0.1 L | C V |
| 24, 25 | `particles_gt50_per_01l`, `gt100` | INT32 | count per 0.1 L | C |
| 26 to 28 | `accel_x_g`, `y`, `z` | FLOAT | g | C |
| 29 to 31 | `gyro_x_dps`, `y`, `z` | FLOAT | degrees per second | C |
| 32 to 34 | `mag_x_raw`, `y`, `z` | INT32 | raw | C |
| 35 | `imu_temperature_c` | FLOAT | degC, the chip and not the air | C |
| 36, 37 | `light_ch0_raw`, `light_ch1_raw` | INT32 | raw | C |
| 38 | `proximity_raw` | INT32 | raw | C |
| 39 | `light_status` | code | 0 unavailable, 1 not fresh, 2 invalid, 3 valid, 4 bus error | C |
| 40 | `vbus_mv` | INT32 | mV | C |
| 41 | `battery_mv` | INT32 | mV | C V |
| 42 | `battery_percent` | FLOAT | %, at most 100 on C, up to about 120 on V | C V |
| 43 | `charging_status` | code | 0 discharging, 1 charging, 2 unknown | C |
| 44 | `battery_charge_rate_percent_per_h` | FLOAT | % per hour | V |
| 45 | `battery_health_state` | code | 0 to 5, as today | V |
| 46, 47 | `sen6x_status`, `sen6x_flags` | code, INT32 | | V |
| 48, 49 | `sps30_status`, `sps30_flags` | code, INT32 | | V |
| 50 to 53 | `sen6x_pm1_ug_m3`, `pm25`, `pm4`, `pm10` | FLOAT | ug/m3 | V |
| 54 to 57 | `sps30_pm1_ug_m3`, `pm25`, `pm4`, `pm10` | FLOAT | ug/m3 | V |
| 58, 59 | `sen6x_temperature_c`, `sen6x_humidity_percent` | FLOAT | degC, % | V |
| 60 to 64 | `sen6x_nc05_per_cm3`, `nc1`, `nc25`, `nc4`, `nc10` | FLOAT | count per cm3 | V |
| 65 to 69 | `sps30_nc05_per_cm3`, `nc1`, `nc25`, `nc4`, `nc10` | FLOAT | count per cm3 | V |
| 70 | `sps30_typical_particle_size_um` | FLOAT | um | V |

- **Status codes.** 0 missing, 1 warming, 2 stale, 3 sensor error, 4 valid, on every
  board and for every sensor. V2 adds 5 model mismatch and 6 sleeping to
  `sensor_status`.
- A PM, count or CO2 value is null unless the status of its sensor is 4, and so are
  temperature and humidity of a PMS5003T. Those of a SEN63C stay **as measured**, also
  in warm up and in a PM error, with the status beside them.
- `co2_ppm` has no prefix, since only a SEN63C measures it. On V2 its gate is
  `sen6x_status`.
- **Flags fit INT32.** The registers have 32 bits and the highest documented one is
  21. Cast the `uint32_t` to `int32_t`, which keeps every bit.
- `light_status` stays, because the counts are null for four different reasons and
  nothing else says which. `proximity_status` goes.

**Renamed or stored in another type.** Every other column keeps its name.

| Today | New |
| --- | --- |
| `boot_id_hi` | `boot_id` |
| `clock_status` | `time_source` |
| `pms_status`, on the e-paper boards `sen6x_status` | `sensor_status` |
| `pm*_atmospheric_ug_m3`, on the e-paper boards `pm*_mass_ug_m3` | `pm*_ug_m3` |
| On V2 `pm*_mass_ug_m3` and `sps30_pm*_mass_ug_m3` | `sen6x_pm*_ug_m3` and `sps30_pm*_ug_m3` |
| `sen6x_device_status`, `sps30_device_status`, INT64 | `sensor_flags` on the e-paper boards, `sen6x_flags` and `sps30_flags` on V2, INT32 |
| On V2 `battery_soc_raw_percent` | `battery_percent`. The old whole number capped at 100 goes |
| `sequence` INT64, Plantower PM and CoreS3 `battery_percent` INT32 | INT32, FLOAT, FLOAT |
| Status columns, INT32 | The same with the UINT8 annotation |

## One id list for all boards

**Yes, all boards share the ids above.** Until now an id was the position in the
board's own table, so id 14 was another column on each board. Iceberg finds a
column [by its field id](https://iceberg.apache.org/spec/#column-projection) and
not by its name, so shared ids let all boards go in one table.

It is safe. The writer asks only for ids above 0 that do not repeat
(`parquet_writer.cpp`), and so does the reader, so a board can leave ids out. The
order of columns in a file carries no meaning and can follow the module segments.

- The spec owns the list. The build takes a pinned copy, generates one header from
  name to id, and a FIELD with no id does not compile. Nobody types an id by hand.
- Append only. A name or an id is never changed or used again. A gate compares the
  pinned copy with the one on `main`.
- A new sensor or an outside board adds its new names to the spec list first, in the
  same pull request that adds a property today.
- Ids below 1000 belong to boards. The compactor keeps 1001 for `thing_id`.
- **This is a new baseline.** Id 1 was `schema_version`. Never put older files in the
  same Iceberg table.

## The footer

```json
"clock":{"anchor_utc_us":1797973504520221,"anchor_mono_us":8123456},
"sensors":[{"model":"PMS5003T","prefix":"","firmware":"152"},{"model":"SEN63C","prefix":"sen6x_"}],
"health":{"heap_min_free_bytes":151552,"psram_free_bytes":7340032,"rows_dropped":0,
 "sample_deadlines_missed":0,"storage_errors":0,"queue_high_water":1,
 "sensor_checksum_errors":0,"sensor_length_errors":0,"sensor_error":0}
```

They go after `acquisition` and before `file`.

- **`clock`** is the anchor of the last row of the file. The time since boot of a row is
  `event_time_utc_us - anchor_utc_us + anchor_mono_us`. It is exact for
  rows after the last correction. An earlier row is off by the sum of the corrections
  after it. One above 2 s starts a new file (`starts_new_epoch` in `utc_clock.h`), so
  each is small, but the sum has no fixed limit. In 2,470 files the error was at most
  1.08 s. That is small next to `settle_s`, 180 for a Plantower. The status does not
  replace it, since status 1 ends after 30 s.
- **`sensors`** lists each sensor that answered since boot, the main one first with an
  empty prefix. A V2 with only a SEN63C has one entry, `sen6x_`, and no main sensor.
  Write the product name a SEN63C reports. A Plantower reports no model, so there it is
  the one the build expects, and a swap shows at most in `firmware`.
- **`serial` only when the owner typed it**, as `sensor.serial` today. The SEN63C
  also reports one, and the CrowPanel already reads it. It must not go in a file. It
  would name the hardware for ever, also after a factory reset, which the salted
  device id exists to prevent (#172). The footer has one value per file, so **a change of
  `sensor.serial` starts a new file**, as a new deployment id does
  (`same_file_labels` in `os_logger_location.h`).
- **`health`** holds the values at file close. The three `sensor_` counters are for a
  Plantower. An e-paper board leaves them out.
- `acquisition.time_semantics` and `acquisition.config` name dropped columns today
  and need new text, on V2 also `sensor_identity`, `battery_percent` and
  `batch_candidate`.

## What goes, and what is lost

| Dropped | What is lost |
| --- | --- |
| `schema_version`, `device_id`, `h3_resolution` | Nothing. The first two are in the footer, the last is in the cell id |
| `boot_id_lo` | Nothing. The footer has all 128 bits |
| `monotonic_us`, `scheduled_us`, `sample_jitter_us`, `collection_completed_mono_us`, `pms_received_mono_us`, `pms_age_ms` | Jitter and read times per row. The `PARQUET ROW` line still prints jitter |
| `clock_epoch` and the two anchors per row | Which small correction a row used. The footer has the last anchor |
| `rtc_date_yyyymmdd`, `rtc_time_hhmmss`, `rtc_read_ok` | RTC drift. `time_source` and the start log show a dead RTC |
| Heap, PSRAM, card, dropped, missed, error and queue columns, `last_write_us`, `last_sync_us`, `files_finalized` | The trend inside 15 minutes. In 2,470 files dropped rows, missed samples and storage errors never changed inside a file. In the one real drop on record, of 2026-09-28, the gap in `sequence` is exactly the 12 lost rows |
| `pms_firmware`, `pms_error` and the PMS counters | The minute of an error. The frame count goes for good |
| `imu_fresh_mask`, `proximity_status`, `gauge_status` | One reason of a null |
| `battery_current_ma`, `external_5v_enabled`, `usb_output_enabled`, touch, CoreS3 air temperature and humidity | Nothing seen. They were empty or constant |
| `gauge_status_flags`, `gauge_hibernating`, `battery_minutes_to_empty` | Gauge alerts. The gauge mode moves to the [log](#live-status-and-the-log) |
| `sensor_serial_code`, the two `pm25_batch_candidate` columns | Nothing. The first goes to the footer, the estimate is 0.003964 times the 0.3 um count |

The setting `sensor.batch_candidate` has no use left and goes too.

**Why `boot_id` stays in the row**, for 126 B a file. The footer alone loses the boot
when a tool merges files, and in a `.partial` after a power cut, which has no footer
and by 0007 no boot in its name.

## Rules for readers

The spec has these with full examples, in PROFILE under Reading. They are for files of
this layout only. Older files have no `sensor_status`, so a filter on it drops their rows.

1. **Drop repeats by Thing, `boot_id` and `sequence`**, with
   `SELECT DISTINCT ON (thing, boot_id, sequence) *`. Never by time, since a clock
   correction can give two rows one time. `device_id` was never a stable key.
2. `pm25_ug_m3` is PM2.5 of the main sensor on every board. A V2 with only a SEN63C
   has nulls there. A reader who accepts a mix of instruments writes
   `coalesce(pm25_ug_m3, sen6x_pm25_ug_m3, sps30_pm25_ug_m3)`. Only a V2 has the last two
   columns, so without a V2 file under the glob the query fails. Name only what is there.
3. The model of each file comes from the footer, for a whole glob.

   ```sql
   SELECT * FROM read_parquet('**/*.parquet', union_by_name = true, filename = true)
   LEFT JOIN (SELECT file_name AS filename, (footer->>'$.sensors[*].model')[
           list_position(footer->>'$.sensors[*].prefix', '')] AS main_sensor
         FROM (SELECT file_name, decode(value)::JSON AS footer
               FROM parquet_kv_metadata('**/*.parquet') WHERE decode(key) = 'opensensor')) USING (filename);
   ```

   A file with no `opensensor` footer keeps its rows and gives a null `main_sensor`. A
   plain `JOIN` would drop them with no message.

4. **Status 4 means valid, not settled.** A row is settled when its status is 4 and its
   time since boot, from `clock`, is at least the `settle_s` of the column. A glob reader
   uses 180, the largest of all boards. A row close to the limit can be judged wrong by
   the size of a later clock correction. In a file with no footer that time is not known.
   After a sensor lost power alone, count from its first row with status 1. PROFILE has
   the query.
5. After a merge with no footers, a `pm25_cf1_ug_m3` value marks a Plantower row and a
   `pm4_ug_m3` value a Sensirion row.
6. The hex of `boot_id` is the start of the footer value,
   `printf('%016x', boot_id)`.

## LIVE, STATUS and the log

One LIVE key means one column on every board. No key is reused for something else.

| Key | Change |
| --- | --- |
| `mono` | Goes, on every board |
| `st` | New, `sensor_status`, in place of `pms` and of `sen` on the e-paper boards |
| `pm1`, `pm25`, `pm10` | The plain names on every board. New on the e-paper boards |
| `pm4` | New, `pm4_ug_m3`, e-paper boards |
| `m1`, `m25`, `m4`, `m10`, `sen` | Only on V2, for the `sen6x_` columns |
| `t`, `rh` | Go on CoreS3, where they were always null |
| `lst` and all others | Stay |

A Plantower value stays a whole number on screen, FLOAT with 0 decimals. LIVE gets
shorter on CoreS3 and the e-paper boards, and the 480 byte test decides. The release
needs an app update.

**STATUS does not change.** Its counters are the live view of `health`.

**The V2 log** gets the gauge mode, for the discharge run of #61.

```text
POWER STATE state=ok mv=3987 gauge=hibernate
```

## Memory

By arithmetic, to be measured in the build. The logger still needs the time since
boot, the clock epoch and the anchor of each row in RAM, to date held rows
([0005](0005-record-only-with-time-and-setup.md)), split files and fill `clock`. They
become plain members of the sample, 28 B, and are no columns.

| | CoreS3 | E-paper boards | V2 |
| --- | --- | --- | --- |
| `kMaxColumns`, a multiple of 8 | 88 to 40 | 40 to 16 | 88 to 56 |
| Sample queue, internal RAM | 3.2 KB less | 1.5 KB less | 2.0 KB less |
| Writer block, PSRAM | About 65 KB less | About 32 KB less | About 43 KB less |
| One held row | 452 to 202 B | 262 to 111 B | 492 to 252 B |

The new members add at most about 400 B of JSON. The footer stays far below
`kMaxMetadataValue`, 8,192 B. The sizes above include all but `sensor_error` and
`prefix`. The e-paper boards use all 16 places, so their next column costs 8.

## Measured in the build

Against the branch of record 0007 it was built on, 2026-12-23, host files and
board builds only. Boards ran it later, see [the bench state](#bench-state-on-2026-12-23).

| | CoreS3 | Waveshare V2 | CrowPanel | ePaper-3.97 |
| --- | --- | --- | --- | --- |
| File of 90 made-up rows, LZ4, with a place | 19,084 to 12,398 B, 35.0 % less | 18,280 to 11,401 B, 37.6 % less | 9,914 to 5,657 B, 42.9 % less | 10,400 to 6,065 B, 41.7 % less |
| App image | 27,184 B less, 2,263,296 | 23,776 B less, 2,114,400 | 8,208 B less, 2,148,336 | 10,224 B less, 2,150,368 |
| Static internal RAM, `.dram0.data` and `.dram0.bss` | 192 B less, 96,269 | 32 B less, 94,332 | 80 B more, 93,641 | 64 B more, 93,296 |
| Static worst stack of the storage worker | 368 B less, 11,264 | 224 B less, 11,472 | 160 B less, 11,072 | 160 B less, 11,104 |
| Held row | 202 B | 252 B | 111 B | 111 B |
| LIVE, widest and all null, of 480 B | 283 and 244 | 330 and 284 | 142 and 109 | 142 and 109 |
| Largest footer, of 8,192 B | 3,010 B | 3,569 B | 2,744 B | 3,152 B |

The made-up rows do not compress like real ones, so compare the percent and not the
bytes with the table at the top. The sample queue is on the heap and not in the static
RAM.

What the text above did not have right.

- The compactor sorts by H3 cell and time first, for the reader, and then by
  `thing_id`, `boot_id` and `sequence`. The last three are the key.
- Each queued sample also has the serial the owner typed, 33 B, so a new serial can
  start a new file. The queue is about 260 B larger for it.
- The battery classifier still computes the minutes to empty. No column or log uses it.
- A `.partial` after a power cut has no footer, so its rebuilt file has the Thing id
  from its folder and 64 bits of the boot id. The device id and the other half are lost
  for those rows.
- The compactor skips a file with no `boot_id` and says so. It does not read old files.
- The firmware copies its STAC test fixtures from `main` of stac-opensensor, and the
  second spec PR takes its templates from the firmware branch. So that spec PR merges
  before the firmware PR, and its links name a pushed commit of the firmware branch.

## One restart, for this baseline only

The columns break the append only rule of `shipped.lock`, so each board got one
release with a `restart` that names this record. That permission is used up. The gate
refuses a second restart on a board that names this record, and it refuses a restart
whose dict is not here. Another new table needs a new decision of the owner with its
own record.

| Board | Dict of the restart |
| --- | --- |
| CoreS3 | `66a8ddb5c75809db24018273705fbe1a53899818fcebce878d7846e235c80fa6` |
| Waveshare V2 | `af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c` |
| CrowPanel | `4d346d345f8035bdf6e51f88e28e182223ef916e125bb33f7febc8e03907ed12` |
| ePaper-3.97 | `158c62c61074d1d1cd48622792f693b94f24255b8c3ae8d52e5ac0f9ad923c63` |

## Files to change in the build

No fallback and no branch for old columns. Search for each dropped name after.

**Firmware**

| File | Change |
| --- | --- |
| `telemetry_fields.inc`, `_semantics.inc`, `_classes.inc`, `telemetry_contract.h`, `sensor_modules.h`, `board.json` of each board | The new tables. The id comes from the list and not from `i + 1` |
| `firmware/common/logger/src/os_logger.cpp` | `collect`, `stamp_clock`, `begin_hold`, `drain_hold`, `create_file` and the window test read plain sample members. `h3_resolution` is asked for in `location_fields`, so without a change **no row gets a location**. `begin()` asks for an INT64 `sequence`, `clock_epoch` and `monotonic_us`, so without a change **logging stays off**. Line 573 also sets ids by position |
| `os_logger.cpp`, `collect()` | `counter()` writes only an INT64 column and `integer()` only an INT32 one. Any other name or type is **skipped with no message**. `sequence` is INT32 now, so `counter(row, "sequence", ...)` would leave every `sequence` null. Use `integer()` there and check each other call against the new table |
| `self_test_field` in `esp-idf-cores3/bringup/telemetry_logger.cpp:202`, `esp-idf-crowpanel-epaper/logger/main.cpp:526`, `esp-idf-waveshare-epaper-397/logger/main.cpp:526`, `esp-idf-waveshare-sim7670g/logger/main.cpp:215` | `pm25_ug_m3` on all four. It is a name in a string, so the compiler does not see an old one. With an old name the sensor check fails and **the image is never marked valid**, while logging goes on. Only the SELFTEST line shows it |
| `os_logger_hold.h`, `os_logger.h`, `os_logger_footer.h`, `os_logger_location.h`, `os_logger_power.h` | The clock members, the footer members, a new file on a new `sensor.serial`, `gauge=` |
| `modules/*/module.json` and headers, `system.module.json` | The new names. The SEN63C module has the plain names, and the V2 `board.json` renames them to `sen6x_`, as it does for temperature today |
| `tools/plugin_contract.py`, `lock.json` schema, the four `shipped.lock` | **The gate refuses this change today.** `check_baseline` lets no release drop rows or move a segment. Add one release kind that starts a new baseline, for the owner's decision only |
| `tools/board_template.*`, `rebuild_partial.py`, `test_footer.cpp`, `test_footer_capacity.cpp`, the compactor and partial fixtures | Ids from the list |
| `tools/compact_archive.py` | Key and sort by `thing_id`, `boot_id`, `sequence`. No `device_id`. `DEVICE_MAX_FIELD_ID` 999 |
| `esp-idf-crowpanel-epaper/logger/history_restore.cpp`, `restore_order.h` | New names, time since boot from `clock`, no `sd_used_bytes`. A name in `kMetricColumns` that is not in the file gives an empty chart and no error |
| `tools/analyze_discharge.py`, `parquet_device.py`, `inspect_parquet.py`, `fixtures/live_keys/` | New names. The first two skip a missing column, so the battery values and the cadence check would go away and the run still passes. Take the cadence from `event_time_utc_us` and fail on a missing column |
| `tools/benchmark_device_compression.py` | Reads three counters as columns and stops with a KeyError. Read them from `health` |
| `device_config.*`, `os_logger_provision.cpp` | `sensor.batch_candidate` goes from the settings and pages. On V2 the vendor, model, typed serial and this flag are one stored text of four parts. A parser that wants three makes `load_blob` call `clear_sensor`, and **the serial the owner typed is lost** at the next start. So keep the four parts, write the last as `0`, and ignore what is read there, also a `1` that `batch_allowed` would refuse. The owner types nothing again |
| `tools/contract_copies.json` | The merged spec commit, with `registry/columns.json` new in the list |
| Docs | `integrating.md`, `ble-sync-protocol.md`, `telemetry-pipeline.md`, `table-and-observation-model.md`, `plugins/README.md`, `board-porting.md`, `mobile-migration.md`, AGENTS.md, the board pages. The row table query in the V2 `i2c-sensors.md` reads dropped columns, so take jitter and drops from the `PARQUET ROW` line and the counters from the footer |

Every `dict` and `desc` moves, so the templates and pins take the two step commit of
[templates/README.md](../templates/README.md) and a merge commit.

**Mobile**

| Files | Change |
| --- | --- |
| `Aggregation.kt`, line 162 | A missing `boot_id_hi` counts as 0. With an old name all boots share one key, and rows with equal `sequence` **are dropped as repeats** with no message. A missing `monotonic_us` turns the settling count off. Read `boot_id`, take the time from `clock`, and never drop repeats in a file with no `boot_id` |
| `RowKey.kt`, `Aggregation.kt`, `DailyParquetBuilder.kt`, `ParquetIndexer.kt`, `FooterMetadata.kt` | One `boot_id`, INT32 `sequence`, settling time from `clock`. `sequence` times the interval gave 44 wrong rows of 899, the anchor 0 |
| `AirFamily.kt`, `AirMetrics.kt`, `EpaPm25Correction.kt`, `SensirionQc.kt` | New names. The plain name is the main sensor |
| `LiveQc.kt`, `JsonModels.kt` | No `mono`, so the receive time. `st` |
| `BoardPower.kt`, `TodayCards.kt` | `battery_percent` is FLOAT and can pass 100. Show at most 100 |
| `DeviceCapabilities.kt` | The sensor serial setting is no longer known by its column |
| `HistorySeriesReader.kt`, `FileSummary.kt`, `UtcColumns.kt` | Search for the dropped names |
| `tools/validate_parquet_samples.py`, `tools/history-benchmark/`, `HistoryBenchmark.kt` | Search for the dropped names |
| `core/model/bundled/`, fixtures and `docs/` | The new templates, registry and golden files |

**Order.** The spec PR merges. The firmware build generates the templates. A second
spec PR takes them, with new golden files, fixtures and examples. Then app and
firmware ship together with 0007, and the lead moves the old files away first.

### Host tests the firmware PR must have

- Each board has exactly the names, types and ids of `registry/columns.json`. A FIELD
  with no id, a repeated id and a changed old id each fail.
- A file of each board opens in DuckDB and PyArrow, and a glob over all four gives one
  type for each name.
- `boot_id` equals the first 16 characters of the footer value, also when the top bit
  is set, and `sequence` and the flags keep bit 31.
- The time since boot from `clock` equals the sample's own time for rows after the last
  correction and for held rows dated later. In a file with two small corrections, earlier
  rows are off by exactly the sum of the later corrections.
- A V2 row with only a SEN63C has null plain PM names. A row with both keeps them apart.
- `serial` is in the footer when the owner typed one, a change of it starts a new file,
  and a SEN63C serial never is there.
- `sensors` and `health` in every footer, checked with the spec schema, and the largest
  footer fits.
- Held rows keep time since boot, epoch and anchor. A row held before the first anchor
  gets the same UTC as today.
- `rebuild-partial` gives the rows with their `boot_id`.
- `sequence` is not null in any row of each board and goes up by one. Each name given to
  `counter()`, `integer()` and `number()` is in the table with the type that call writes.
- `self_test_field` of each of the four boards is a FLOAT column of its table, and the
  sensor check passes after one valid row.
- V2 starts with a stored sensor text that ends in `0` and one that ends in `1`. Both
  keep the typed serial, and `SET_CONFIG` writes a text that is read back the same.
- All seven names of `kMetricColumns` are in the CrowPanel table.
- LIVE of every board, the widest object and the all null object.
- Old and new files side by side. The app and the tools report old ones and do not crash.

### Tests the app PR must have

- Two boots with the same `sequence` numbers keep all rows, and the same file read twice
  gives each row once. This covers the old `boot_id_hi` lookup.
- A file with no `boot_id` loses no row.
- Rows below `settle_s` since boot, from `clock`, count as settling, with status 4 too.

### Bench tests before it ships

Every row must pass, with a dated record.

| # | Test | Pass |
| --- | --- | --- |
| 1 | One hour on each board, then read the files | Names, types, ids and footer as above, no missing `sequence` |
| 2 | Compare one file with LIVE and the log of the same rows | Same values |
| 3 | V2 with PMS5003T, SEN63C and SPS30, then with the PMS5003T unplugged | The plain names are null and the others go on |
| 4 | Unplug and replug each sensor | The status codes tell warm up, stale and missing apart |
| 5 | Start with no network and set the time after some minutes | Held rows are stored with the right UTC, one `clock` |
| 6 | Cut power in a slot, then `rebuild-partial` | The rows come back with the boot that wrote them |
| 7 | CoreS3 with the light sensor covered and in bright light | `light_status` explains every null |
| 8 | A V2 battery run through `ok` and `low` | `gauge=` in each line, `battery_percent` above 100 is kept |
| 9 | Restart the CrowPanel | The charts come back |
| 10 | Factory reset an e-paper board | No id in the new files is the same as before, and no serial is there |
| 11 | 24 hours on each board, with free memory and file size | No missed sample, sizes near the table above |

### Bench state on 2026-12-23

Main `7a7ab99d` ran on [CoreS3](../../boards/m5stack-cores3/bench-verified.md#2026-12-23-new-names-and-lean-columns-329),
[ePaper-3.97](../../boards/waveshare-esp32-s3-epaper-397/bench-verified.md#2026-12-23-new-names-lean-columns-and-first-upload-329)
and [V2](../../boards/waveshare-esp32-s3-sim7670g/bench-verified.md#new-names-and-lean-columns-329-2026-12-23).
V2 is not set up and stored no row. The CrowPanel was not on the bench. A row that is met
in part stays open.

| # | State | Proven, and where | Open |
| --- | --- | --- | --- |
| 1 | Open, in part | CoreS3 and ePaper-3.97, over one hour each, no missing `sequence` inside a boot. Names, types, ids and footer are right in all 13 files | V2 and the CrowPanel |
| 2 | Open, in part | 8 of the 90 rows of one file on CoreS3 and on ePaper-3.97 equal LIVE in every column LIVE carries. The log proves the times | The other rows, and the columns that LIVE does not carry |
| 3 | Open | Nothing | All |
| 4 | Open, in part | Warm up is status 1 on both boards, and a CO2 error on ePaper-3.97 gave status 3 | No sensor was unplugged, so stale and missing are not seen |
| 5, 6 | Open | Nothing | All |
| 7 | Open | Nothing. `light_status` was 3 in all 473 rows of CoreS3 | Covered and bright light |
| 8 | Open | `gauge=hibernate` is in the two `POWER STATE` lines of a 75 s start of V2 | The battery run |
| 9, 10 | Open | Nothing | All |
| 11 | Open, in part | About 80 minutes on CoreS3 and ePaper-3.97 with no missed sample. A full file has 14,203 to 14,264 B and 7,504 to 7,734 B | 24 hours, on every board |

## What is not proven

- Sizes in the first table come from real rows rewritten by the firmware writer on a
  computer. Real files of CoreS3 and ePaper-3.97 exist since 2026-12-23, see
  [the bench state](#bench-state-on-2026-12-23). Free heap and PSRAM of three boards are in
  their bench records.
- No real V2 file with 88 columns exists. The V2 list rests on code and 460 older rows.
- No file of a CrowPanel was measured.

## What would reopen this

- A reader that needs a dropped column and cannot get it from the footer.
- A second main sensor kind that fits no plain name.
