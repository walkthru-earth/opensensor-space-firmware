# Host tools

Run these scripts through pinned `pixi` tasks; `pixi.toml` names the task and
`docs/shared/development.md` explains setup. `tools/host_fakes/` enables pure
C++ contract tests and cannot prove behavior on a physical board.

| Need | Tool / gate |
| --- | --- |
| Parquet footer/writer and reader compatibility | `parquet-test --sanitize`, `inspect_parquet.py` |
| Native GEOMETRY column and the `geo` footer key through the real writer, read by PyArrow and DuckDB | `geoparquet-test` |
| Footer reader and Iceberg DataFile metrics | `reader-test` (ASan + UBSan, crafted footers, fuzz loop) |
| File size, footer share and host encoding or compaction variants | `size-survey`, `size-survey-test` |
| Host compactor prototype (#136). Reads the dated Hive tree with explicit `hive_types`, writes one sorted LZ4_RAW Parquet V2 file per board and month or day under a separate prefix with the device field ids, a `thing_id` column (field id 1001) and UTC kept as `TIMESTAMP(MICROS, UTC)`, checks rows, content hashes, types and codecs, never overwrites and never touches sources. `measure` is the raw against compacted reader benchmark, `ducklake` runs DuckLake on copies in scratch and needs the network once | `compact compact|verify|measure|ducklake`, `compact-test --sanitize` |
| Root, year and month Catalogs of a store, with their README.md and AGENTS.md. `stac_spec.py` fetches stac-opensensor at the commit in `contract_copies.json`, and `upload_catalog.mjs` runs its catalog host job. Change a rule there, never here. Dry run by default, only `--upload` changes the store | `upload-catalog`, `upload-catalog-test` |
| Telemetry dictionary, units and validity | `telemetry-contract-test --sanitize` |
| BLE/LAN archive and framing | `archive-sync-test`, `test_ble_sync.py` |
| Protocol 3 wire codec through the shipped Python client, advert bytes, BYE, DIAG and ABORTED golden frames, the LAN `FrameRing`, BLE notify credits and link auth gates | `ble-sync-test`, `ble-advert-test`, `disconnect-test`, `frame-ring-test`, `ble-policy-test` |
| Read only LAN client `opensensor_client/` for outside developers, against a fake board that takes its numbers from the firmware headers, with mutants. `wire.py` is the one Python copy of the read side numbers, `ble_sync.py` imports it. Keep the package on the standard library, typed and free of imports from `tools/`, and never add a request that writes | `client-test` |
| Router/local/public NTP order and H3 privacy geometry | `network-time-test`, `location-test`, `config-test`, `control-sync-test` |
| The pinned embedded-h3-location library for host tests. `tools/h3_library.py` clones the tag in `firmware/common/location/idf_component.yml` once per commit into `${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/embedded-h3-location/<commit>/`, checks that the `dependencies.lock` of every app in the board registry names the same commit and that its vendored H3 matches `manifest.json`, and compiles it. `location-test` covers the res 8 policy and checks all 676 uppercase pairs against the ISO list in `fixtures/location/iso_alpha2.txt`, `h3-polygon-test` the real `os_h3_alloc.cpp` hooks over the heap fake in `host_fakes/h3_alloc`, cleanup, the whole globe and a mutant per `nonzero_alloc_size` call | `location-test`, `h3-polygon-test`, `python tools/h3_library.py` |
| The pinned embedded-sensor-codecs library for host tests (#17). `tools/sensor_codecs_library.py` clones the tag in `firmware/common/sensors/idf_component.yml`, or fetches the full commit it names before a release, once per commit (a later tag at a cached commit is fetched into the same folder, a clone is checked before it is renamed to its commit, a cached folder holding another commit is cloned again, `component-pins-test` covers all three) into `${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/embedded-sensor-codecs/<commit>/`, checks that the `dependencies.lock` of every app in the board registry names the same commit, and gives the include flag and `pms_frame.cpp` to the harnesses. `tools/test_sensor_codecs.py <name>` builds one driver test against it | `pms-frame-test`, `pms-wake-test`, `ltr553-test`, `max17048-test`, `sen6x-test`, `component-pins-test`, `python tools/sensor_codecs_library.py` |
| GNSS SIMCom `CGNSSINFO` dialect, fix to H3 cell, freshness, the per row location source rule and no file split on a GNSS cell (no receiver or UART proof) | `gnss-test` |
| Shared numeric rows, UTC helpers, archive wire primitives and the shared CRC-32 in `os_crc32.h` (table loop and ROM routine builds) | `common-test` |
| STAC File Item builder (#142) per board against the pinned stac-opensensor fixtures and schemas, the shared bounded JSON writer with `format_real()` against JavaScript number text, and the streaming SHA-256 against NIST examples and Python hashlib (host build only, no PSA Crypto proof) | `stac-item-test`, `json-test`, `sha256-test` |
| STAC Thing Collection builder (#145) against the pinned stac-opensensor `buildCollection`, `latestFile`, schemas and checks.mjs rules (`portolanErrors` included), with source mutants (host build, the uploader calls it, off on every board) | `stac-collection-test` |
| Room left in the documents of every board (#292). The largest Collection, README.md, AGENTS.md, File Item and footer, with the template bytes of the image and the longest owner texts, must stay 10 percent under their limit. A synthetic board with 128 columns (`wide_board.py`) goes through all of them, and 129 is refused by CMake and by the board contract. The largest Parquet footer at 40, 88 and 128 columns (`test_footer_capacity.cpp`) fits `telemetry::footer_capacity()`, the buffer of the CrowPanel history restore | `document-room-test` |
| Collection README.md and AGENTS.md renderer (#144) against the pinned portolan.mjs `renderCollectionReadme` and `renderCollectionAgents` byte for byte and a port of `markdownErrors`, with source mutants (host build, the uploader calls it, off on every board) | `stac-markdown-test` |
| Checked serial readback, fetch and bounded capture, send a command on cue over the one port open. `parquet_device.py`, and `capture_serial.py` without `--reset`, keep DTR and RTS on, since an open with both off restarts a [native USB board](../docs/shared/development.md#opening-a-native-usb-port). `capture --reset` restarts it on purpose and loses rows still in memory, so flush first | `parquet_device.py`, `capture_serial.py --send-on`, `capture-serial-test` |
| Footer rebuild for a quarantined `.partial` from its page headers and the board field table, PLAIN or DELTA_BINARY_PACKED integer pages, output in a separate directory and checked by PyArrow and DuckDB | `rebuild-partial --board waveshare --out <dir> <files>`, `rebuild-partial-test --sanitize` |
| Power cut cycles at the write, footer and rename stages, per boot loss account, baseline SHA-256 manifest and compare (owner bench only, tests use a fake port) | `bench-power-cut run|analyze|manifest|compare`, `bench-power-cut-test` |
| Discharge run curve of `battery_mv`, SOC, CRATE and `battery_health_state` against UTC as SVG, with power-critical closes and reboot loop small files per boot from serial or LOG_TAIL logs, overlapping polls joined, logs oldest first (owner bench, #61 item 1, tests use a generated run) | `analyze-discharge <files> --log <log> --out <dir>`, `analyze-discharge-test` |
| Full-flash backup publication (offline fake esptool) | `backup-test` |
| The `chip`, `flash-id`, `mac` and `efuse` wrappers run only `chip-id`, `flash-id`, `read-mac` or `summary` with connection options, and refuse any other command or option before esptool starts (fake python) | `esp-read-test` |
| Native FAT mount root and archive directory creation | `logger-directory-test` |
| Storage worker units on host fakes. Queue and wakeups, watchdog supervisor, persisted codec, STATUS formatter, UTC rotation, LIST_SINCE ring, walk and the NVS `osflash/copies` count, SD space governor, OPEN CRC cache, SD DMA buffer, archive reset, UART provisioning and ring only radio diagnostics | `logger-work-queue-test`, `logger-watchdog-test`, `logger-codec-store-test`, `logger-status-test`, `logger-rotation-test`, `logger-list-since-test`, `storage-governor-test`, `crc-cache-test`, `sd-transfer-buffer-test`, `logger-archive-reset-test`, `logger-provision-test`, `debug-log-test` |
| The whole logger on host fakes (`logger_run_fakes/`). The real `os_logger.cpp` with the real config and hooks of each board writes files over a clock correction, a stalled worker and missed deadlines, and the CrowPanel chart reads them back. Checks each column the logger fills, the field ids, `clock`, `sensors`, `health`, the self test field and the refusal to start with a missing column, then breaks each of those lines (`--verbose` names the check that caught it) | `logger-run-test` |
| Per-file C++ dialect and source path map of an SDK fixture build, and every fixture entry point calling it without swallowing its exit | `check_idf_target.py --compile-dialect <build>`, `compile-dialect-test` |
| Each board telemetry app built from two checkout paths gives the same images (SDK, one CI leg per board) | `repro-paths-check <board> [variant]`, `repro-paths-test` |
| Native SDK and affected board builds | `idf-setup`, `cores3-build`, `waveshare-build [logger|diagnostic]`, `crowpanel-build`, `epaper397-build` |
| ESP-IDF Python venv holds exactly the hashed set in `tools/idf-python`, refresh after an SDK or Python change | `idf-python-check`, `idf-python-lock`, `idf-python-lock-test` |
| Shared e-paper UI (`firmware/common/epaper_ui`) on the host. Pages, charts, history, the settings popup and its NVS blob with the v1 and v2 migrations, sleep and pairing screens, profiles, rotation, auto rotation jitter and flat cases, the refresh policy, and sha256 goldens of the CrowPanel's 400x300 r0 frames in English plus four in Arabic. The Arabic strings are checked for baked glyphs and fit at every size class. No colons, semicolons or em dashes in panel copy. Previews go to the ignored root `artifacts/epaper-ui-preview/<size>/r<deg>/`, the Arabic ones under `ar/`. Fonts are baked from the vendored Inter and the check fails when `fonts_compact_gen.cpp` or `fonts_large_gen.cpp` is stale | `epaper-ui-test`, `epaper-ui-preview`, `epaper-fonts`, `epaper-fonts-test` |
| The two e-paper drivers against a fake SPI bus, GPIO, clock and heap. Traces of every transfer, pin and delay for full, fast and partial updates, windows at a transfer block edge, rotation, sleep and a fault at every transfer and BUSY wait, compared with the drivers of `3a45bf5`. Also the shared `frame_stream.h`, what each driver holds in internal memory and PSRAM, failed allocations, `busy_ms()`, `drawn()` and mutants. `--baseline <panel>=<folder>` checks the hashes against an older driver | `epd-bus-test` |
| SDK compile fixtures for shared connectivity and logger, no board target, C++ dialect check only. They need ESP-IDF, so the gate skips them | `connectivity-build-test`, `logger-build-test` |
| Bench only `parquet bench-stall` image, parser bounds and default-off guard | `OS_BENCH=stall cores3-build` or `waveshare-build logger`, `logger-bench-stall-test` |
| DELTA integer switch (#135), default-off guard, both builds through the real writer, bench image for #61 | `logger-encoding-test`, `OS_BENCH=delta cores3-build` or `waveshare-build logger` |
| Shared sensor drivers on fake buses | `pms-frame-test`, `ltr553-test`, `max17048-test`, `sen6x-test` |
| Plantower warm-up from the last wake (#39). The shared rule in `pms_status.h` fed frame by frame, the first frame keeps the boot wake, a silence over the stale limit is a new wake, the exact 30 s edge, zero stamps and int64 extremes. The board paths (CoreS3 `pms_status_of`, Waveshare `take_frame` and `indicator_state`) are in the board contract tests | `pms-wake-test`, `telemetry-contract-test`, `waveshare-contract-test` |
| Battery health states, thresholds, debounce, settling and the boot Low or Critical tie | `battery-health-test` |
| Uploader SigV4 against the public AWS vectors, STS body and bounded XML parser, upload policy rules, targets and per kind requests (S3, GCS, source.coop, Azure SAS) with mutation proofs, append only ledger and the session on fakes (#81, #261). The mutations run in two halves | `upload-test`, `upload-mutations-test` |
| COREDUMP line once per saved core dump, NVS record and its read or write failures | `coredump-report-test` |
| Internal flash volume format once policy, the NVS `osflash/formatted` flag, the OS FLASH mount and ERROR lines (decision record 0004). The same task compiles the shared `fat_capacity()` helper against the stubs in `host_fakes/fat_capacity` and checks a failed query, free above total, an empty volume (free equals total) and a normal one | `flash-volume-test` |
| Flash fallback archive decisions (decision record 0004). The root for a new file, the flash reserve boundary, the verified copy back to the card and the LIST merge of the flash root | `logger-flash-fallback-test` |
| Board-declared LIVE keys and JSON formatting | `logger-live-test` |
| The one `opensensor` footer key, its pinned JSON bytes, string escaping, fail closed errors (missing field, range, overflow), sample period, row group cap, deployment and calibration ids, BLE name prefix and mDNS host, and a non AQ fixture board (no PMS, 30 s, `SL-`) read by PyArrow and DuckDB. A source check proves `begin()` runs `footer::check_config()` before any file work and logs `operation=footer-config` and returns false on failure, each rule proved by mutation | `logger-footer-test` |
| POWER STATE lines, one finalize per discharge, the report wake, emergency close outcomes, retry and pass lines | `logger-power-test` |
| Battery close stopping LIST, READ and slow peer waits, the Retry remount recheck | `archive-sync-test`, `wifi-link-test` |
| LIVE key set frozen per dictionary digest (`fixtures/live_keys/`) | `telemetry-contract-test`, `waveshare-contract-test`, `crowpanel-contract-test`, `epaper397-contract-test` |
| The four boards side by side (decision 0008). One host written file of each board opens in PyArrow and DuckDB, a glob over all four gives one type for each name, and names, types and field ids equal `registry/columns.json` | `four-board-files-test` |
| Footer per board built through `footer::build`, validated by `footer_contract.py` against the pinned stac-opensensor `footer.json` (Draft 7 with format checks), key set and order matched to the example, `dict` and `desc` matched to the headers, the `template.href` target published in `docs/shared/templates` with SHA-256 `desc`, a written file read back with exactly one key, the `geo` key checked against GeoParquet 2.0, `thing.board` equal to the template folder slug, and mutation proofs (stray key, number as string, wrong `desc`, missing field, free text board, short `boot_id`, bad `mobility`, rotation over 3600, extra member). Spec pinned at stac-opensensor `3e0b05687dfab94c673f75c763667bed745d9a9f` | `telemetry-contract-test`, `waveshare-contract-test` |
| Board template (#85) built by `board_template.h` from the FIELD, SEM and CLASS tables, checked against the checked-in `telemetry_template.h` and `telemetry_descriptor_digest.h`, with the display hints, scales, primary column and setup manifest of the module and board manifests added by `plugin_contract.hinted` (#184), validated against the pinned stac-opensensor v0.1.0 schemas in `stac_opensensor/` at `3e0b05687dfab94c673f75c763667bed745d9a9f`, setup manifest included. Regenerate with `--write-template`, which also rewrites the published copy and `index.json` in `docs/shared/templates` | `telemetry-contract-test`, `waveshare-contract-test` |
| Published board templates (#86) in `docs/shared/templates/<board>/<dict>.json`, the exact `kTemplateJson` bytes with no final newline, SHA-256 equal to desc, one file per current dict and no stale file, `index.json` (`templates` by dict, `by_desc` by desc) matching the headers, `--write` pruning anything else under the folder, `live_keys` in field table and LIVE fixture order, `-text` in `.gitattributes`, each check proved by mutation | `published-templates-test` (`published_templates.py [--write]`) |
| Plugin contract (#17). Module, board and lock manifests validated against `docs/shared/plugins/v0.1.0/` (Draft 7, refs into the vendored stac-opensensor schemas, format checks). Each board's segment list expands to FIELD, SEM and CLASS rows equal to its `telemetry_*.inc`, and to the published template columns, instruments, LIVE keys and unit labels. Board segment `overrides` (0.1.11, #292) rename or relabel a module column for one board, keyed by a column of that segment, a renamed column takes LIVE key `""` unless the override gives one, a new name is unique on the board and no name of its own module, and every `valid_when` and `derived` reference from its module follows the rename. Every board column name is a C++ identifier (no keyword, no `__`) and not reserved in `telemetry::contract` (`field_count`, the shared contract functions, every lower case macro a board build defines from `tools/fixtures/reserved_macros/<board>.txt`, functions the board's own sources or the host contract tests declare or call unqualified) (0.1.12). `plugin-reserved-macros write <app> <build>` regenerates a board's macro file from its build with `-dM -E`, and each shipped board build runs its `check` mode. Cross rules for unique names, a property repeated only across procedures, unique LIVE keys, one LIVE key to one column across boards, at most `kColumnCeiling` columns and the `os_set_column_limit()` call of the board project, gates and derived columns, bitfields only on bitmask columns, one `physicalMeasurement` primary column, scales from the vendored registry with the column unit, and the setup manifest (catalog steps without keys, board steps with declared keys, every key used, no reserved prefix or secret part), and `setup_v` per board with the empty list at `0x63b0c442`. `shipped.lock` per board is append only, its newest `dict` is the SHA-256 of the raw `telemetry_fields.inc`, each release is named in the mobile migration notes, only a `baseline` release whose migration entry names its dict may edit a shipped segment, and only the segments its baseline lists, and every base branch entry (`origin/$GITHUB_BASE_REF` or `PLUGIN_CONTRACT_BASE`) stays byte identical. Each module manifest but `system` has a checked-in `<id>_module.h` beside it, generated by the gate and equal byte for byte. A missing, stale or orphan header fails, at any depth under `modules/`. The write path removes only an orphan that starts with the generated preamble and never overwrites a hand written file. Both write modes refuse a `board.json`, a module manifest, a header or a board file reached through a symlink at any part of its path below the repo root, before writing anything, headers open without following a link and a header with a second hard link is refused, and the check alone is unchanged. Every write, create and remove then walks from the root one folder at a time by directory descriptor with `O_NOFOLLOW`, so a folder swapped for a link after the check is refused, never followed (#258). Manifest reads still go by path, so a swap there can change what is checked but not where a write lands. Module ids that `os_sensor_module.h` declares in `ossensor`, plus `ossensor`, `std`, `telemetry` and `oslogger`, are reserved. Write mode for a new board writes its three `telemetry_*.inc` and a first `shipped.lock` once and refuses when any exists, the slug is taken or a cross rule fails. Each rule proved by mutation | `plugin-contract-test` (`plugin_contract.py`, `plugin-contract`), `plugin-headers` (`plugin_contract.py --write-headers`), `plugin-new-board` (`plugin_contract.py --write-board`), `plugin-reserved-macros` (`plugin_contract.py --reserved-macros`) |
| Generated module headers and `os_sensor_module.h` (#17 step 4). Each board's module headers compile against its real `telemetry::contract::kFields`, `ossensor::resolve` equals the column positions the gate expands, each `Column` value is its `kColumns` index, and the example `InitError` builds a `Module` table that writes a `Row`. A module column the board lacks and an unknown name each stop the build, proved by negative compiles. The write helpers (#17 step 5) skip `kNoSlot` and past-the-row slots, `Writer` compiles unselected columns to nothing, a write of the wrong type, a write of another module's `Column` and a dropped `init_module` result fail to compile | `sensor-module-test` (`test_sensor_module.py`) |
| CoreS3 row equality (#17 step 6). The module table in `sensor_modules.h` with the reads in `m5_sources.h` and the old collect in `cores3_collect_reference.h` give byte identical rows and the same M5Unified read order, against the fake in `host_fakes/cores3_m5/`, for every PMS status and the re-wake after a silence, every IMU mask, the light flags, power read failures with every charge state, RTC and touch. Both collects must give two hand written golden rows, and the test pins the SHA-256 of the reference | `telemetry-contract-test` |
| Waveshare row equality (#17 step 5). The module table in `sensor_modules.h` and the old collect in `waveshare_collect_reference.h` give byte identical rows for every PMS status, gauge read failure and sensor identity, with one gauge read per row | `waveshare-contract-test` |
| Waveshare SEN63C and SPS30 bring-up (#292). `sensor_bringup.h` on the fake sensors and clock of `waveshare_sensor_bus.h`, absent, valid, value gates, error latch, loss, silence, fan cleaning, warm reboot, wrong model and old SPS30 firmware. The fake fails on a command the board must not send, such as 0xD002 to the SEN63C | `waveshare-contract-test` |
| Pinned URIs (#89). `kDictionaryUri` (also the template describedby href) and `kTemplateHref` in each board `telemetry_contract.h` are raw GitHub URLs at a full 40 hex commit that is an ancestor of HEAD, and the bytes at that commit hash to `dict` and `desc`. A main, branch or tag URL, a short sha, a commit absent or off HEAD, wrong bytes and a shallow clone each fail, proved by mutation on a scratch repo, and `pinned_uri.h` static_asserts are compiled with the same URLs. `pin-uris` pins each URL to the commit that last wrote its bytes, dictionary first, and refuses an uncommitted change to any file it reads or writes (pinned files, digest headers, `telemetry_template.h`, `telemetry_contract.h`). PRs that move dict or desc land with a merge commit, everything else squashes | `pinned-uris-test` (`test_pinned_uris.py`), `pin-uris` (`pinned_uris.py --write`) |
| desc pre-build header check and post-build check that the app image holds the template bytes and their NUL, run by `build-idf-board.sh` | `check_board_template.py <board dir> [--build <dir>]`, `board-template-check-test` |
| Column semantics, classes and derived tables against the FIELD tables, each defect proved by a negative case | `column-semantics-test` |
| Formatting and static diagnostics, no board-name `#if` in `firmware/common` (`check_board_conditionals.py`), no product BLE name prefix literal in shared code or host tools (`check_name_prefix.py`), no hook in the allocations of other tasks (`check_allocation_hooks.py`), no retired AQ wire, NVS, Kconfig, serial, CMake, build variable, manifest, SDK cache, pixi, board component, logger source or common source file name outside history (`check_retired_names.py`, #93, #111) | `fmt-check`, `lint`, `board-conditionals-test`, `retired-names-test` |
| Copies of outside contracts (stac-opensensor and GeoParquet). `contract_copies.json` names each copy, its commit and its SHA-256. The check fails on a changed, missing or unlisted copy, a `PROFILE.md` link at another commit, a listed document that does not name the commit as often as its entry says, or a STAC fixture that differs from the same contract file. No network, so it cannot see that upstream moved. Move the copies with `contract-copies-update`, see [the steps](#update-the-stac-opensensor-copies) | `contract-copies-test` (`contract-copies` prints the list) |
| Versions in current docs match the code (#111). The root README status table has one row per board with its `kFirmware` version, `kSchemaName`, `kDictionaryVersion` and FIELD count. In the root README and AGENTS.md, `docs/README.md`, `development.md`, the common README and each board's app README, app AGENTS.md and `docs/boards/<slug>/README.md`, every firmware identity, schema or dictionary name, column count, ESP-IDF version and bold M5Unified, M5GFX, mDNS, led_strip, embedded-h3-location or LZ4 version matches its source. Dated history is never read. Each claim kind is proved by mutation | `version-drift`, `version-drift-test` |
| Sign app images with the owner key in `secrets/` (owner machine only, never CI), verify them and write SHA256SUMS. Tests use throwaway keys in a temp dir | `release-sign --out <dir> <app.bin>`, `release-sign-test` |
| Tag release workflow keeps least privilege per job, no credentials, cache or secrets, the push tag gate, `--draft`, the existing release guard, the tag pattern, `SOURCE_DATE_EPOCH` and the identity check per board, each rule proved by mutation | `release-workflow-test` |
| A release image names the tag as its app version, matches its build project, pinned ESP-IDF and ELF, and holds only the board `kFirmware`. Writes `<asset>.identity.json`. The release workflow runs it per board with `SOURCE_DATE_EPOCH` at the commit time | `release-identity --board <b> --app <app> --build <dir> --expect-version <tag> --out <json>`, `release-identity-test` |
| First flash image of a factory board (#45). `make` merges the bootloader, partition table, otadata and app of one board build into Intel HEX with no gap bytes, writes its `.sha256` and proves layout, checksums, board and no settings, secret or build path. `write` (the `first-flash` task) uses the Python API of the pinned esptool. In one session with no reset it refuses a board that holds OpenSensor, takes the full backup, compares the whole flash with it by on chip MD5 and only then erases and flashes. `pixi run restore --mac <mac>` writes a backup only to the board with that MAC, checked and written in one session. The test builds a fake output from each `partitions.csv` and runs `write` on a fake esptool with a real flash image, port and MAC per board | `first-flash-image make\|check`, `first-flash`, `first-flash-test` |
| Nothing under `secrets/`, no PEM, PGP or PuTTY private key header, no raw DER private key and no key store name in the index, the changed working tree or untracked files that are not ignored, run by `lint` | `secrets-check`, `secrets-check-test` |
| Full host gate, same entry point as CI | `gate` (`tools/gate.sh`, add new host test tasks to its list) |
| CI shards of the gate. `--shard N/M` runs shard N of the M shards in `tools/gate_shards.txt`, balanced by CI seconds. Every run refuses a task in no shard or two, a line naming no gate task, a line that is not `<shard> <task> <seconds>` with a shard of 1 or more, an empty shard and an M that is not the file's shard count, and the CI matrix must list every shard. Put a new task in the lightest shard | `gate --shard N/M`, `gate-shards-test` |
| CI image size table from `idf.py size --format json2`, absolute sizes with a warning when the baseline is malformed | `size_report.py`, `size-report-test` |
| App image share of the smallest app slot in the board `partitions.csv`, fail closed over the budget in the tool | `ota-slot-check --label --partitions --build`, `ota-slot-check-test` |
| Chunked LAN OTA rules (contiguous chunks, slot size cap, chip and project match, SHA-256 before the boot switch, abort on any owner error), the slot generation lookup, stale owner and last seen decisions `ota_lan.cpp` calls (source checked, proved by mutation) and the boot self test verdict and mark plan, host built with sanitizers | `ota-transfer-test`, `boot-self-test-test` |
| Serial core dump readback that prints without memory and keeps no raw dump on the host, even on a failed decode. The partition stays unless `--erase`, which clears only the coredump partition after a good read. Hardware only, never in the gate | `coredump-read <board> <checked-port> [variant] [--erase] [--dry-run]`, `coredump-read-test` |
| Static task stack worst case, xTaskCreate name and stack size cross check in every `#if` branch, linker section budgets per image and a task scrub frame that must cover the subtrees it names plus a margin (`stack_budget.json`, #172). Pointer calls follow reviewed `indirect` rules, at most `indirect_depth` per path. An `exact` rule lists every value a constant table pointer can hold, the board sensor module table behind `module.collect` and the `Sources` reads behind each module (#254). Its calls use no depth. `--check` fails and `--write-budgets` refuses when a pattern of any rule matches nothing, unless the image lists it in `unmatched`, and `--check` fails for a pointer call with no rule, or with no reason in `no_target`. `under` limits a rule to the calls below a function and `impossible` drops a call the source rules out. The test plants a frame of the whole board budget in each module entry, in each `Sources` read from the entry that calls it and in each `Module::init`, and fails unless the committed rules see it. Every `.collect` and `.init` must name a function defined in the board `sensor_modules.h`. Prebuilt calls come from `objdump -d`, kept only where the decode is in step with the code the function entry reaches, and decoded again from a branch target that lands inside a listed instruction (#277). The ELF symbols pick the function behind a called name, ROM frames come from the SDK's ROM ELF, and a reachable function with no frame fails unless `no_frame` gives a reason (#297). A `dispatch` rule names every linked caller that hands a function to ipc, the event loop, `esp_timer`, the LAN or the upload task, and each function it hands over. A missing one fails, except a timer set through the OS table of the Wi-Fi library, which is listed by hand. `--write-unmatched --image` writes the `unmatched` list of a new board, and findings come grouped with what to do. A `skip` rule is printed as NOT COVERED, and the reserve is the sum of `reserve_parts` | `stack-budget [--check] [--path] [--all] [--write-unmatched --image <board>/<variant>]`, `stack-budget-test` |

- Never write eFuses or format SD; flash writes require the root `AGENTS.md`
  safety sequence and an explicit checked serial port. Only one process owns
  a serial port at a time.
- `owner-pin` and provisioning output are secrets. Do not retain them in logs,
  artifacts, fixtures, tests or documentation. Keep LAN tokens in ignored
  artifacts and never print them. `ble_sync.py` reads the token only from
  `--token-file`, never from argv where `ps` shows it, prints it masked, and
  `token --save` writes the file with mode 0600. The save walks each folder
  without following a link (a root owned system link such as `/tmp` on macOS
  excepted), and parser errors redact a leftover `--token` value. `set`
  reads the secret values (`wifi.psk`, `ble.pin`, the `up.` secret keys) from
  `@prompt`, `@env` or `@env:NAME` to keep them off argv, where `ps` and the
  pixi task banner would show them. `@prompt` refuses a terminal that cannot
  hide input. An empty value is refused naming the key. A name after `@env:`
  that is not a variable name is refused, and no message repeats that name,
  since it may be the secret pasted by mistake. A literal value is accepted
  but gets no such protection, so direct anything secret through the
  directives.
  `test_ble_sync.py` proves
  each rule, and that `fetch` refuses a device declared size over the 32 MiB
  serial cap and any CHUNK past the asked window.
- Global `ble-sync` options and the sub command arguments share one argparse
  namespace. A sub command argument with a global dest replaces the global
  value, as the file name of `fetch` once did with `--name`. `test_ble_sync.py`
  parses every sub command and refuses that.
- `LIST` names two kinds of file, a `.parquet` and the STAC sidecar `.json`
  of a dated Parquet (#143). A tool that reads a radio listing checks names
  with `parquet_device.safe_archive_name`, sorts with `archive_order` so each
  sidecar follows its Parquet, and never treats a `.json` as a data file.
  `ble_sync.py` stores a sidecar only when its id, collection, href, size,
  SHA-256 and row count match the Parquet already saved beside it. A sidecar
  the device refuses on `OPEN` or `READ`, or with a wrong size, CRC, shape or
  content (`FileError`, `SidecarError`), is not stored. `sync` goes on with
  the other files, lists it under `sidecar_failures` in `manifest.json` and
  exits 1. A rerun into the same `--out` checks every file again and keeps the
  old report as `manifest-<n>.json`. A failure the rerun does not reach stays
  on the report. A lost link, a broken frame sequence or a bad Parquet stops
  the sync at once and writes no manifest. The serial `parquet list` carries
  Parquet files only, so the serial tools keep `safe_name`.
- Write paths refuse symlinks before they write and protect the leaf with
  `O_NOFOLLOW`, an exclusive create or an atomic replace. `plugin_contract.py`
  also walks every folder from the root by descriptor, so a folder swapped
  for a link after the check is refused (#258). Two tools keep a residual
  window there, accepted on purpose. `parquet_device.publish_new` (used by
  `export_parquet.py` and `ble_sync.py`) checks PyArrow and DuckDB reads of
  the temporary file by path, or a sidecar against its saved Parquet, before
  it links the file into place, and `release_sign.py` hands its output path to espsecure, a separate process
  that opens by path. A descriptor walk cannot cover either step. Both write
  into an output folder the owner picks on the owner machine, and a local
  user who can rename folders there can already change the files once the
  tool exits, so the window gives that user nothing new.
- The board list is every `firmware/esp-idf-*/*/board.json`, read by
  `tools/boards.py` (#141). Tools and board scripts take the alias, the footer
  slug or the backup prefix and never name a board themselves. The registry
  fails closed on a missing, malformed or duplicated `board.json` and on an
  unknown name. `boards-test` fails when `pixi.toml`, `ci.yml`, `release.yml`
  or `tools/stack_budget.json` list a different board set.
- Keep host fixtures deterministic. Record actual hardware evidence only in
  the relevant board's `bench-verified.md` with date, image hash and limits.

- `.github/workflows/ci.yml` runs `pixi run gate` as one job per shard of
  `tools/gate_shards.txt` and the board image builds on every pull request. Keep the gate free of tasks that need hardware, Bluetooth,
  a LAN peer or the SDK. Each gate task is bounded by `OS_GATE_TASK_TIMEOUT`
  (300 s), and the gate fails if a pixi `*-test` task is missing from its list,
  except the two SDK fixtures `connectivity-build-test` and `logger-build-test`.
  The check only matches a key at line start written as `name-test = ...`, so
  keep that form for every new task.
  `CI result` is the only required check, so a new CI job must join its
  `needs` list, see `docs/shared/development.md#required-checks`.
- Firmware builds use the pinned native ESP-IDF wrapper and exact managed
  component pins. Host tests remain in Pixi. Never introduce an Arduino build
  route or infer physical native behavior from fixture compilation.

## Update the stac-opensensor copies

The schemas, registries, profile text and STAC test fixtures here are copies
from [stac-opensensor](https://github.com/walkthru-earth/stac-opensensor).
Never edit them by hand. A change goes into that repository first, and one
command brings it here.

You need Node and a checkout of stac-opensensor.

The update runs code. `npm ci` installs packages, and the command then runs
them with the scripts of the commit you name, all with the rights of your user.
Use only a commit from the main branch of the official repository. The command
refuses any other commit, but it cannot check what `npm ci` installed.

1. Get stac-opensensor and install what its scripts use.

   ```sh
   git clone https://github.com/walkthru-earth/stac-opensensor ../stac-opensensor
   npm ci --prefix ../stac-opensensor
   ```

   If you already have it, run `git -C ../stac-opensensor fetch origin` and the
   `npm ci` line.
2. Print the full id of the newest commit on its main branch. Use a commit from
   main, because the command refuses one of a branch or a fork.

   ```sh
   git -C ../stac-opensensor rev-parse origin/main
   ```
3. On a new branch of this repository, run the update with that id.

   ```sh
   pixi run contract-copies-update ../stac-opensensor <commit>
   ```

   It lists each file it changed. When it refuses, it says why and changes
   nothing. If it stops in the middle, run the same command again and it
   finishes the update. To go back instead, look at `git status`, then use
   `git restore -- <file>` for each changed or deleted file and
   `git clean -f -- <file>` for each new one. Name only files of the update,
   because both commands drop your own edits.

   It refuses when a file of yours is in a template folder of the fixtures.
   Move that file away first.
4. Read the lines about `dict` and `desc`. If it warns that `desc` would move,
   ask the owner before you go on.
5. Read `git diff`, then run the checks.

   ```sh
   pixi run contract-copies-test
   pixi run gate
   ```

   A failing STAC test often means that the firmware builder needs the same
   change as the upstream script.
6. Open a pull request that names the old and the new commit.

To check that the copies are still right, run step 3 with the current commit
from `pixi run contract-copies`. It must say that nothing changed.

`tools/stac_opensensor_draft` is not part of the command either. It holds
`fixtures/upload-targets.json` of the open draft
[stac-opensensor#44](https://github.com/walkthru-earth/stac-opensensor/pull/44),
which proposes `up.public_endpoint` (#336). A pull request with a file in that
folder must not merge. When the draft is on main there

1. run the update above with the new commit of main,
2. copy `fixtures/upload-targets.json` of that commit to
   `tools/stac_opensensor/fixtures/`, list it under the first source in
   `contract_copies.json` and point `GOLDEN_TARGETS` of `test_upload.py` and
   `test_stac_markdown.py` there,
3. delete the draft folder, its source and `DRAFT` in
   `check_contract_copies.py`.

When you add the commit to another file, add the file and the number of
mentions to `named_in` in `contract_copies.json`. The GeoParquet copy is not
part of the command. Copy that file, its commit and its hash by hand.
