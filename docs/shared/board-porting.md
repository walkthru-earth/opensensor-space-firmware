# Porting an ESP32-S3 board

The [firmware epic](https://github.com/walkthru-earth/opensensor-space-firmware/issues/6) uses
board-neutral services in `firmware/common`. A board adapter owns pins,
controller initialization, power, mount policy, measurements and capabilities.
Extend hooks or configuration for a new capability. Never branch on a board
name inside common code or include a sibling trial.

Sensor modules and boards are declared as versioned manifests, gated against the board files. See [Sensor plugins](plugins/README.md).

## Logger hooks and capabilities

The source contracts are [`os_logger.h`](../../firmware/common/logger/src/os_logger.h)
and [`sync_service.h`](../../firmware/common/connectivity/src/sync_service.h).
Descriptors, identity strings and callback contexts must outlive the services.

| Interface | Board supplies | Ownership and limits |
| --- | --- | --- |
| `oslogger::Config` | Static field dictionary, schema/dictionary identities, digest, firmware, `created_by`, acquisition metadata and archive roots. Optional sample period (`sample_interval_ms`, 10 s default), `deployment_id` and `calibration_id` (`unknown` default) and a required BLE name prefix (`OS-` on both boards) | Required runtime fields and types are in the [adapter contract](../../firmware/common/logger/README.md#adapter-contract). Measurements remain null when unavailable. Benchmark output stays outside synced archives. Check the [shared caps](../../firmware/common/README.md#shared-caps-a-new-board-must-check). The phone finds boards by the GATT service UUID or a prefix it knows |
| `Hooks::collect` | Sensor acquisition into a zero-initialized row | Main loop only. The runtime supplies clock, identity and standard counters |
| Storage hooks | `storage_total_bytes`, `storage_used_bytes`, `storage_free_bytes`, `storage_cluster_bytes` | Worker only with bus lock held. Free-space failure returns false and unknown cluster size returns zero |
| `Hooks::storage_remount` | Optional unmount/remount of the board-owned card | Worker only with bus lock held and no file open. Never format. Without this hook automatic remount recovery is unavailable |
| `Hooks::storage_present` | Optional card status check, SD CMD13 through `opensensor::storage::card_answers()` | Worker only with bus lock held, about every 5 s while the card may take rows. Never touch the filesystem. False moves the card to retry, so a pulled card stops showing as logging before the next batch commit (#165). Without this hook a pulled card is found only at the next write |
| `Hooks::lock_bus`, `unlock_bus` | Both callbacks or neither | Borrow an existing bus mutex or let OSLogger create one. Complete display DMA before releasing a shared bus |
| `Hooks::rtc_read`, `rtc_write` | Optional UTC-second read/write with validation and verified write readback | Main loop only. Reject unset, invalid or voltage-low RTC data. Without RTC, UTC stays null until a real host/network anchor |
| `report_battery(state, mv)` | Optional battery state from `opensensor::battery::Monitor` in `firmware/common/power` | Main loop only, normally from `collect` or the PMIC poll. A PMIC board wraps the state in `with_external_power(state, vbus_good)`. Prints one `POWER STATE` line per change and raises one emergency close of the open file per discharge, run only by the storage worker with bounded retries. The critical entry also pauses recording with the `battery_low` notice. Only ok or external power re-arms the close and ends the pause, with `action=resume`. Never resets or sleeps. A board without a battery gauge does not call it |
| `Hooks::power_shed` | Optional load shedding on a battery state change | Main loop only, after the `POWER STATE` line. Default is no action. Must not block, reset or sleep |
| `Hooks::gnss_fix` | Optional newest GNSS `Fix` for moving Things, normally `opensensor::gnss::latest` | Main loop once per row, and the storage worker for GET_CONFIG page 1 `location.gnss_cell`. It must be safe from any task, never from an ISR. A fixed Thing ignores the fix for rows. Must not block. Without it a moving Thing writes location nulls. See [adding GNSS](#adding-gnss) |
| `start_links(display_detected)` | Actual display capability | Selects the first-boot pairing default. No display requires physical owner access to the per-device PIN |
| `Config::sync` | Optional `ossync::ServiceConfig` containing BLE/LAN options and command/sample queue depths | Shared defaults own ring/credit sizes, timeouts, link parameters and advertising policy. No board-name conditionals |
| Board sdkconfig defaults | Flash size, PSRAM mode, console, DFS, brownout detector and hardware-specific deltas | Use the shared SDK/connectivity defaults and pinned target checker. CoreS3 Quad PSRAM and Waveshare OPI PSRAM are different capabilities. Pin `CONFIG_ESP_BROWNOUT_DET`, its `CONFIG_ESP_BROWNOUT_DET_LVL_SEL_*` choice and `CONFIG_ESP_BROWNOUT_DET_LVL` both here and in board.json `tooling.sdkconfig`, so an SDK upgrade cannot move them (#167). `pixi run boards-test` fails a board that does not |

Mount storage before `begin(config, hooks, sd_mounted)`. Use the shared
[`archive_mount_config()`](../../firmware/common/src/fat_volume.h) and
[`archive_files.h`](../../firmware/common/src/archive_files.h) descriptor budget,
including four persistent archive readers. Answer the storage size hooks from
[`fat_capacity()`](../../firmware/common/src/fat_capacity.h), the shared
total and free query for a FAT mount path. A diagnostic line that prints the
raw `esp_err_t` may still call `esp_vfs_fat_info` itself, as the CoreS3
bringup `DIAG sd` line does, because the helper does not return that code.
Reserve the 4 KiB internal DMA SD
transfer buffer before radios and keep it for the whole boot, also when the
mount fails, so a card inserted later still mounts. Then call
`start_links(display_detected)` once and `poll()` on every main-loop pass.
A board that opts in with `CONFIG_OS_LOGGER_FLASH_FALLBACK` calls
[`mount_flash_fallback()`](../../firmware/common/src/flash_volume.h) after its
card setup. It prints the `OS FLASH mount` line through the callback the board
passes and returns `"/flash/output"` when the mount succeeded, which the board
sets as `Config::fallback_directory`. It returns null without the opt-in. The
helper mounts the `spiffs` data partition through wear levelling and formats it
at most once, recorded in NVS `osflash/formatted`. The logger counts the
files it copies back in NVS `osflash/copies`, see
[decision record 0004](decisions/0004-flash-fallback-archive.md).
OSLogger alone accesses files after startup. OSConnectivity alone initializes
radios, the LAN task writes sockets, and the NimBLE host sends BLE responses.

## Adding GNSS

GNSS is core location, not a plugin module. It adds no column, LIVE key,
manifest or dictionary change. The shared code lives in
[`firmware/common/gnss`](../../firmware/common/gnss/README.md) (pure parser,
fix-to-H3 and source rule) and `firmware/common/gnss_reader` (the UART task).
Only the pins, the UART number and receiver power stay in the board.

1. Add `../common/gnss` and `../common/gnss_reader` to the board
   `EXTRA_COMPONENT_DIRS` and `gnss_reader` to the board component
   `REQUIRES`. A board without a receiver lists `../common/gnss` only, because
   the logger needs it.
2. Fill one `opensensor::gnss::ReaderConfig` with designated initializers. Set
   a free `uart_port` (never the console or a sensor UART), the ESP `tx_pin`
   and `rx_pin` as wired on the exact PCB revision, the receiver `baud`, the
   `dialect` (`&opensensor::gnss::simcom_dialect()` for SIMCom modems) and an
   optional `power_on` callback with its `context`. Keep the default
   `reader_stack_bytes`, `priority` and `poll_period_ms` unless measured.
3. The power callback runs once on the reader task. It drives the receiver or
   modem supply on and returns true. It must never drive it off, and it must
   not touch strapping pins it does not own.
4. Call `opensensor::gnss::start(config)` before `oslogger::begin` and print
   `OS ERROR operation=gnss-start reason=<n>` when it fails. Logging continues
   without GNSS.
5. Set `.gnss_fix` in `oslogger::Hooks` to a function that calls
   `opensensor::gnss::latest(fix)`.
6. Add the `os-gnss` task to that image in `tools/stack_budget.json`, run
   `pixi run stack-budget --write-budgets --image <board>/<variant>`, then
   `--check`. Bump the board firmware identity and add a dated bench line
   once a real fix is seen.

A new receiver family, for example plain NMEA, is a new `Dialect` in
`firmware/common/gnss`, tested in `tools/test_gnss.cpp`. Board code and the
logger stay as they are. The Waveshare SIM7670G logger is the reference
example.

## Porting sequence

1. Add one justified native `firmware/esp-idf-<board>/` application with board
   docs, exact PCB revision, upstream wiring sources, pinned manifests,
   partition table and setup/build/flash wrappers. Keep source checks and bench
   results separate. Do not copy another board's GPIO or controller policy.
2. Register common component directories with CMake `EXTRA_COMPONENT_DIRS` and
   declare the required components. A logger uses
   `REQUIRES common sensors runtime logger stac upload`. `logger` itself
   requires `connectivity`, `location`, `power` and `gnss`, and a board with a
   GNSS receiver adds `gnss gnss_reader`. In the same `CMakeLists.txt` include
   `../cmake/os_column_limit.cmake` and call `os_set_column_limit()` with the
   board's `telemetry_fields.inc`, after the include of `project.cmake` and
   before `project()`. Step 3 writes that file. It sets the memory the board
   uses for its columns, see [Room for more sensors](#room-for-more-sensors). A board with a
   Plantower PMS module selects the model explicitly. Preserve each board's
   schema and provenance.
3. Add the board to the board registry, Pixi tasks and board contract
   fixtures. Build every existing board plus the new target using the
   [development gates](development.md#verification). A generic compile fixture
   never gets flashed. Write the board's `board.json` against the
   [plugin contract](plugins/README.md#writing-a-new-board-once), including its
   `tooling` object (#141). Pull sensors in as segments of the shared modules
   under `firmware/common/sensors/modules/` (`pmsa003`, `pms5003t`, `ltr553`,
   `sht20`, `max17048`, `battery_health`, `sen63c` and `sps30`) or of a
   board local module. When two modules define the same column name, give
   the second one a segment
   [override](plugins/README.md#segment-overrides) that renames it. A
   `system` segment takes no overrides. A board that renames passes the
   codecs `Rename` list to `resolve` in its `sensor_modules.h`. A sensor
   of a different model may share an `opensensor:property` with another, one
   column per procedure. `tools/boards.py` reads every
   `firmware/esp-idf-*/*/board.json`, so the build, flash, backup, restore,
   target check, lint, core dump, partial rebuild and template tools pick the
   board up with no code edit. Then add the `<alias>-build` and
   `<alias>-flash` Pixi tasks, the CI build, reproducible path and release
   legs, the
   `tools/stack_budget.json` images, with `exact` board task rules for the
   sensor module table and its `Sources` reads (#254), see
   [Stack check of a new board](#stack-check-of-a-new-board), and one `.clangd`
   fragment per variant that points at
   `firmware/esp-idf-<board>/build/<variant>`. `pixi run boards-test`
   fails until each of them lists exactly the registry boards. Run
   `pixi run plugin-new-board <path to board.json>` once. It writes the three
   `telemetry_*.inc` files and a first `shipped.lock`, and they are frozen from
   then on. Then follow [Contract and publish](#contract-and-publish).
4. Audit strapping pins, peripheral ownership, flash capacity, PSRAM, console
   and recovery. Before any physical write follow the full checked-port
   [identification and backup sequence](../../AGENTS.md#before-any-physical-flash-write).
   The backup, restore and flash helpers read the exact capacity from
   `tooling.flash_bytes`, which accepts 8 MiB and 16 MiB. Each capacity has one
   partition layout in `tools/check_idf_target.py`, and the board
   `partitions.csv` must match it. Extend the schema enum, `tools/boards.py`
   and that layout table deliberately for a different capacity. Preserve NVS identity,
   credentials, keys, types and partition offsets.
5. Qualify a small diagnostic, sensor byte contract, card logging and immutable
   readback on the exact board. Keep captures and image hashes in ignored trial
   `artifacts/` and owner copies in `exports/`. Record only observed results in
   that board's bench record. Host tests do not prove SD timing, coexistence,
   reconnect, power or durability. Add the board to the docs router and README.
   Add its row and command to [First flash](first-flash.md),
   `pixi run first-flash-test` fails without them.

## Stack check of a new board

The board build job runs `pixi run stack-budget --check`, which compares the
deepest call path of each task with its stack. Everything it knows about a
board is one entry under `images` in `tools/stack_budget.json`. Make that entry
in these steps. The key is `<board>/<variant>`.

1. Copy the image entry of the board closest to yours. Change `build`, and the
   file paths and function names in the `indirect` rules of the `board` task to
   your own. Set `stack_bytes` to the stack in your `xTaskCreate` calls. Remove
   every `measured` and `budget`, and set `unmatched` to `[]`.
2. Build the board.
3. `pixi run stack-budget --write-unmatched --image <board>/<variant>`
4. `pixi run stack-budget --check --image <board>/<variant>`. The findings come
   in groups, and each group says which file to change. Repeat until only `no
   budget` is left.
5. `pixi run stack-budget --write-budgets --image <board>/<variant>`, then
   `pixi run stack-budget-test`.

**What `unmatched` is.** All boards share one set of rules, and a rule names
functions by a pattern. A pattern that matches nothing is normally a mistake,
because a renamed function would leave the figure without a word. But a board
without a GNSS receiver has no GNSS functions. `unmatched` is the list of
patterns this image has no function for, and step 3 writes it. Read the list
once. Every name in it should be a part your board does not have. If you see a
function your board does have, its name changed, so correct the pattern and run
step 3 again. `stack-budget-test` fails when a pattern is unmatched on every
board.

A callback you give to the event loop, to `esp_timer` or to `esp_ipc_call`
needs its name in the `dispatch` rule of that task. The rules and what the
check cannot see are in [Task stacks](development.md#task-stacks).

## Room for more sensors

A new sensor adds columns, and columns need room in memory and in the
documents a board writes. Write the template first, with the contract test and
`--write-template` ([Contract and publish](#contract-and-publish), step 4). The
check reads the documents from it. `pixi run document-room-test` prints the room of
every board and fails when a document comes within 10 percent of its limit. It
uses the template bytes of the firmware image and the longest owner texts.

| Limit | Value | Room today | Over the limit |
| --- | --- | --- | --- |
| Columns | 128 on any board (`kColumnCeiling`) | Waveshare V2 has 88, CoreS3 81, the e-paper boards 39 | The build stops |
| `collection.json` | 16 KiB plus 960 bytes per allowed column (`collection_limit()`) | Fullest on Waveshare V2, 69 percent | No `collection.json`, `README.md` or `AGENTS.md` in the bucket |
| `README.md` and `AGENTS.md` | 24 KiB each (`kMaxMarkdownBytes`) | Fullest on Waveshare V2, 49 percent | The file is not written |
| Footer JSON | 8 KiB (`footer::kMaxJsonBytes`) | Fullest on Waveshare V2, 34 percent | No Parquet file |
| File Item | 435,024 bytes (`kMaxItemBytes`) | About 50 percent on every board | No Item for that file |
| LIVE JSON | 480 bytes (`ble::kMaxJson`), fixed by one BLE frame | 113 bytes left on Waveshare V2, 136 on CoreS3, 305 on the e-paper boards | The build test fails |

What two real sensor sets take.

| | SEN63C, 14 columns | SPS30, 12 columns |
| --- | --- | --- |
| `collection.json` | 15,134 bytes | 8,637 bytes |
| `README.md` | 1,371 bytes | 1,224 bytes |

A plain reading takes about 700 bytes in the Collection. A status column with
named codes or bits takes more, and that is why the SEN63C needs over 1,000
bytes per column.

Each column also costs memory. The rows that wait for a clock are kept for 24
hours, which takes 35 KB of PSRAM for a 4 byte column and 70 KB for an 8 byte
one. The row queue takes 72 bytes of internal RAM per allowed column. Check
`psram_min` in the `DIAG heap` line on the board after adding a sensor.

**A board needs no number for its own limit.** Its `CMakeLists.txt` calls
`os_set_column_limit()` with its `telemetry_fields.inc` before `project()`. The
call counts the columns and rounds up to 8, so a small board does not pay for a
large one. The rounded limit can be full, a new column raises it. `pixi run
plugin-contract` fails when the call is missing, and the board build checks
the number the compiler got.

When a check fails, do this.

- **A document is within 10 percent.** Raise the limit the message names. These
  buffers are in PSRAM.
- **More than 128 columns.** Raise `kColumnCeiling` in `parquet_writer.h` and
  `OS_COLUMN_CEILING` in `firmware/cmake/os_column_limit.cmake` together, to a
  multiple of 8. Raise `DEVICE_MAX_FIELD_ID` in `tools/compact_archive.py`
  too. The Item limit grows with it, so change its number in
  [ble-sync-protocol.md](ble-sync-protocol.md), `sync_codec.h` and
  `tools/parquet_device.py`. `document-room-test` names a tool that was
  missed.
- **LIVE has no room.** Give the new column no LIVE key. It is still stored.

The CrowPanel reads the footers of its own files again after a reset to fill
its history. That buffer follows the column limit too
(`telemetry::footer_capacity()`), so it needs no change.

Never lower a queue depth, the 90 row batch or the 24 hours of waiting rows to
make room.

## Contract and publish

After `pixi run plugin-new-board` the board has its field tables but no
contract yet. `pixi run plugin-contract` fails until the published template of
step 4 is in. It also refuses a slug another board uses (step 1) and a
`shipped.lock` release that `mobile-migration.md` does not name (step 6). The
host contract tests and `pixi run gate` check the other steps.
`pixi run stac-item-test` checks the File Item part of step 8. `pixi run stac-collection-test`
checks the shared Thing Collection builder, which every board runs for the uploader.
Use the Waveshare V2 files as the example.

1. Board slug. Pick one lowercase slug that matches `^[a-z0-9]+(-[a-z0-9]+)*$`,
   vendor first, such as `m5stack-cores3`. The vendored stac-opensensor
   `tools/stac_opensensor/v0.1.0/footer.json` enforces the pattern.
   `docs/shared/plugins/v0.1.0/board.json` and `tools/footer_contract.py` check
   it too, and `pixi run plugin-contract` refuses a slug another board already
   uses. The same slug names the footer `thing.board`, the folder in
   `docs/shared/templates/` and the folder in `docs/boards/`.
2. Board contract header. In the board `telemetry_contract.h` set `kBoard` to
   the slug, and set `kSchemaName`, `kDictionaryVersion`, `kFirmware` and
   `kCreatedBy`. Set `kDictionarySha256` in `telemetry_dictionary_digest.h` to
   `shasum -a 256 telemetry_fields.inc`.
   After the first board build run `pixi run plugin-reserved-macros write
   firmware/esp-idf-<board>/<variant> firmware/esp-idf-<board>/build/<variant>`
   and commit `tools/fixtures/reserved_macros/<slug>.txt`, the lower case
   macros no column may be named. The plugin gate fails without it, and each
   board build fails when it is stale.
3. Host tooling. The `tooling` object of `board.json` is the whole host side
   registration, `tools/published_templates.py` and `tools/pinned_uris.py`
   read the board from it. Write a board contract test like
   `tools/test_waveshare_contract.py`, add its `*-test` task to `pixi.toml` and
   list it in `tools/gate.sh`. The gate refuses a test task it does not list.
   Add the LIVE fixture `tools/fixtures/live_keys/<alias>.json`, named by
   `tooling.alias`.
4. Template. The contract test with `--write-template` builds the template
   through `tools/board_template.py`. It writes `telemetry_template.h` and
   `telemetry_descriptor_digest.h`, publishes
   `docs/shared/templates/<slug>/<dict>.json` byte exact and rewrites
   [`index.json`](templates/index.json). Then run `pixi run pin-uris` twice,
   with a commit after each run, as the
   [templates README](templates/README.md#regenerate) lists. `kDictionaryUri`
   and `kTemplateHref` end up as raw GitHub URLs at a full 40 hex commit of
   this repo. A template href may be any immutable URL whose bytes hash to
   `template.sha256`, and this repo is the canonical host. A catalog MAY mirror
   the file at `templates/<board>/<template sha256>.json`.
5. Footer fixture and gate. The board contract test builds a real footer
   through `footer::build` and checks it with `tools/footer_contract.py`
   against the vendored stac-opensensor `footer.json` and the GeoParquet 2.0.0
   schema. `thing.board` must equal the template folder slug, and `dict` and
   `desc` must equal the board headers. `pixi run published-templates-test`
   and `pixi run pinned-uris-test` check the published copy and the pins.
6. Mobile. Add a newest-first entry to [mobile-migration.md](mobile-migration.md)
   with the new board, `dict` and `desc`. An app build that supports
   [decision 0003](decisions/0003-metadata-driven-apps.md) shows LIVE for any
   template it has verified and reads labels, decimals, scales, the primary
   column and the setup steps from it. An older build still shows LIVE only
   for a reviewed board profile, so publishing a template alone does not turn
   LIVE on there. Set `primary`, `setup` and `settings` in `board.json`.
7. Upload. Set `CONFIG_OS_UPLOAD_ENABLE=y` in the board sdkconfig defaults,
   as every board does. Files go under the prefix the owner sets with
   `up.prefix`, so the board passes no prefix of its own. The
   [upload target](ble-sync-protocol.md#upload-target) contract has the rules.
   Measure the internal DMA minimum with an upload running before you claim it
   works, see #297.
8. STAC writer duty. Since OD-2026-11-04-D
   ([decision 0001](decisions/0001-standalone-thing-stac.md)) the board owns
   STAC writing. At finalize it writes a File Item sidecar `<file>.json` next
   to each dated `data_HHMM_` file, with the data href `./<file>.parquet`. The
   File Item writer is built in `firmware/common/stac` ([#142](https://github.com/walkthru-earth/opensensor-space-firmware/issues/142)), and a board opts in
   through `Config::stac_columns`. A dated file still gets no sidecar when the
   Thing id is empty, the rotation interval is not 600, 900, 1800 or 3600
   seconds, the file has no rows, a row has no UTC time, no row has an H3
   cell, a cell is not a valid resolution 8 cell, a fixed Thing file holds
   more than one cell, or the HHMM of the file name is not the start of the
   window that holds its earliest row. The logger prints
   `PARQUET STAC result=skipped` with the reason. A build or write failure
   prints `result=failed` and leaves the Parquet file as it is. Benchmark files get no sidecar. The decision
   also gives the board the Thing Collection, written from its own upload
   ledger, with the board as the only writer under `thing=<uuid>/` and owner
   only fields from setup config. The builder in `firmware/common/stac` runs
   for the uploader
   ([#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145)). Both writers follow the stac-opensensor PROFILE Writers and
   Canonical form sections. A new board measures the flash,
   internal RAM and PSRAM cost of the writer on that board. BLE and LAN sync
   list and serve the sidecar next to its Parquet ([#143](https://github.com/walkthru-earth/opensensor-space-firmware/issues/143)), and
   the uploader sends it after its Parquet ([#144](https://github.com/walkthru-earth/opensensor-space-firmware/issues/144)).
9. Builds. Build every existing board and the new one, `pixi run cores3-build`,
   `pixi run waveshare-build`, `pixi run crowpanel-build`,
   `pixi run epaper397-build` and the new board
   task, then run `pixi run gate`.
