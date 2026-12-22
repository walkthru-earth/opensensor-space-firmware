# 0005 Record only with a real time and after setup

| | |
| --- | --- |
| Status | Accepted 2026-12-15 by the owner, built on all four boards |
| Date | 2026-12-15 |
| Issue | Owner request of 2026-12-15, tracked on the pull request that builds it |
| Code | `firmware/common/logger/src/os_logger.cpp`, `firmware/common/logger/src/os_logger_hold.h`, `firmware/common/src/os_notices.h`, `firmware/common/runtime/src/device_config.*`, each board screen |
| Related | [Time and location](../time-and-location.md), [Telemetry pipeline](../telemetry-pipeline.md), [BLE sync protocol](../ble-sync-protocol.md), [0003](0003-metadata-driven-apps.md), [0004](0004-flash-fallback-archive.md) |

## Context

Until now every board recorded from its first sample. Rows taken before a
real time anchor had null UTC and went to `thing=<uuid>/unsynced/boot=<boot>/`
files, and a Thing that was never set up recorded too, with null location
columns (#147 said setup never blocks logging).

The owner asked on 2026-12-15 for three things.

1. No stored data without a true time, from the RTC, network time or a phone.
   No `unsynced` files.
2. No stored data before the first setup. A new device waits for setup.
3. The device says why it waits, on its own screen and to a phone nearby or
   on the same network, through one notice system that later notices reuse.

The owner then asked whether rows taken before the time arrives could be
dated afterwards when the board did not reset, and dropped when it did. They
can. Every row already carries `monotonic_us`, and `esp_timer` runs without a
break from boot to the next reset. The first anchor of a boot maps every
earlier instant of the same boot to UTC with the same arithmetic as later
rows, `utc = anchor_utc + (mono - anchor_mono)`. Only crystal drift over the
gap adds error, the same drift forward rows already carry.

## Decision

1. **Hold, then date.** While the boot has no anchor, each recorded row goes
   into a hold queue in PSRAM instead of the storage worker. When the first
   anchor arrives (RTC, SNTP, `SET_TIME` or serial `parquet time`), the main
   task stamps every held row with that anchor, in capture order, and hands
   them to the worker as normal dated rows. New rows queue behind the held
   ones until the queue is empty, so the order never changes. Then the queue
   memory is freed. Within a boot the anchor never goes away, so the queue is
   needed at most once per boot, and never on a boot the RTC dated.
2. **A reset drops held rows.** The queue lives in RAM only. A reboot, crash,
   brownout or power cut loses it, which is the owner's rule that undated data
   is never kept. Nothing undated is ever written to the card or flash, so no
   delete code exists and no file is ever rewritten.
3. **Bounded by time and memory.** The queue holds at most 24 hours of rows
   (`CONFIG_OS_LOGGER_HOLD_HOURS`, owner answer 2026-12-15) and at most
   `CONFIG_OS_LOGGER_HOLD_MAX_KIB` bytes. A held row keeps only the board's
   own fields, each at its Parquet width (4 bytes for Int32 and Float, 8 for
   Int64 and for the packed geometry point), plus a validity bitset and a
   label slot byte. The default 4096 KiB holds
   24 hours of CoreS3 rows (452 bytes) and of the e-paper rows (262 bytes). A
   Waveshare V2 row takes 492 bytes since it has 88 columns (#292), so that
   board sets 4160 KiB. `pixi run logger-hold-test` computes this for every
   registered board and fails when a wider row no longer fits 24 hours.
   When the queue is full the oldest held row drops, counted in
   `rows_dropped`, and the notice `hold_full` shows.
4. **No `unsynced` files from this release on.** Files that older firmware
   already wrote stay on the card and the phone archive. Nothing deletes them.
   Since [0007](0007-predictable-names-and-day-index.md) the board no longer
   lists or serves them.
5. **Setup gate.** A Thing records only when setup is done. Setup is done when
   the location rule of #147 holds (a fixed Thing has a cell, or the Thing is
   moving) and the phone wizard has written the setup record of decision 0003
   (`thing.setup_v` is not 0). Until then rows are sampled for the screen and
   LIVE but neither stored nor held. The advert `setup` bit and GET_CONFIG
   `thing.setup` follow the same rule, so the app opens its wizard. No new
   config key is needed, the app already writes the record when the wizard
   ends.
6. **Sequence keeps its meaning.** `sequence` still counts sample slots from
   boot. A recording that starts after setup or after a hold drop starts at a
   sequence above 0, as a missed deadline already does.
7. **One notice set.** `firmware/common/src/os_notices.h` names every notice as
   a bit with a fixed priority. The logger derives the set from its own state
   and boards may raise their own bits. Today's notices, highest first:
   `setup_needed` (not recording), `storage_stopped` (rows do not reach a
   file, card and flash fallback both unusable), `hold_full` (still no time
   and the oldest held rows dropping, from a full queue or a fifth set of
   labels), `time_needed` (rows held in memory). `hold_full` outranks
   `time_needed` because it only rises while `time_needed` is raised too.
   The set goes to
   - the phone as STATUS key `nt`, the u16 bitmask, over BLE and LAN,
   - the advert as before (bit 0 `no_utc`, bit 4 `fail`, bit 6 `setup`), so a
     phone in range sees it without connecting,
   - each board screen as the top notice, CoreS3 in its footer, the e-paper
     boards in the header clock slot and on the status page. Waveshare V2 has
     no screen and relies on the phone.
   A new notice takes the next free bit, an entry in the mobile migration
   log and a string on each screen. Bits are never reused.
8. **STATUS `buf`.** `buf` already means rows in RAM that are in no file yet.
   It now also counts held rows, so the phone sees the queue grow.

## Options not taken

- **Write `unsynced` files, then redate or delete them.** Redating rewrites
  finalized files, which the archive rules forbid, and deleting after a reset
  is owner data deletion on a guess. Holding in RAM gives the same result with
  neither.
- **A spool file on the card for held rows.** It survives nothing the owner
  wants kept, since a reset drops held rows anyway, and it adds a delete path.
- **Full rows in the queue.** A full `Sample` is about 0.9 KB, so 24 hours
  would need about 7.8 MB of the roughly 7.6 MB of PSRAM free on each board
  (DIAG heap lines in the 2026-11-21 boot logs).

## What would reopen it

A board without PSRAM, a sample interval far below 10 s, or a need to keep
undated rows across a reset.
