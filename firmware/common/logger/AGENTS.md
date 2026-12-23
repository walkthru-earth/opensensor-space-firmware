# Shared opt-in logger runtime

OSLogger owns the monotonic sampling deadline, command queue and single archive
worker for consumers that opt into this native ESP-IDF component. A board supplies a measurement
contract, acquisition callback, mounted filesystem and optional bus/RTC hooks.
The native runtime preserves the established logger contract; board pin/peripheral
initialization and each board's schema/provenance remain in its own trial.

- Never include a board trial, M5Unified or a board filesystem/controller initializer here. Storage is already
  mounted and capacity callbacks borrow the board's filesystem instance.
- Preserve the `parquet` NVS namespace, its `thing` string key (owner decision
  31, 2026-10-26, the old `station` key stays unread) and its `codec`
  u8 key (Parquet codec value, 0 or 7). A missing or unreadable `codec` boots
  LZ4_RAW and logs why. It is never erased, and only a codec command rewrites
  it. The `slots` blob beside them is the record of used file names (record 0007).
  Never erase it and never reuse the key. The old `boots` key stays unread.
  Radio initialization belongs to OSConnectivity; retain its shared
  identity and protocol contract.
- Only the worker accesses the filesystem after startup. Acquisition and RTC
  callbacks run only on the main task through begin/poll; a host clock command
  must enqueue an RTC request rather than performing hardware IO on the worker.
- Preserve 10-second monotonic sampling on every board (the
  `Config::sample_interval_ms` default, which `begin()` rejects unless
  `cadence::valid_sample_interval()` passes), absent-field/type-safe runtime setters,
  no stored row before setup or a real anchor (the PSRAM hold queue of
  `os_logger_hold.h` dates rows taken before the first anchor and a reset drops
  them, decision record 0005, and its label slots keep labels only, #260), visible drop/deadline/error counts, and immutable
  finalized files. Keep 90-row RAM batches (`cadence::kMaxBatchRows`), rows per
  group from `cadence::rows_per_group()` for the rotation window, the
  eight-row-group writer bound (`kMaxRowGroups`) and fsync after each row group.
  Cadence rules stay pure in `os_logger_cadence.h`; `.partial` files are preserved/quarantined rather
  than repaired or deleted. Do not imply power-cut durability from normal resets.
- File names come only from `os_logger_slot_names.h` and are read only through
  `data_name::parse`. `NameFiles::publish` in `os_logger_name_files.h` is the only
  code that renames a finished data file. It saves the name record first and
  renames second. Keep file name decisions in that header, where the host test runs
  them, and not in `os_logger.cpp`. Never add a
  second name form, never take a number from a store answer, and never rename
  or delete a file whose name does not parse. Boot quarantine takes only an
  `own_partial()`.
- Task priorities: board task `kBoardTaskPriority` (2) < `parquet-sd` worker
  (`Config::worker_priority`, 3) < `os-lan` (4). The worker stack stays in
  internal RAM because it writes NVS. `poll()` prints `DIAG tasks` stack
  high-water marks and `DIAG heap` (internal, DMA, PSRAM free, minimum and
  largest block) 60 s after begin, then hourly, and at once on the serial
  `parquet mem` command, which `poll()` answers itself without the worker.
  The minimums add the lowest free size of each heap region, which need not
  happen at the same moment, so they read at or below the real low.
  Never hook allocations to get closer, that code runs on the stack of any
  task and overflowed `ipc0` (#297). `check_allocation_hooks.py` refuses it.
  Append new fields at the end of those lines. A task stack change updates
  `tools/stack_budget.json` (`pixi run stack-budget --write-budgets`).
- The worker is a task watchdog user (`CONFIG_OS_LOGGER_WORKER_WDT`, 60 s).
  A radio LIST runs as bounded `ArchiveSession::step()` calls from the worker
  loop, one per pass after samples and commits. Never walk a whole tree for a
  radio request in one call.
  Any new loop or walk on the worker calls `stamp_heartbeat()` per entry, and
  any new blocking board hook is stamped on both sides. Writer code stamps only
  after confirmed progress, never before a call that may hang. Keep the
  supervisor decision and boot-loop guard pure in `os_logger_watchdog.h`, and
  the start and apply steps in `os_logger_watchdog_apply.h` behind injected
  task watchdog and timer interfaces. The timer callback only wraps the IDF
  calls, and every arm or panic switch it applies has an unwind path. See the README section Worker watchdog.
  The bench only `parquet bench-stall` command stays inside
  `#if CONFIG_OS_LOGGER_BENCH_STALL` (default n), set only by
  `tools/idf-bench-stall-sdkconfig.defaults` through `OS_BENCH=stall`.
- Integer encoding (#135). `CONFIG_OS_LOGGER_DELTA_INTEGERS` (default n)
  reaches `Writer::begin` only through `os_logger_encoding.h`. Never turn it on
  in a shipped `sdkconfig.defaults` before decision record 0002 records the
  #61 measurement. `parquet_columns.h` and `tools/rebuild_partial.py` read
  DELTA_BINARY_PACKED integer pages (#229), so a board that decodes its own
  files needs no build stop. `OS_BENCH=delta` builds the bench image.
- Flash fallback (decision record 0004). Each new file takes its root once at
  create, from `archive_target::choose()`, and keeps it through finalize,
  sidecar and quarantine. Never move an open file between roots. Copy back
  runs only in an idle worker pass with the card Ready, no LIST and no
  emergency close, one chunk per pass with the bus lock and a heartbeat, from
  the PSRAM `FlashDrain`. It deletes a flash file only after a verified
  identical copy and never deletes to make room. ERASE_ARCHIVE stays card only.
  Copy back lives in `src/os_logger_copy_back.cpp` (#215) and reaches worker
  state only through `copy_back::worker` in `os_logger.cpp`. One walk fills the
  sorted `copy_candidates::List` in PSRAM, and every flash commit that
  finalizes or fails, a conflict set aside, a cancel, a mount and a wait clears
  it, so the next step walks again.
- `upload_port::service_task()` runs at the top of every worker pass and
  starts or deletes the upload task (#297). It touches no file and never waits
  for a transfer.
- Upload jobs (#144, decision record 0006). `src/os_logger_upload.cpp` is
  the only logger code the upload task calls. It holds one job slot (plan,
  read, record or render) that the worker runs in an idle pass, after the
  LIST step and before copy back, never while a LIST or a copy back is in
  progress. A job opens one folder or file at a time, under the bus lock,
  and stamps the heartbeat per entry and chunk. The ledger append is `a+b`
  with a torn tail fix, then fflush and fsync, and the ledger lives on the
  card under `upload/ledger/<8 hex id>/`, one folder per destination. A finalize, a copy back and a remount call
  `upload_port::finalized`, `copied_back` and `mounted`. With
  `CONFIG_OS_UPLOAD_ENABLE` off every entry point is a no op.
  `src/os_logger_upload_config.cpp` holds the `up.` config in PSRAM, runs
  its NVS and `/flash/osup/` CA writes on the worker and answers pages 8 to
  12. `src/os_logger_upload_render.cpp` keeps the uploaded extent of the
  current ledger in NVS `osup/ext` and renders the Thing Collection, README.md and AGENTS.md. A
  record saves its extent there before its ledger line, so a reset between
  the two leaves the file to upload again and loses no extent.
- Never seek backward from the end or the current position (`SEEK_END` or
  `SEEK_CUR` with a negative offset) on a FatFs file opened for writing
  without checking its size first (#297). ESP-IDF `vfs_fat_lseek` adds the
  offset to the size or position and hands `f_lseek` the result as an
  unsigned position, and `f_lseek` on a file opened with `FA_WRITE` grows the
  FAT chain to reach it, so `-1` on a 0-byte file grows it to 4 GiB on FAT32.
  A read only file is clipped at its size instead. Read the size with
  `fseek(file, 0, SEEK_END)` and `ftell`, then seek with `SEEK_SET`.
  `pixi run upload-test` scans every C and C++ file under `firmware/common`
  and the board trees `firmware/esp-idf-*`, skipping their `build*` and
  `managed_components` folders. It fails on an `fseek`, `fseeko` or `lseek`
  from `SEEK_END` or `SEEK_CUR` (or the numbers 2 and 1, in parentheses or
  a cast too) with an offset that is not a zero literal, and on a direct `f_lseek` to anything but 0 or the
  file's own `f_size`. A `seek-size-checked` comment (a comment, never a
  string) that says why the size is safe allows one such call. It covers only the next seek call and must
  sit at most two lines above it, so put it right before the call.
- The Thing id loads through `thing_id::load_or_create()` in
  `os_logger_thing_id.h` (#225). It writes only when the key is not found and
  never rewrites a value that failed to read or to match the format. A fault
  prints the stage and the `esp_err_t` and calls the optional
  `Hooks::thing_id_fault`, so each board shows it.
- The STAC sidecar (#142) is opt in through `Config::stac_columns`. The worker
  writes `<file>.json` only after the Parquet rename, through
  `<file>.json.partial`, fsync and rename, and never replaces an existing one.
  A sidecar failure logs one `PARQUET STAC result=failed` line, removes its own
  partial and never touches, blocks or deletes the Parquet file. Its state and
  the H3 tracing stay in PSRAM. The SHA-256 comes from the finalize CRC read,
  never a second read. See the README section STAC File Item sidecar.
- Battery power policy stays pure in `os_logger_power.h`,
  `os_logger_emergency_close.h` and `firmware/common/power`.
  `report_battery()` runs on the main loop and only logs, calls the optional
  `power_shed` hook and raises the emergency close intent. Only the worker
  runs the close, at the top of each pass or after a transfer stops at a
  data frame checkpoint, never from a timer, ISR or the main loop. Only Ok or
  external power re-arms it. A critical entry also pauses recording until
  that re-arm (#167). The paused rows are not stored, held or counted as
  dropped, and LIVE, STATUS and the `battery_low` notice go on. That pause
  is the only way a power state may stop rows. Never reset or sleep from a
  power state.
- The SD space governor never deletes. A full card pauses and alarms; space
  returning or a successful probe resumes. Keep its logic pure in
  `storage_governor.h`; boards only supply the free, cluster, remount and presence hooks.
- Startup archive scans must not print each filename. Retain a bounded summary
  so offline startup does not depend on a USB reader draining archive output.
  Explicit serial `parquet list` still emits entries and its END marker. It
  is refused while a radio `LIST` job runs, since the FATFS lock budget covers
  one walk. Keep the job's worker decisions pure in `os_logger_list_job.h`,
  and never start a periodic remount while a `LIST` job runs.
- Boot self test (#40). `Config::self_test_field` must hold a valid value,
  the SD card must be ready and BLE started before `self_test_deadline_ms`
  (180 s). The deadline applies at the first evaluation at or after it, where a
  check still pending fails the test and a check already passing does not. A
  null `self_test_field` skips the sensor check, and a name that is not a
  board field fails it. Once decided, the logger calls
  `ossync::ota::confirm_running_app` first, then prints one SELFTEST line with
  the result and the mark. Keep the verdict pure in
  `firmware/common/src/boot_self_test.h`.
- `Hooks::gnss_fix` is optional and runs on the main loop once per row. It
  also runs on the storage worker for GET_CONFIG page 1 `location.gnss_cell`,
  so it must be safe from any task, as `gnss::latest()` is, and is never
  called from an ISR. It copies the newest H3 fix and never blocks or touches
  the receiver UART. A
  board without a receiver leaves it null, so a moving Thing writes location
  nulls. The per row source rule lives in `firmware/common/gnss`.
- `os_sensor_module.h` is the sensor module API. Generated `<id>_module.h`
  headers include only standard headers, and a board module table includes
  both. `system.module.json` is the
  `system` module manifest for logger owned columns, which gets no generated
  header. See `firmware/common/sensors/AGENTS.md`.
- Board metadata must describe its hardware honestly. PMS5003T has four particle
  bins and ambient temperature/humidity; do not synthesize CoreS3-only bins.
- Copy the location settings at acquisition into the queued sample. Every
  published cell is H3 res 8 (#139), `published_cell()` decides it.
  Split batches/files when cell or declared country changes.
  File metadata comes from the file's first sample, never current settings at
  finalization. Preserve nullable location fields before explicit provisioning;
  raw GPS and a discarded finer H3 cell must never enter storage or logs.
- `parquet owner-pin` is physical serial-only and bypasses DebugLog. Never
  expose its response through BLE/LAN, CONFIG JSON, LOG_TAIL, boot output or
  retained host captures. `parquet wifi-profile` likewise writes only directly
  to the physical UART. `parquet config-hex` must reuse common SET_CONFIG
  validation/actions and emit only secret-free acknowledgements/allowlisted
  error keys; never log raw command bodies or decoded credentials.
  `config-hex`, `erase-archive` and `factory-reset` take the device PIN,
  checked by `os_logger_pin_gate.h` with its count in RTC_NOINIT memory,
  never NVS. Never print the PIN in a reply (#171).
  No secret enters the FreeRTOS command queue, whose slots keep their bytes
  after `xQueueReset`. A serial line that names a secret verb goes to
  `serial_secret` and a SET_CONFIG to `control_secret`
  (`os_logger_secret_slot.h`), and the queue gets a marker only. The slot
  values sit in PSRAM, attached by `attach_psram()` before the worker starts,
  so they add no internal DRAM next to Wi-Fi and NimBLE. The worker
  serves the slot and `release()` wipes it, also after an archive erase drops
  the marker and right before a factory reset restarts. A producer fills a
  slot in place with `put_with()`, never through a stack copy. The factory
  reset order lives in `os_logger_factory_reset.h` and its device steps in
  `ResetSteps`, and no step may remove a file outside `/flash/osup/`. The poll() line buffer, the decoded `ControlRequest` and every
  stack copy are wiped with `wipe_bytes` from `firmware/common/src/os_wipe.h`,
  the one wipe helper. Never write another volatile wipe loop.
  `logger-provision-test` pins every wipe and release site, and
  `privacy-test` checks the helper, the gate, the slot and the salted
  `device_id`.
  `parquet get` builds its `PARQUET DATA offset=` lines with
  `serial_export::data_line()` (`os_logger_export.h`) and writes them with
  `opensensor::console::write`, never `oslog`, so archive bytes stay out of
  the log ring and LOG_TAIL. `pixi run logger-export-test` checks the format
  against `tools/parquet_device.py` and pins the console path.
- The compile fixture is generic ESP32-S3 with no M5 libraries. Compilation is
  not a board measurement. Host/board contract tests and real readback belong to
  the consuming trial's gates and board bench record.
