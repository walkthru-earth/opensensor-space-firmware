# 0007 Predictable file names

| | |
| --- | --- |
| Status | **Accepted by the owner on 2026-12-22. Not built.** Boards still write the names with a boot id |
| Date | 2026-12-22 |
| Issue | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145) |
| Spec | stac-opensensor [#40](https://github.com/walkthru-earth/stac-opensensor/pull/40), decision OD-2026-12-22-1. It owns the name, the fields and the reader rule |
| Read at | Firmware `3f9cc9f3`, stac-opensensor `732983f0`, mobile `87ce92ee` |
| Replaces | The [first version](https://github.com/walkthru-earth/opensensor-space-firmware/blob/3f9cc9f36c79f6bf727c8be4b616af35b4cb9675/docs/shared/decisions/0007-predictable-names-and-day-index.md) of this record, which kept the old names and added a day index |
| Related | [0001](0001-standalone-thing-stac.md), [0002](0002-small-parquet-files.md), [0004](0004-flash-fallback-archive.md), [0005](0005-record-only-with-time-and-setup.md), [0006](0006-upload-to-any-object-storage.md) |

The page keeps its old file name so that links to it still work.

## Decision

The owner wants file names that are "simple and predictable and easy to
integrate into other systems". An outside system works out the name from the
clock and the Thing UUID.

```text
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.parquet
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.json
```

1. `HHMM` is the UTC start of the slot. Slots are 10, 15, 30 or 60 minutes
   long, 15 by default.
2. A further file of the same slot is `data_1300_02`, then `data_1300_03`, up
   to `_99`. In the rare case that the board cannot prove a name is free, it
   uses the old name with the boot id, which is always unique.
3. The board uploads the files of a slot once, after the slot has ended.
4. The boot id, the row range and the file counter move into the File Item and
   the Parquet footer.
5. The board writes no `_items.json`.

### The name as a regex

```text
^data_(?:[01][0-9]|2[0-3])(?:00|10|15|20|30|40|45|50)(?:_(?:0[2-9]|[1-9][0-9]))?\.(?:parquet|json)$
```

- An open file is `data_1300.partial` and has the number it will keep.
- `.` sorts before `_`, so names in byte order are in time order.
- Old names, `data_HHMM_<32 hex>_<first>-<last>-<n>`, never match it.
- The longest name is 20 characters, shorter than today's. So the FAT and LIST
  limits hold (`firmware/common/src/sync_codec.h`, 384 bytes for a path).
- `unsynced/` and benchmark names do not change. They are never uploaded.

### What the lead proposed and what changed

| Proposal | Result |
| --- | --- |
| `data_HHMM.parquet` and `data_HHMM.json` | Kept |
| One file per slot | **Changed.** A second file gets `_02`. One file per slot cannot be kept without losing rows or merging files on the board, see [Options](#options) |
| Lists of boot ids and ranges in one Item | **Changed.** Single values. Each file has its own Item and one boot |
| The Item `id` is the file name | **Changed.** The `id` is `2026-10-24_data_1300`. `data_1300` comes back every day, and STAC asks for an `id` that is unique in the Collection |
| Keep `_items.json` if it earns its place | **Dropped**, see [below](#no-day-index) |

## Options

Many slots have one file, and some do not. In two card copies from the bench,
15 of 316 slots on CoreS3 and 15 of 2,005 on the ePaper-3.97 have more than
one file. The largest has 9. Most come from restarts.

| | A. Join the files on the board | **B. A number for each further file** | C. Reopen the slot file after a restart |
| --- | --- | --- | --- |
| Files per slot | One, for rows that arrive in time | One, sometimes more | One |
| New code | A Parquet merge on the board, with all rows decoded again for the Item statistics | A small record of used names | A Parquet writer that can continue a file |
| Rows at risk | A cut during the join, and rows that arrive after the upload | None found, see [the cases](#each-case) | All rows of the file. A cut `.partial` has no footer and cannot be read |
| Limits | One footer holds one boot, location and schema, so joined files need a new format | A few files keep the old name, see [below](#the-record-of-used-names) | Finalized Parquet is never changed, and FLUSH must finalize |
| Late rows | Still need a second name | The next number | Still need a second name |

**B is chosen.** It is the only one that keeps every rule we have, and A and C
need its second name anyway.

### Why a plain name alone is not safe

Uploads are create only, and the board cannot read the store. Take one Thing
and two cards.

1. Card A holds 13:00 to 13:05 as `data_1300.parquet`. It is uploaded.
2. The owner puts in card B at 13:06. The card is empty, so the board writes
   13:06 to 13:15 as `data_1300.parquet` again.
3. The PUT gets 412, and the board books the file as uploaded
   (`firmware/common/upload/src/os_upload_policy.cpp:458`).
4. Nine minutes of rows never reach the store, and nothing says so. A store
   without create only, such as Backblaze B2, loses the first file instead.

Waiting for the slot to end does not help when the clock is set back or card A
returns later. So the board must remember the names it has used, and not on the
card.

## The record of used names

One NVS blob in the namespace `parquet`, bound to the Thing id, about 250
bytes.

| Part | Content |
| --- | --- |
| Runs | Up to 8 ranges of used slots. A board that runs without a break has one |
| Counts | Up to 32 slots with more than one file, each with its highest number |
| Floor | The newest slot whose count was dropped |

**To name a file**

1. The slot is in the counts. Take the next number.
2. The slot is in no run. Take the plain name.
3. The slot is in a run and after the floor. Take `_02`.
4. The slot is in a run and not after the floor. Use the **boot name**, the
   `data_HHMM_<boot>_<first>-<last>-<n>` of today. It needs no record.
5. The number would pass 99. Use the boot name.
6. If the card or the flash volume already has a slot name with any extension,
   take the next free number.

**To close a file**, save the record first and rename the `.partial` second. A
cut between the two skips a number and never repeats one. A cut before both
leaves a `.partial` for quarantine, and its number is used again.

When the counts are full, drop the smallest count, the oldest slot first and
never the slot in use. When the runs are full, join the two nearest. Neither
can repeat a name.

**When NVS fails**

- A failed save prints a `PARQUET ERROR` line, and the file is finalized under
  its boot name. So no slot name exists that the record does not know.
- A record that exists but cannot be read is replaced by one whose run and
  floor reach the later of now and the newest file on the card and in flash.
  Old slots then get boot names and new slots get plain names. A line says so.
- An erased NVS gives a new Thing id, and so a new folder.

**Cost.** One save per file, about 96 a day. By the NVS layout a save takes
about 10 of the 630 entries, so each page is erased one or two times a day.
This is arithmetic and not a measurement. The build PR measures free entries.

**Checked with a model**, not on a board. It has three cards, restarts, clock
jumps of a day and more, changes of slot length and power cuts. The fault
rates are made up and set high on purpose.

| Naming | Files | Names used twice | Slots with a skipped number | Boot names |
| --- | ---: | ---: | ---: | ---: |
| By what the card holds | 899,825 | 1,464 | 0 | 0 |
| With the record | 899,821 | **0** | 17 of 883,538 | 418 |

No slot had two skipped numbers in a row, so a reader that stops after two
misses finds every slot name. The highest number was 4.

**One hole is left.** With faults ten times more frequent, 113 of 898,201
names were used twice. All needed three faults together, an unreadable record,
a clock that was ahead before, and the file from that time on another card.
With all cards in view the same run had none. The 412 line shows such a case,
and the card keeps the file.

## Each case

| Case | What happens | Rows |
| --- | --- | --- |
| Restart in a slot | The open `.partial` goes to quarantine, as today. New rows go to a new file. It is `data_1300` when no file of the slot was finalized before, else the next number | Rows of the cut file are in quarantine, as today |
| FLUSH | The open file is finalized as `data_1300`, the next is `data_1300_02`. Both upload after the slot ends | Kept |
| Clock set back in one boot | A slot that was used gets the next number | Kept |
| Clock wrong far ahead, then fixed | The wrong slots stay in the record as their own run. Real slots keep plain names | Kept. `updated` in the Collection stays ahead |
| Card swap | The record is in NVS, so card B continues with `_02` | Kept |
| Old card comes back | Its files upload late under their own names | Kept |
| Flash fallback and copy back (0004) | Card and flash share the record, so names never meet. The copy uploads late | Kept |
| Rows held before the first UTC (0005) | They are dated and named by their own slot | Kept |
| Upload retry after a lost reply | The PUT gets 412 for the same bytes. The board books it with the etag `exists` and prints a line | Kept |
| 412 on a key with other bytes | Needs someone else who writes the key, or the three faults [above](#the-record-of-used-names). The line and the etag `exists` show it | Kept on the card, not in the store |
| The phone uploaded the file first | Same bytes, 412, as in the retry | Kept |
| Location, mobility, deployment or codec change | The open file is finalized, the next number follows. One file still has one location rule and one footer | Kept |
| Slot length changed, 15 to 60 at 13:20 | `data_1315` closes. The next slot is 13:00, which was used, so it is `data_1300_02` with 3600 s in its Item | Kept |
| A slot needs more than 99 files | Further files get the boot name | Kept |
| NVS cannot be read or written | Boot names, see above | Kept |
| Factory reset | New Thing id, new folder, new record | Kept |

## What holds the facts now

| Fact | Before | After |
| --- | --- | --- |
| Boot id | Name, footer `firmware.boot_id`, row columns `boot_id_hi` and `boot_id_lo` | Item `opensensor:boot_id`, footer, rows |
| Row range | Name, row column `sequence` | Item `opensensor:sequence_range`, rows |
| File counter | **Only the name** | Footer `file.counter`, Item `opensensor:file_counter` |
| Slot length | Footer `file.rotation_interval_s` | Footer, Item and Collection `opensensor:rotation_interval_s` |

The Item copies let a reader of the JSON alone put files in order and see
missing rows. The counter needs the footer because an Item must be rebuildable
from its Parquet. The Collection copy gives the slot length in one GET. The
footer change does not move `dict` or `desc`.

## How a reader finds a file

The rule for readers is in [integrating.md](../integrating.md#find-a-file-from-the-time)
and in the spec. Three board rules make it true.

- Uploads go oldest first, and the files of one slot in number order.
- The Collection goes last, so `updated` never passes a file still waiting on
  the same card, unless the clock was wrong.
- The board sends `Cache-Control: no-cache` with `collection.json`, README.md
  and AGENTS.md, and `x-ms-blob-cache-control` on Azure. Google Cloud Storage
  lets caches keep a public object for
  [one hour](https://docs.cloud.google.com/storage/docs/metadata#cache-control)
  without it.

**Limits.** A file with no location has no Item and does not move `updated`, and
neither does a file the phone uploaded. So it can be in the store before
`updated` says so. Only a listing is complete.
Amazon S3 answers [403 and not 404](https://docs.aws.amazon.com/AmazonS3/latest/API/API_GetObject.html)
for a missing file when the reader may not list. A file name repeats every
day, so a tool that puts files of many days in one folder must rename them.

## No day index

`_items.json` had one job, to give a reader names it could not guess. It can
guess them now. These rules go away, and each removal has a cost.

| Removed | Cost |
| --- | --- |
| `_items.json`, one GET per day | A reader sends about two or three GETs per slot, so about 200 to 300 for a full day of 15 minute slots |
| `opensensor:closed` | No end of day sign. `updated` says how far uploads are |
| `since`, `gap through`, the eight day records, the stored destination and card serial | None. The record of used names replaces them and needs no destination |
| `_items_rebuilt.json` from a host | Old names in a store are found by a listing or the host's month Catalog (`npm run catalog` in stac-opensensor) |
| The wider overwrite right in each owner's key | None. Keys stay as they are |
| Its own error path in the uploader and about 5 MB of upload a day | None |
| One JSON per day for readers such as OpenAQ | OpenAQ would read one Item per slot. A daily file can still come from a host, see [0002](0002-small-parquet-files.md) |

## Files with old names

They stay on cards, phones and stores for ever, and are never renamed or
rewritten.

| Who | What it does |
| --- | --- |
| Board | Lists, serves and uploads them under their old name, with the Item they have. Writes a new one only by the rules above |
| Crosslink check | A new pair has the same stem. The old rule stays for old pairs |
| Phone | Accepts both forms, in the archive, in the Item check and in the cloud |
| Reader | Finds them with a listing, the glob or the month Catalog. Names cannot be guessed. The same holds for the few new files with a boot name |

The first slot after the update can hold an old name and a new plain name.
They do not meet.

## Files to change in the build

### Firmware

| File | Change |
| --- | --- |
| `firmware/common/logger/src/os_logger_slot_names.h`, new | The record and the naming rule, host testable |
| `firmware/common/logger/src/os_logger.cpp` | `create_file`, `finalize_file`, `write_sidecar`, the boot name fallback, NVS load and save |
| `firmware/common/logger/src/os_logger_directory.h` | `crosslink_pair` takes a same stem pair, and keeps the old rule. It also pairs `data_HHMM.partial` with a boot name of the same slot, for a cut after a failed save |
| `firmware/common/logger/src/os_logger_list_since.h` | No change expected. `first_seq` is used only for `unsynced/`. Add a test with both forms |
| `firmware/common/logger/src/os_logger_flash_copy.h` | No change expected. Add a test |
| `firmware/common/logger/src/os_logger_footer.h` | `file.counter` |
| `firmware/common/logger/src/os_logger_upload.cpp`, `os_logger_upload_render.cpp` | Slot length in the Collection, the README and AGENTS renderers |
| `firmware/common/src/sync_codec.h` | `dated_parquet_shape` takes both forms |
| `firmware/common/stac/src/os_stac_item.{h,cpp}`, `os_stac_collection.{h,cpp}` | Name forms, Item `id` with the date, the four fields |
| `firmware/common/upload/src/os_upload_policy.{h,cpp}` | `finalized_dated` for both forms, the wait for the end of the slot |
| `firmware/common/upload/src/os_upload_planner.*`, `os_upload_engine.cpp`, `os_upload_request.cpp` | Order in a slot, the 412 line and etag `exists`, `Cache-Control` |
| `firmware/esp-idf-crowpanel-epaper/logger/history_restore.cpp`, `restore_order.h` | They read boot and first row from the name. Order by day, `HHMM` and number, and take the boot from the footer |
| `tools/compact_archive.py`, `tools/compactor_fixture.cpp`, `tools/parquet_device.py`, `tools/opensensor_client/client.py` | Both forms |
| `tools/contract_copies.json`, `tools/stac_opensensor/`, `tools/fixtures/stac/` | Move the pin to the merged spec commit with `pixi run contract-copies-update` |
| Tests | `firmware/common/logger/tests/test_directory.cpp`, `test_list_since.cpp`, `test_list_merge.cpp`, `test_flash_copy.cpp`, `test_footer.cpp`, `test_export.cpp`, and `tools/test_common.cpp`, `test_archive_sync.cpp`, `test_upload.cpp`, `test_upload.py`, `test_stac_item.*`, `test_stac_collection.*`, `test_compact_archive.py`, `test_opensensor_client.py`, `test_ble_sync.py`, `test_bench_power_cut.py` |
| Docs | `mobile-migration.md`, `ble-sync-protocol.md`, `telemetry-pipeline.md`, `integrating.md`, `upload-providers.md`, `board-porting.md`, records 0001 and 0006, `docs/boards/m5stack-cores3/cores3-storage.md`, the `AGENTS.md` of `logger`, `stac` and `upload` |

### Mobile

| File | Change |
| --- | --- |
| `core/archive/.../FileIdentity.kt` | `BOARD_FILE` refuses `data_1300.parquet` today. The Item id needs the date from the path |
| `core/sync/.../CloudCatchUp.kt` | `matchKey` uses the bare name. It must use the full path, or `data_1300` of one day hides that of another |
| `core/stac/.../FileItems.kt`, `ThingCollections.kt` | Both forms, the `id`, the four fields and the slot length |
| `core/history/.../OpenSensorFooter.kt` | `file.counter` |
| `feature/files/.../FileGrouping.kt` | `WINDOW` needs a `_` after `HHMM` today. Show the number of a further file |
| `core/demo/.../DemoSensor.kt`, `tools/make_parquet_fixtures.py` | New names |
| `core/archive/.../HivePartition.kt`, `ArchivePorts.kt`, `ArchiveRecord.kt`, `core/sync/.../SyncPlanner.kt`, `core/database/.../ArchivedFile.kt`, `RoomArchiveIndex.kt`, `IosArchiveDatabase.kt`, `core/history/.../ArchiveIndexRepair.kt`, `feature/files/.../FilesController.kt`, `FilesScreen.kt`, `app/.../PlanFlow.kt` | Check that each keys files by the full path, and correct the comments |
| Fixtures and tests | `core/stac/src/commonTest/fixtures/stac-opensensor/`, and the tests of the files above, first `FileIdentityTest`, `ArchiveLayoutTest`, `FileItemsTest`, `ThingCollectionsTest`, `FileGroupingTest`, `SafeNameTest`, `SyncPlannerTest`, `CloudCatchUpHistoryTest` |
| Docs | `docs/history-pipeline.md`, `screens.md`, `devices-and-discovery.md`, `data-model.md`, `sync-engine.md`, `architecture.md` |

### Order

1. The spec PR merges.
2. The mobile PR accepts both forms. It can ship first.
3. The firmware PR writes the new names, with a new firmware identity and an
   entry in `mobile-migration.md`.

### Tests the firmware PR must have

- Each row of [Each case](#each-case) that a host test can reach, with a
  mutant that fails without the record.
- A cut before the save, between save and rename, and after the rename.
- A card swap inside one slot against a store double that answers 412 to a
  repeated key. No file may be booked with other bytes.
- Old and new names in one folder through LIST, LIST_SINCE, crosslink check,
  flash copy and upload.
- CrowPanel charts restored from new names, from old names and from both.
- On a board, one card swap in a slot, one FLUSH and one power cut, with the
  store checked after the slot.

## What would reopen this

- A reader that cannot send more than one GET per day.
- A bench measurement that the NVS save is too slow or wears too much.
- Boot names in new files more often than a few per thousand.
