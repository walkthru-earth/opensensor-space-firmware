# Time and setup gate Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Boards store rows only with a real UTC anchor and only after first setup, hold undated rows in PSRAM and date them when the first anchor of the boot arrives, and report why they wait through one notice set shown on screens and sent to phones.

**Architecture:** Two new pure headers (`os_notices.h` for the notice bits and priority, `os_logger_hold.h` for the packed PSRAM ring) carry the logic and get host tests. `os_logger.cpp` wires them into `collect()` and `poll()` on the main task, so only the main task touches the ring. `device_config` gains `setup_pending()`. Screens read `oslogger::notices()`.

**Tech Stack:** C++23 on ESP-IDF 6.1.1, clang host tests through `tools/host_cxx.py`, pixi tasks, `tools/gate.sh`.

**Spec:** `docs/shared/decisions/0005-record-only-with-time-and-setup.md`

## Global Constraints

- Hold bound: 24 hours (`CONFIG_OS_LOGGER_HOLD_HOURS` default 24) and `CONFIG_OS_LOGGER_HOLD_MAX_KIB` default 4096.
- Held row widths: Int32 and Float 4 bytes, Int64 and ByteArray (packed geometry point) 8 bytes.
- Setup done = `!setup_needed(location) && setup_record().version != 0`.
- Notice bits, never reused: bit 0 `setup_needed`, bit 1 `storage_stopped`, bit 2 `time_needed`, bit 3 `hold_full`. Priority was that order, the final review moved `hold_full` above `time_needed` (bits unchanged).
- STATUS stays at most 480 bytes (`ble::kMaxJson`), new key `nt` as u16, `buf` adds held rows.
- No heap in hot paths. The ring is one `heap_caps_calloc` in PSRAM at `begin()`, freed on the main task after the drain.
- `std::expected` and `[[nodiscard]]` for new fallible functions, no `.value()`, designated initializers, `std::span`.
- No em dashes, colons or semicolons in user facing copy on screens.
- Existing `unsynced/` files are never deleted. LIST, LIST_SINCE and readers keep serving them.

## Review Focus

- A hold drain while the worker queue is full must keep order and lose nothing. Test `drain_keeps_order_across_partial_enqueues`.
- An anchor arriving while setup is pending must not create held rows. Test in logic via `hold::admit()` returning `Skip` when not recording.
- A label change (new cell) during the hold must keep each row's own labels. Test `labels_follow_each_row`, including a fifth distinct label evicting the oldest rows.
- Ring wrap with drop oldest must count drops exactly. Test `full_ring_drops_oldest_and_counts`.
- STATUS widest case with `nt` must stay within 480 bytes. Update `logger-status-test` widest assertion.

---

### Task 1: Notice set

**Files:**
- Create: `firmware/common/src/os_notices.h`
- Create: `firmware/common/logger/tests/test_notices.cpp`, `tools/test_notices.py`
- Modify: `pixi.toml` (task `notices-test`), `tools/gate.sh`

**Interfaces:**
- Produces: `namespace opensensor::notice`, `enum class Notice : std::uint8_t { SetupNeeded = 0, StorageStopped = 1, TimeNeeded = 2, HoldFull = 3 }`, `struct Set { std::uint16_t bits; constexpr void raise(Notice); constexpr bool has(Notice) const; constexpr bool empty() const; }`, `constexpr std::optional<Notice> top(Set)`, `constexpr std::string_view english(Notice)` (short screen text), `constexpr std::string_view key(Notice)` (`"setup_needed"` style, for serial lines).

- [ ] Test: `top()` of `{SetupNeeded, TimeNeeded}` is `SetupNeeded`, of `{}` is nullopt, `raise` is idempotent, bit values equal `1 << n`, every `english()` is non empty and holds no `:` `;` or em dash.
- [ ] Implement, run `pixi run notices-test`, commit.

### Task 2: Hold ring

**Files:**
- Create: `firmware/common/logger/src/os_logger_hold.h`
- Create: `firmware/common/logger/tests/test_hold.cpp`, `tools/test_logger_hold.py`
- Modify: `pixi.toml` (task `logger-hold-test`), `tools/gate.sh`

**Interfaces:**
- Produces: `namespace oslogger::hold`.
  - `struct Layout { std::array<std::uint8_t, telemetry::kMaxColumns> width; std::size_t fields; std::size_t record_bytes; }`, `[[nodiscard]] constexpr Layout layout(std::span<const telemetry::PhysicalType> types)`. Record = 1 label byte + ceil(fields/8) validity bytes + packed values.
  - `[[nodiscard]] constexpr std::size_t capacity(const Layout&, std::uint32_t hours, std::uint32_t sample_ms, std::size_t max_bytes)` returns min(hours*3600000/sample_ms, max_bytes/record_bytes).
  - `template <typename Sample, std::size_t Labels = 4> class Ring` over caller memory, `Ring(const Layout&, std::span<std::byte> storage)`. `void push(const Sample&)` (drops oldest when full, evicts oldest rows when a fifth distinct label set arrives), `[[nodiscard]] bool front(Sample&) const` unpacks into a zeroed sample with labels, `void pop()`, `size()`, `dropped()`, `full()`. Labels compared with `same_file_labels`.
- [ ] Tests: `round_trip_all_widths` (Int32, Int64, Float bit exact, invalid fields stay invalid and zero), `full_ring_drops_oldest_and_counts`, `labels_follow_each_row`, `capacity_respects_both_bounds` (CoreS3 widths 28 Int64, 43 Int32, 11 Float, 1 ByteArray at 10 s and 4096 KiB gives 8640), `drain_keeps_order_across_partial_enqueues` (pop only after a successful enqueue stub).
- [ ] Implement, run `pixi run logger-hold-test`, commit.

### Task 3: Setup pending rule

**Files:**
- Modify: `firmware/common/runtime/src/device_config.h`, `device_config.cpp` (page 1 `thing.setup`), `firmware/common/logger/src/os_logger.cpp` (advert bit), `tools/test_device_config.cpp`

**Interfaces:**
- Produces: `[[nodiscard]] constexpr bool setup_pending(const LocationSettings&, const SetupRecord&)` and `[[nodiscard]] bool setup_pending()` reading the live settings. `setup_needed` stays as the location half.
- [ ] Test in `test_device_config.cpp`: a fixed Thing with a cell and record `{0,0}` is pending, with `{1,0}` is not, a moving Thing with `{0,0}` is pending, page 1 reports `"setup":1` in the first case.
- [ ] Switch page 1 and the advert bit to `setup_pending()`, run `pixi run device-config-test` (or the task that builds it), commit.

### Task 4: Logger wiring

**Files:**
- Modify: `firmware/common/logger/Kconfig`, `src/os_logger.cpp`, `src/os_logger.h`, `src/os_logger_status.h`, `src/os_logger_status.cpp`, `tools/test_logger_status.py` or its cpp

**Interfaces:**
- Consumes: Tasks 1 to 3.
- Produces: `opensensor::notice::Set oslogger::notices()` (any task), STATUS `nt`, `buf` = worker buffered + held.
- Behaviour:
  - `begin()` after `seed_clock_from_rtc()`: when no anchor, allocate the ring in PSRAM at `capacity()`, halving down to 1 hour on allocation failure, log `PARQUET HOLD state=ready rows=N bytes=B`. No ring when the RTC dated the boot.
  - `collect()`: when `setup_pending()`, publish LIVE and STATUS, store nothing. Else stamp clock fields only when anchored and the ring is empty, enqueue as before. When not anchored, or the ring still holds rows, push to the ring.
  - `poll()`: when anchored and the ring holds rows, stamp each front row with the current anchor (same five clock fields as `collect()`), enqueue, pop only on success, stop at the first failure. Empty ring after an anchor frees it and logs `PARQUET HOLD state=drained rows=N dropped=D`.
  - Ring drops add to `dropped`.
  - Notices: setup from `setup_pending()`, storage from `logging_stopped_reason` non empty, time from no anchor, hold_full from ring full.
- [ ] Update the status test widest case for `nt` 65535 and assert length <= 480.
- [ ] Build CoreS3 (`pixi run cores3-build`), commit.

### Task 5: Screens

**Files:**
- Modify: `firmware/esp-idf-cores3/bringup/main.cpp` (footer shows top notice in yellow), `firmware/common/epaper_ui/include/epaper_ui/ui_model.h` (`Status::notices`), `strings.h`, `src/strings.cpp` (en and ar for the four notices), `src/pages.cpp` (header clock slot shows the top notice while one is active, status page row), both e-paper `logger/main.cpp` (feed `oslogger::notices()`), epaper ui host test.
- [ ] Extend `pixi run epaper-ui-test` with a render of each notice at every size class that checks the text fits, run, commit.

### Task 6: Docs, identity, gate

**Files:**
- Modify: `docs/shared/time-and-location.md`, `telemetry-pipeline.md`, `ble-sync-protocol.md` (STATUS `nt`, `buf`, advert bits 0 and 6), `mobile-migration.md`, `decisions/README.md`, root `AGENTS.md`, `firmware/common/logger/AGENTS.md`, each board `telemetry_contract.h` `kFirmware` bump.
- [ ] `pixi run gate`, build all four boards, commit.
