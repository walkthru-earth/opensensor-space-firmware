# 0007 Predictable file names

**Accepted by the owner on 2026-12-22. Not built.** Boards still write names
with a boot id.

## The naming rule

```text
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.parquet      13:00 to 13:15 UTC
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.json         its STAC Item
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300_02.parquet   a second file of that slot
```

1. `HHMM` is the UTC start of a slot of **15 minutes, on every board**.
2. A further file of a slot gets `_02`, then `_03`, up to `_99`.
3. When the board cannot prove that a name is free, it uses the **boot name**,
   `data_HHMM_<boot>_<first>-<last>-<n>` as today. It is always unique.
4. A file is uploaded once, and never while its slot is the one in use.
5. Boot id, row range and file counter move to the Item and the footer.

```text
^data_(?:[01][0-9]|2[0-3])(?:00|15|30|45)(?:_(?:0[2-9]|[1-9][0-9]))?\.(?:parquet|json)$
```

Names in byte order are in time order. An open file is `data_1300.partial`.
`unsynced/` and benchmark names do not change and are never uploaded.

| | |
| --- | --- |
| Issue | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145) |
| Spec | stac-opensensor [#40](https://github.com/walkthru-earth/stac-opensensor/pull/40), OD-2026-12-22-1. It owns the name, the fields and the reader rule |
| Read at | Firmware `3f9cc9f3`, stac-opensensor `732983f0`, mobile `87ce92ee` |
| Replaces | The [first version](https://github.com/walkthru-earth/opensensor-space-firmware/blob/3f9cc9f36c79f6bf727c8be4b616af35b4cb9675/docs/shared/decisions/0007-predictable-names-and-day-index.md), old names with a day index. The page keeps its file name so links still work |

## What we do not do

| Idea | Why not |
| --- | --- |
| One plain name per slot | In two card copies 30 of 2,321 slots have more than one file, up to 9. A second `data_1300` is refused or replaces the first |
| Join the pieces on the board | It decodes and rewrites finished files, mixes boots under a footer with one boot id, and a late piece still needs `_02` |
| Reopen the slot file after a restart | A cut file has no footer and cannot be read, and a finished file never changes |
| A day index `_items.json` | Readers can work out the names. The host's month Catalog lists the rest that have an Item |
| Take the next number after a 412 | It renames a finished file that a phone may hold, and does nothing on a store that never answers 412 |
| Use a number again when only its `.partial` exists | A card pulled with an open `data_1300.partial` never saved the number. The next card can use it, and then the first card comes back |

## The record of used names

The card cannot tell which names are used, since the owner can swap it. So the
board keeps one NVS blob in the namespace `parquet`, bound to the Thing id,
about 250 bytes.

| Part | Content |
| --- | --- |
| Runs | Up to 8 ranges of used slots |
| Counts | Up to 32 slots with more than one file, each with its highest number |
| Floor | The newest slot whose count was dropped |

| The slot is | Name |
| --- | --- |
| In the counts | The next number, or the boot name past 99 |
| In no run | `data_HHMM` |
| In a run, after the floor | `_02` |
| In a run, not after the floor | The boot name |

If the card or the flash already has that slot name **with any extension**, take
the next free number. A crosslink suspect `data_1300.partial` stays in place, and
the next file could not be created over it.
To close a file, **save the record first and rename the `.partial` second**. A
cut between the two skips a number and never repeats one. When the counts are
full, drop the smallest, the oldest slot first and never the slot in use. When
the runs are full, join the two nearest. Neither can repeat a name.

**When NVS fails**

- A save that fails gives the file its boot name and a `PARQUET ERROR` line.
- A **missing or damaged** record counts as damaged, unless the Thing id was
  made in this same boot. ESP-IDF 6.1.1 erases a damaged entry and then answers
  `ESP_ERR_NVS_NOT_FOUND` (`nvs_page.cpp`, `findItem`). The new record has one
  run and a floor up to the later of now and the newest file on the card and in
  flash. So old slots get boot names and new slots get plain names.
- The first boot after the update takes this path, so its first slot has boot
  names.
- An erased NVS gives a new Thing id, and so a new folder.

**Cost.** About 96 saves a day of about 10 of the 630 NVS entries, so each page
is erased one or two times a day. This is arithmetic, not a measurement.

**A model, not a measurement.** It has three cards and the flash, restarts,
clock jumps, cuts and a damaged record, with made-up fault rates set high. The
script is not kept in the repo, because it tests the rule and not our code. It
can be read at
[23f25f64](https://github.com/walkthru-earth/opensensor-space-firmware/blob/23f25f64447fe8cf1b28835f3abe747ca5394b82/docs/shared/decisions/0007-slot-name-model.py).

| About 4.5 million files | Used twice | Boot names | Used twice, 10x faults |
| --- | ---: | ---: | ---: |
| By what the card holds | 6,256 | 0 | 194,300 |
| A smaller record, 4 runs and the last slot | 0 | 59,241 | 792 |
| **The record above** | **0** | **923** | 746 |

The larger record is chosen for its few boot names. The smaller one gives a
boot name to every slot that is used again after the clock was set back.

**One hole is left.** It needs a damaged record, a clock that was ahead before,
and the file from that time on another card. The next section says what happens
then.

## When the store already has the name

Today every 412 counts as done (`classify_put` in `os_upload_policy.cpp`). That
hides a lost file. The build tells two cases apart. Azure 409
`BlobAlreadyExists` is treated the same way.

| 412 on | The board |
| --- | --- |
| The [remembered PUT](#the-remembered-put), so our own retry | Ledger etag `exists`. Counts in `done` |
| Any other name | Ledger etag `taken`, a `PARQUET ERROR operation=upload reason=taken` line, `last_err` set. **Never counts in `done`**. The upload goes on with the next file, and this one stays on the card |

**Status.** Page 11 gets one new key, `taken`, a u32. It is the number of
objects with a `taken` ledger line, counted by the archive walk like `queued`
and null before the first walk. So it is still there after a restart. `err` alone
is not enough, because the next success clears it.

**App.** `UploadStatus` in `UploadTarget.kt` reads `taken`. Above 0, the cloud
upload card shows a warning, in both languages, that the store already holds
these names and the files are still on the card.

**Wire contract.** It changes by this one added key. `proto` stays 3. Readers
take keys by name and ignore unknown ones, and the app of today does so. It
just shows no warning. Page 11 grows from at most 448 to 467 bytes, under the
470 of `kStatusJsonMax` and the 480 of a page.

- A false error is possible and loses no rows. A restart can give one, see below,
  and a card copied without `upload/ledger` gives one per object.
- The Item is uploaded on its own, also when its Parquet is `taken`. A reader
  can compare `file:checksum`.
- The error also shows two boards with one copied NVS.
- **A store with create only off gives no 412**, such as the presets for
  Backblaze B2 and Garage. There the second file replaces the first with no
  error. The first stays on its card. `upload-providers.md` says so.

### The remembered PUT

A 412 is our own retry only when the store may really hold the bytes we sent.
The board remembers one PUT, as object name, size, CRC-32 and `ledger_id()`. A
412 must match all four.

| Result of a PUT | Remembered |
| --- | --- |
| Whole body written, then no answer, by timeout or a lost connection | **Yes** |
| Whole body written, then a 5xx that is not throttling | **Yes** |
| 2xx, and the ledger line is not written yet | **Yes** |
| 2xx, but the bytes sent are not the bytes hashed before | No |
| No connection, by DNS, connect, TLS or a busy client | No |
| Connection lost, or a read error, before the whole body was written | No |
| Refused, by any 3xx or 4xx, 412 included, or by throttling such as 503 `SlowDown` | No |

- **"No" changes nothing.** A failed connect after a lost answer keeps the PUT
  that was remembered before, since the store may still hold it.
- **A new "yes" replaces the old one.** The old file can then give one false
  `taken`.
- **Cleared** when its ledger line is written, when the target changes and at a
  factory reset.
- **Restart.** A lost answer, a 5xx and a failed ledger write also go to NVS
  `osup/put`, which is read at boot and erased when the entry is cleared. A
  normal upload writes nothing there. A reset before that save, or a save that
  fails, can give one false `taken`, never a false `exists`.

Today `TransportError` is the same for a body that was cut and an answer that
never came, so the transport must also say whether the whole body was written.

## Each case

No case below loses a finished file, except where it says so.

| Case | What happens |
| --- | --- |
| Restart in a slot | The open `.partial` goes to quarantine with its rows, as today. New rows get `data_1300` when the slot has no finished file, else the next number |
| FLUSH, or a location, mobility, deployment or codec change | The open file is finished, the next number follows |
| Clock set back | A used slot gets the next number, or a boot name when it is not after the floor |
| Clock far ahead, then fixed | The wrong slots are a run of their own. Their files upload at once, since they are not in the slot in use. Real slots get plain names. `updated` in the Collection stays ahead |
| Card swap in a slot | The record is in NVS, so card B goes on with `_02` |
| Old card comes back | Its files upload late under their own names |
| Flash fallback and copy back ([0004](0004-flash-fallback-archive.md)) | Card and flash share the record, so names never meet |
| Rows held before the first UTC ([0005](0005-record-only-with-time-and-setup.md)) | Named by their own slot |
| 412 on a key with other bytes | An error, see [above](#when-the-store-already-has-the-name). The file is on the card and not in the store |
| Factory reset | New Thing id, new folder, new record |

## What holds the facts now

| Fact | After |
| --- | --- |
| Boot id | Item `opensensor:boot_id`, footer, rows |
| Row range | Item `opensensor:sequence_range`, rows |
| File counter, only in the name before | Footer `file.counter`, Item `opensensor:file_counter` |
| Item `id` | `2026-10-24_data_1300`. `data_1300` comes back every day, and STAC asks for an `id` that is unique in the Collection |

The footer change does not move `dict` or `desc`.

## One slot length

No stored setting, `SET_CONFIG` key or app control sets the length today. One
serial command does, and it is lost at a restart.

| Where | What goes | What stays |
| --- | --- | --- |
| Firmware | The command `parquet interval 600\|900\|1800\|3600` with its `PARQUET CONFIG` line, `rotation_seconds` in `os_logger.cpp`, and `interval_s=` in the `PARQUET STATUS` and `PARQUET BEGIN` lines | One constant of 900 in `os_logger_cadence.h` |
| Wire contract | `int_s` in STATUS. An old app shows no value for it | `proto` stays 3 |
| App | `intervalSeconds` and the row "new file every" | The four lengths, for older files |
| Spec | `opensensor:rotation_interval_s`, which would always say 900 | The footer `file.rotation_interval_s`, since older files can have 600, 1800 or 3600 |

## How a reader finds a file

The rule is in [integrating.md](../integrating.md#find-a-file-from-the-time) and
the spec. It needs these from the board.

- Uploads go oldest first, the files of a slot in number order, and the
  Collection last.
- `Cache-Control: no-cache` goes with `collection.json`, README.md and
  AGENTS.md, and `x-ms-blob-cache-control` on Azure. Without it Google Cloud
  Storage lets caches keep a public object for
  [one hour](https://docs.cloud.google.com/storage/docs/metadata#cache-control).

Only a listing is complete. It finds boot names, files with no Item and a file
behind two skipped numbers. Amazon S3 answers
[403 and not 404](https://docs.aws.amazon.com/AmazonS3/latest/API/API_GetObject.html)
for a missing file when the reader may not list.

## Files with old names

They stay for ever and are never renamed. Board, phone and crosslink check
accept both forms. Readers find them with a listing, the glob or the month
Catalog.

## Review by an outside developer

They read the store and copies of two cards on 2026-12-22 and prefer unique
names and a listing. The owner chose names from the time. "Again" marks what was
counted again for this record.

| Finding | Answer |
| --- | --- |
| Plain names alone lose 1,227 rows in a create only store, 1,045 in one that overwrites | True. Again gives 1,272 and 1,053 of 207,227 rows, and the small gap is not explained. `_02` and the record keep these rows without a join |
| Boot id and time are not unique | True, again 13 further files in 8 slots. A number tells them apart |
| Four files, 193 rows, have no Item | True, again the same. They follow the same name rule, and readers ask for the `.parquet` first |
| Drop repeats by boot id and sequence, not by time | True. `sequence` starts at 0 in each boot and only grows. Changed in the spec and `integrating.md` |
| `closed`, `gap through`, `since` and a rebuilt index are too much | All are gone |
| 7 days of looking back is too short, 502 files came 23 to 30 days late | Not counted again, but the code sets no limit. Readers look at the whole Thing each month |
| Never continue a listing from the last key | True, a late file sorts before it. In the spec |
| A 404 does not say late, off or never | True, and no name can fix it. An empty slot is empty for now |
| Many requests, 193 GETs for a day | It follows from 96 files and 96 Items a day. A listing is cheaper for the wide looks |
| No `collection.json` in the store, two PM2.5 names, mixed DuckDB types, 4,656 undated rows only on the card | Not part of this record. `integrating.md` covers the first three. Undated rows are never uploaded, and since 0005 no new ones are written |

None shows a row loss that names from the time cannot avoid. A second review on
[#326](https://github.com/walkthru-earth/opensensor-space-firmware/pull/326)
led to the rules for a missing record, a 412 and a clock that was ahead.

## Files to change in the build

### Firmware

| File | Change |
| --- | --- |
| `firmware/common/logger/src/os_logger_slot_names.h`, new | The record and the naming rule, host testable |
| `firmware/common/logger/src/os_logger.cpp` | `create_file`, `finalize_file`, `write_sidecar`, the boot name fallback, NVS load and save. The serial command and `rotation_seconds` go |
| `firmware/common/logger/src/os_logger_cadence.h`, `os_logger_rotation.h`, `os_logger_status.{h,cpp}` | One constant of 900 s, no `int_s` |
| `firmware/common/logger/src/os_logger_directory.h` | `crosslink_pair` takes a same stem pair, and keeps the old rule. It also pairs `data_HHMM.partial` with a boot name of the same slot, for a cut after a failed save |
| `firmware/common/logger/src/os_logger_list_since.h` | No change expected. `first_seq` is used only for `unsynced/`. Add a test with both forms |
| `firmware/common/logger/src/os_logger_flash_copy.h` | No change expected. Add a test |
| `firmware/common/logger/src/os_logger_footer.h` | `file.counter`, and `rotation_interval_s` is the constant |
| `firmware/common/logger/src/os_logger_upload_render.cpp` | The text of the Thing's AGENTS.md |
| `firmware/common/src/sync_codec.h` | `dated_parquet_shape` takes both forms |
| `firmware/common/stac/src/os_stac_item.{h,cpp}`, `os_stac_collection.{h,cpp}` | Name forms, Item `id` with the date, the three fields. A slot name needs 900 s, a boot name keeps the four lengths |
| `firmware/common/upload/src/os_upload_policy.{h,cpp}` | `finalized_dated` for both forms, no upload while the slot is in use |
| `firmware/common/upload/src/os_upload_planner.*`, `os_upload_engine.cpp`, `os_upload_request.cpp` | Order in a slot, the remembered PUT, `exists` and `taken`, the `taken` count of the walk, `Cache-Control` |
| `firmware/common/upload/src/os_upload_http.h`, `os_upload_device.cpp` | Say whether the whole body was written |
| `firmware/common/logger/src/os_logger_upload.cpp` | Save, load and erase `osup/put` |
| `firmware/common/upload/src/os_upload_status.{h,cpp}` | The key `taken` on page 11, see [above](#when-the-store-already-has-the-name) |
| `firmware/esp-idf-crowpanel-epaper/logger/history_restore.cpp`, `restore_order.h` | They read boot and first row from the name. Order by day, `HHMM` and number, and take the boot from the footer. The shortest slot is now 15 minutes, so a day has 96 slots |
| `tools/compact_archive.py`, `tools/compactor_fixture.cpp`, `tools/parquet_device.py`, `tools/opensensor_client/client.py`, `tools/analyze_discharge.py` | Both forms. `analyze_discharge.py` reads the boot from the name today and takes it from the footer. `parquet_device.py` loses `parquet interval` |
| `tools/contract_copies.json`, `tools/stac_opensensor/`, `tools/fixtures/stac/` | Move the pin to the merged spec commit with `pixi run contract-copies-update` |
| Tests | `firmware/common/logger/tests/test_directory.cpp`, `test_list_since.cpp`, `test_list_merge.cpp`, `test_flash_copy.cpp`, `test_footer.cpp`, `test_status.cpp`, `test_export.cpp`, the task `logger-rotation-test`, and `tools/test_common.cpp`, `test_archive_sync.cpp`, `test_upload.cpp`, `test_upload.py`, `test_stac_item.*`, `test_stac_collection.*`, `test_compact_archive.py`, `test_opensensor_client.py`, `test_ble_sync.py`, `test_bench_power_cut.py` |
| Docs | `mobile-migration.md`, `ble-sync-protocol.md`, `telemetry-pipeline.md`, `table-and-observation-model.md`, `integrating.md`, `upload-providers.md`, `board-porting.md`, `firmware/common/README.md`, `firmware/common/logger/README.md`, `docs/boards/waveshare-esp32-s3-sim7670g/storage.md`, the README of CoreS3 and Waveshare V2 ("at most 1 h"), records 0001 and 0006, `docs/boards/m5stack-cores3/cores3-storage.md`, the `AGENTS.md` of `logger`, `stac` and `upload` |

### Mobile

| File | Change |
| --- | --- |
| `core/archive/.../FileIdentity.kt` | `BOARD_FILE` refuses `data_1300.parquet` today. The Item id needs the date from the path |
| `core/sync/.../CloudCatchUp.kt` | `matchKey` uses the bare name. It must use the full path, or `data_1300` of one day hides that of another |
| `core/stac/.../FileItems.kt`, `ThingCollections.kt` | Both forms, the `id` and the three fields |
| `core/history/.../OpenSensorFooter.kt` | `file.counter` |
| `feature/files/.../FileGrouping.kt` | `WINDOW` needs a `_` after `HHMM` today. Show the number of a further file |
| `core/protocol/.../JsonModels.kt`, `feature/today/.../TodayCards.kt` and its strings, `core/sync/.../DeviceSession.kt` | No `int_s`, see [One slot length](#one-slot-length). The comment at `ReplyLimits` counts in 10 minute files, its limit stays |
| `core/protocol/.../UploadTarget.kt`, `feature/device/.../CloudUploadCard.kt` and its strings in `values` and `values-ar`, `DeviceSessionTest.kt`, `DeviceUploadControllerTest.kt` | `taken` and its warning |
| `core/demo/.../DemoSensor.kt`, `tools/make_parquet_fixtures.py` | New names, no `int_s` |
| `core/archive/.../HivePartition.kt`, `ArchivePorts.kt`, `ArchiveRecord.kt`, `core/sync/.../SyncPlanner.kt`, `core/database/.../ArchivedFile.kt`, `RoomArchiveIndex.kt`, `IosArchiveDatabase.kt`, `core/history/.../ArchiveIndexRepair.kt`, `feature/files/.../FilesController.kt`, `FilesScreen.kt`, `app/.../PlanFlow.kt` | Check that each keys files by the full path, and correct the comments |
| Fixtures and tests | `core/stac/src/commonTest/fixtures/stac-opensensor/`, and the tests of the files above, first `FileIdentityTest`, `ArchiveLayoutTest`, `FileItemsTest`, `ThingCollectionsTest`, `FileGroupingTest`, `SafeNameTest`, `SyncPlannerTest`, `CloudCatchUpHistoryTest` |
| Docs | `docs/history-pipeline.md`, `screens.md`, `devices-and-discovery.md`, `data-model.md`, `sync-engine.md`, `architecture.md` |

### Order

1. The spec PR merges.
2. The mobile PR accepts both forms and reads `taken`. It can ship first.
3. The firmware PR writes the new names, with a new firmware identity and an
   entry in `mobile-migration.md`.

### Host tests the firmware PR must have

- Each row of [Each case](#each-case) that a host test can reach, with a mutant
  that fails without the record.
- A random run like the model, on the real `os_logger_slot_names.h`. No name
  twice while the record is intact.
- A cut before the save, between save and rename, and after the rename.
- A missing record with an old Thing id, and one with a new Thing id.
- A store double that answers 412, for our own retry and for other bytes. The
  second is never in `done`, and `taken` is still there after a restart.
- **A failed connect, then a 412 for other bytes, gives `taken`.** The same after
  a TLS failure, a body cut half way and a refused PUT.
- A lost answer, then a failed connect, then a 412 for the same bytes, gives
  `exists`, also with a restart in between. After a target change it gives
  `taken`.
- A file of a future slot uploads after the clock is right again.
- Old and new names in one folder through LIST, LIST_SINCE, crosslink check,
  flash copy, upload and the CrowPanel chart restore.

### Bench tests before it ships

**Every row must pass, with a dated bench record, before a release.** A host
test cannot show these. **R** marks the tests the independent reviewer asked for.

| # | Test | Pass |
| --- | --- | --- |
| 1 R | Run with NVS full, and also for a day with Wi-Fi, BLE and upload. Time each save and read the free entries, on every board | No missed sample deadline, free entries do not keep falling, a failed save gives a boot name |
| 2 R | Cut power between save and rename, several times in one slot. Also before the save, after the rename, and between Parquet and Item | No name twice, finished files intact, the cut file in quarantine |
| 3 R | Delete only the name record, keep the Thing id, and swap the card in the same slot. Also damage the record | Old slots get boot names, one line says so, every row is in the store |
| 4 R | Lose an upload reply, with and without a restart after it. Also reset during the PUT | No error in the first two. At most one false `taken` after the reset. The file is in the store |
| 5 R | Set the clock ahead, close a file, then correct the clock. Also set it back | The file uploads at once, no name twice, real slots get plain names |
| 6 R | Fall back to flash in a slot, then copy back to a different card. Then put in an older card | Every file uploads once under its own name |
| 7 R | Swap cards in a slot on a store with create only off, and on one with it on | `_02` arrives and both files are in the store |
| 8 | PUT other bytes under the next name first | `taken` shows in the log, on page 11 and in the app, also after a restart. `done` does not count it |
| 9 | FLUSH and restart in one slot | Both files upload after the slot, in number order |
| 10 | Upload to each supported provider. Only CoreS3 with source.coop has upload evidence today | A repeated PUT and `Cache-Control` work as `upload-providers.md` says |
| 11 | Restart the CrowPanel with old names, new names and both on the card | The charts come back |
| 12 | Sync two days with the same `data_1300` over BLE and LAN | Every file once, in the right day, in the app and in the cloud view |
| 13 | Update a board that has old files on its card | One slot of boot names, then plain names, and nothing uploads twice |
| 14 | Run each board for 48 hours. Read free memory and check stacks and image size | `_02`, boot names and missing `sequence` numbers are counted and explained, all limits hold |

## What would reopen this

- A reader that cannot send more than one GET per day.
- NVS saves that are too slow or wear too much on a board.
- Boot names in new files more often than a few per thousand.
