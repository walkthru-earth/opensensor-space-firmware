# Plugin contract changelog

Newest first. Versions follow section 7 of the [README](README.md).

## 0.1.12, 2026-12-21

- The gate checks every board column name as a C++ identifier (#295 follow
  up). A segment override `name` passed only the schema pattern, so `for`,
  `field_count` or `a__b` passed the gate and then broke the board build,
  since each name is an enumerator of `enum Field`. A board column name may
  not be a C++ keyword, hold `__`, or be `field_count`, a function every
  `telemetry_contract.h` declares or calls, a newlib macro such as `stdout`,
  or a function the board's own C and C++ files declare or call
  unqualified. The README segment overrides section lists them.
- A test now covers a `live_key` only override, `""` to drop a LIVE key and
  a new key to replace it, with no rename.
- No schema rule, `dict`, `desc` or row moves on any board.

## 0.1.11, 2026-12-18

- Board segment `overrides` (#292). A segment entry in `board.json` may
  rename or relabel module columns for that board, keyed by a module column
  name of the segment. Each override sets only `name`, `live_key`, `title`
  and `opensensor:title_i18n`. The FIELD, SEM and CLASS rows, the lock and
  the template use the board values. A renamed column takes `live_key` `""`
  unless the override gives one. A new name is unique on the board and no
  column name of its own module. Every `valid_when` and `derived` reference
  from the module follows the rename, and a reference left on the module
  name fails. A `system` segment takes no overrides, since the logger finds
  system columns by name. The schema and the gate both refuse one. The
  example weather board relabels its BME280 temperature.
- An `opensensor:property` may repeat on a board across procedures, so
  sensors of different models can measure one quantity side by side. Two
  columns of one procedure still never share a property.
- New shared module `sps30`, the Sensirion SPS30 on I2C address 0x69, with
  status, device status flags, mass PM1 to PM10, number concentration PM0.5
  to PM10 and typical particle size. LIVE keys `sps` and `s25`. No board
  carries it yet.
- New `numbers` segment on `sen63c` after `core`, the SEN6x number
  concentrations PM0.5 to PM10. The CrowPanel and ePaper-3.97 keep `core`
  only and now resolve their slots with the segment form of
  `ossensor::resolve`, so the new columns compile to no write.
- No `dict`, `desc` or row moves on any board.

## 0.1.10, 2026-12-17

- The pmsa003 manifest appends `sensor_error` to `init_errors` (#17). The
  CoreS3 pmsa003 init returns it when the first frame reports a nonzero
  sensor error byte, where it returned `no_valid_frame` before. The earlier
  values keep their numbers. `init_all` still drops init results, so the
  device logs, rows and LIVE stay the same.
- No schema change. No `dict`, `desc` or row moves.

## 0.1.9, 2026-12-17

- Module init (#17). Every board runs its sensor bring-up through
  `Module::init` and the new `ossensor::init_all`, in table order. The board
  keeps its buses and hands them to the modules through `Sources`. Pins,
  order, timings and log lines stay the same. Section 10 lists the entries.
- `init_errors` in the max17048, battery_health, pmsa003, ltr553 and sen63c
  manifests, and their generated `InitError` enums.
- The Waveshare board module manifest names `pm25_batch_candidate_status`
  as its `status`, so its header carries the batch candidate constants. The
  Waveshare `kPms*`, `kGauge*` and `kBatch*` values in
  `telemetry_contract.h` now come from the generated headers.
- Exact stack rules from `ossensor::init_module` to each init entry and
  from each entry to its callback, checked by `stack-budget-test`.
- No schema change. No `dict`, `desc` or row moves.

## 0.1.8, 2026-12-02

- Step 6 of section 11. The CoreS3 logger collect runs a `static constexpr`
  module table of `pmsa003`, `m5_imu`, `ltr553`, `axp2101`, `bm8563` and
  `ft6336`, in `firmware/esp-idf-cores3/bringup/sensor_modules.h`. The
  M5Unified reads move to `m5_sources.h` and keep their order. The logger and
  `Hooks::collect` keep their signatures, and `PmsSnapshot` moves to
  `pms_snapshot.h` so the host fixture can include it.
- The old collect lives on as the test reference in
  `tools/cores3_collect_reference.h`, and a row equality fixture in
  `telemetry-contract-test` compares rows and bus read order against a fake
  M5Unified in `tools/host_fakes/cores3_m5/`. Two golden rows written out
  by hand and a SHA-256 pin of the reference keep a paired edit from
  passing.
- No schema change. No `dict`, `desc` or row moves.

## 0.1.7, 2026-11-18

- Display hints and the setup manifest of
  [decision 0003](../decisions/0003-metadata-driven-apps.md) (#184). The
  vendored stac-opensensor schemas and registry move to `07a4f21`, whose
  template schema carries the setup manifest.
- A module column may author `title`, `opensensor:title_i18n`,
  `description`, `opensensor:description_i18n`, `opensensor:decimals`,
  `opensensor:group`, a default `opensensor:scale` and
  `classification:bitfields`. A class may author `title`, `description` and
  `color_hint`. A bitfield needs a `bitmask` column, bits that do not overlap
  and fit the column width, and class values that fit the bit length.
- Every template column carries `opensensor:decimals`, authored or else
  `firmware.decimals`. A named scale is copied from the vendored registry into
  the template `opensensor:scales`, and its unit must equal the column unit.
- A board gains `primary`, a `physicalMeasurement` column written to the
  template `opensensor:primary`, and `setup`, `settings` and `config_keys`,
  written to the template `firmware` block. Catalog steps carry no keys, board
  steps must, and every declared key is used. A step or section may carry
  `label` and `label_i18n`, and a board step must carry `label`. The setup
  catalog is name, location, mobility, site, wifi, pairing and lan. The
  settings catalog is location, site, wifi, pairing, lan, bonds and `sensor`,
  the sensor identity card. Key names refuse the reserved
  prefixes and secret parts, and no key is a dotted prefix of another. All three boards set `primary`, `setup` and
  `settings`, Waveshare lists `sensor`, and none declares `config_keys` yet.
- `desc` moves on every board. `dict`, `telemetry_fields.inc` and
  `shipped.lock` do not move.

## 0.1.6, 2026-11-17

- `tooling.flash_bytes` accepts 8 MiB (8388608) as well as 16 MiB
  (16777216). The backup, restore and flash helpers read the exact size from
  the registry instead of a fixed 16 MiB, and `tools/check_idf_target.py`
  holds one partition layout per capacity. NVS and otadata keep their offsets
  in both. This prepares a board with 8 MiB flash, no board uses it yet.
- A widened enum on an optional field is a patch under section 7. No `dict`,
  `desc`, `shipped.lock` or row moves.

## 0.1.5, 2026-11-09

- The board schema gains an optional `tooling` object (#141). It carries
  the host tool facts of a board, the short alias, the app variants with the
  `board.json` folder first, the backup prefixes, the 16 MiB flash size, the
  PSRAM mode, required sdkconfig lines and the required and forbidden build
  components. `tools/boards.py` requires it on every
  `firmware/esp-idf-*/*/board.json` and fails closed when it is missing or
  wrong. Both boards set it.
- A new optional field is a patch under section 7. No `dict`, `desc`,
  `shipped.lock` or row moves.

## 0.1.4, 2026-10-27

- Step 5 of section 11. The Waveshare logger collect runs a `static
  constexpr` module table of `pms5003t`, the waveshare identity module,
  `max17048` and `battery_health`, in
  `firmware/esp-idf-waveshare-sim7670g/logger/sensor_modules.h`. The logger
  and `Hooks::collect` keep their signatures.
- `os_sensor_module.h` adds `ossensor::Writer`, tied to one module's
  `Column` enum, with typed writes checked against the board field type at
  build time, runtime writes that skip
  `kNoSlot`, and a `[[nodiscard]]` `init_module`. Section 10 documents them.
- The old `apply_pms`, `apply_gauge` and `apply_battery_health` leave the
  Waveshare contract header. They live on as the test reference in
  `tools/waveshare_collect_reference.h`, and a row equality fixture in
  `waveshare-contract-test` compares both.
- Under the 0.1.3 reserved id scan, `integer`, `counter`, `number` and
  `init_module` are now reserved module ids too.
- No schema change. No `dict`, `desc` or row moves.

## 0.1.3, 2026-10-27

- Step 7 of section 11. `pixi run plugin-new-board <board.json>`
  (`plugin_contract.py --write-board`) writes `telemetry_fields.inc`,
  `telemetry_semantics.inc`, `telemetry_classes.inc` and a first
  `shipped.lock` for a new board. It refuses when any of them exists, when
  the slug is taken, when a cross rule fails or when the path is not a
  `firmware/esp-idf-*/*/board.json`, and it writes nothing then. A failure
  mid write removes the files that run created.
  The files are frozen afterwards under Option A.
- `plugin-contract-test` writes the section 9 weather board into a temp
  copy and proves its rows and lock pass the gate. No real board is added.
- The orphan header scan covers headers directly under `modules/` and in a
  folder with no manifest left. `pixi run plugin-headers` removes an orphan
  only when it starts with the generated preamble, and fails on any other.
- Module ids that `os_sensor_module.h` declares in `ossensor`, such as
  `detail` and `resolve`, plus `ossensor`, `std`, `telemetry` and
  `oslogger`, are reserved.
- `sensor-module-test` resolves a module column at index 0.
- No schema change, so the schemas stay under `v0.1.0/`. No board file,
  header, lock, `dict` or `desc` moves.

## 0.1.2, 2026-10-27

- Step 4 of section 11. The gate generates one C++ header per module
  manifest, `<id>_module.h` beside its `module.json`, for the six shared
  modules and the five board local modules. `system` has none, because the
  logger fills its columns by name.
- Each header has `kProcedure`, a `Column` enum with the column names
  verbatim, `kColumns` in manifest order, a `Segment` enum and
  `kColumnSegments` with the segment of each column, `kStatusColumn` and the
  `kStatus` constants when the module names a status column, and an error
  only `InitError` when the manifest lists `init_errors`.
- The headers are checked in. `pixi run plugin-contract` fails on a
  missing, stale or orphan header, and `pixi run plugin-headers` rewrites
  them.
- `firmware/common/logger/src/os_sensor_module.h` adds `ossensor::Module`,
  `ossensor::init_error` and the `consteval` `ossensor::resolve`. A second
  `resolve` form takes the selected segments and maps columns of other
  segments to `ossensor::kNoSlot`, so a board can ship only `max17048.core`.
  No board includes it yet.
- `pixi run sensor-module-test` compiles the headers against both boards'
  field tables and proves a missing name stops the build.
- No schema change, so the schemas stay under `v0.1.0/`. No board file,
  `dict` or `desc` moves.

## 0.1.1, 2026-10-27

- Optional release `baseline` in the lock schema, with `reason`,
  `migration` and `segments`. A baseline is per segment. Such a release may
  edit only the shipped segments it lists by module and segment id, it must
  edit each one it lists, and every other shipped segment keeps the old
  rule. Its `migration` names a mobile migration notes heading that starts a
  line, and that entry names the release dict. A patch per section 7, so the
  schema stays under `v0.1.0/`.
- The Waveshare lock gains its first baseline release for the gauge
  validity token rename (#28).

## 0.1.0, 2026-10-27

- Module, board and lock schemas under `v0.1.0/`, with refs into the vendored
  stac-opensensor v0.1.0 schemas.
- `status` names the status column only. Its codes are that column's
  `classification:classes`.
- Board `class_subsets` lists the classes a board ships for a column.
- Examples `examples/bme280.module.json` and `examples/weather.board.json`.
- Manifests for the logger segments, six shared sensor modules, five board
  local modules and both boards. They reproduce today's CoreS3 and Waveshare
  board files byte for byte, so `dict` and `desc` do not move.
- `shipped.lock` per board at today's `dict`. A lock absent at the base
  branch prints a notice instead of passing silently.
- `tools/plugin_contract.py` and `pixi run plugin-contract-test` in
  `pixi run gate`.
