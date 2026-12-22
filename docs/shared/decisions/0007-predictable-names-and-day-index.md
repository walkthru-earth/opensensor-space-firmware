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

1. `HHMM` is the UTC start of the slot. A slot is **15 minutes on every
   board**. No setting changes it, see [One slot length](#one-slot-length).
2. A further file of the same slot is `data_1300_02`, then `data_1300_03`, up
   to `_99`. In the rare case that the board cannot prove a name is free, it
   uses the old name with the boot id, which is always unique.
3. The board uploads a file once, and never while its slot is the one in use.
4. The boot id, the row range and the file counter move into the File Item and
   the Parquet footer.
5. The board writes no `_items.json`.
6. Readers drop repeated rows by Thing, boot id and `sequence`, never by time.

### The name as a regex

```text
^data_(?:[01][0-9]|2[0-3])(?:00|15|30|45)(?:_(?:0[2-9]|[1-9][0-9]))?\.(?:parquet|json)$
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
one file. The largest has 9. In 24 of these 30 slots the board had restarted.

| | A. Join the files on the board | **B. A number for each further file** | C. Reopen the slot file after a restart |
| --- | --- | --- | --- |
| Files per slot | One, for rows that arrive in time | One, sometimes more | One |
| New code | A Parquet merge on the board, with all rows decoded again for the Item statistics | A small record of used names | A Parquet writer that can continue a file |
| Rows at risk | A cut during the join, and rows that arrive after the upload | None found, see [the cases](#each-case) | All rows of the file. A cut `.partial` has no footer and cannot be read |
| Limits | One footer holds one boot, location and schema, so joined files need a new format | A few files keep the old name, see [below](#the-record-of-used-names) | Finalized Parquet is never changed, and FLUSH must finalize |
| Late rows | Still need a second name | The next number | Still need a second name |

**B is chosen.** It is the only one that keeps every rule we have, and A and C
need its second name anyway. The lead accepted this on 2026-12-22, and a
second independent review agrees.

**The price of a join.** The writer only appends and takes its rows from the
RAM batch (`append_group` in `os_logger.cpp`), so a join decodes every piece,
writes a whole new file with one footer and deletes the finished pieces, which
today never change. `parquet_columns.h` can decode pages on the board but
refuses the geometry column, and the Item statistics need all rows a second
time. After that work, 24 of the 30 split slots would still hold rows of more
than one boot under a footer with one boot id, and a swapped card or a late
piece would still need `_02`.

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
- A **missing or damaged** record counts as damaged, unless the Thing id was
  made in this same boot. ESP-IDF 6.1.1 erases an entry that fails its check
  and then answers `ESP_ERR_NVS_NOT_FOUND` (`nvs_page.cpp`, `findItem`), so a
  damaged record can look like one that never existed.
- The board replaces such a record by one whose run and floor reach the later
  of now and the newest file on the card and in flash. Old slots then get boot
  names and new slots get plain names. A line says so. The first boot after
  the update takes this path too, so its first slot has a boot name.
- An erased NVS gives a new Thing id, and so a new folder.

**Cost.** One save per file, about 96 a day. By the NVS layout a save takes
about 10 of the 630 entries, so each page is erased one or two times a day.
This is arithmetic and not a measurement. The build PR measures free entries.

**Checked with a model**, not on a board. Anyone can run it again with
`python3 docs/shared/decisions/0007-slot-name-model.py`. It has three cards and
the flash, restarts, clock jumps up to a day, power cuts, failed saves and a
damaged record. The fault rates are made up and set high on purpose. The last
column counts files behind two skipped numbers, which only a listing finds.

| Naming | Files | Names used twice | Boot names | Behind two gaps |
| --- | ---: | ---: | ---: | ---: |
| By what the card holds | 4,498,151 | 6,256 | 0 | 0 |
| A smaller record, 4 runs and only the last slot | 4,498,198 | 0 | 59,241 | 1 |
| **The record above** | 4,498,198 | **0** | 923 | 1 |
| *Faults ten times more frequent* | | | | |
| By what the card holds | 4,481,847 | 194,300 | 0 | 0 |
| The record, a missing one read as a first boot | 4,482,060 | 4,007 | 128,109 | 219 |
| A smaller record | 4,482,069 | 792 | 541,452 | 59 |
| **The record above** | 4,482,068 | 746 | 135,295 | 221 |

The smaller record is as safe. It is not chosen, because after the clock is set
back by a day it gives every slot of that day a boot name, and the owner wants
names that can be worked out.

A number stays skipped after a cut between save and rename, even when its
`.partial` is still there. Giving it out again is not safe. A card pulled with
an open `data_1300.partial` leaves the number unsaved, the next card can use
`data_1300`, and the first card then comes back.

**One hole is left**, the 746 above. It needs three faults together, a damaged
record, a clock that was ahead before, and the file from that time on another
card. With all cards in view the same run had none. The next section says what
the board does then.

## When the store already has the name

Today every 412 is booked as done (`os_upload_policy.cpp`, `classify_put`). That
is right for a retry and hides a lost file. The build tells them apart.

| 412 on | Meaning | The board |
| --- | --- | --- |
| The last PUT that has no ledger line yet | Our own retry, after a lost reply or a failed ledger write | Books it with the etag `exists`. No error |
| Any other name | The store may hold other bytes | Books it with the etag `taken`, prints a `PARQUET ERROR` line and adds one to a new count in the upload status, page 11. The app shows it. The file stays on the card |

The name of that PUT is kept in RAM, so a restart can give one false error. A
card copied without its `upload/ledger` folder gives one for each file. Both
are safe. The error also shows two boards with one copied NVS, which the boot id
kept apart until now.

**A store with create only off gives no 412.** The presets for Backblaze B2 and
Garage are such stores. There the second file replaces the first and answers
200, so in the case of the hole the first file is lost from the store with no
error. It stays on its card. `upload-providers.md` says so.

## Each case

| Case | What happens | Rows |
| --- | --- | --- |
| Restart in a slot | The open `.partial` goes to quarantine, as today. New rows go to a new file. It is `data_1300` when no file of the slot was finalized before, else the next number | Rows of the cut file are in quarantine, as today |
| FLUSH | The open file is finalized as `data_1300`, the next is `data_1300_02`. Both upload when the slot is no longer in use | Kept |
| Clock set back in one boot | A slot that was used gets the next number | Kept |
| Clock wrong far ahead, then fixed | The wrong slots stay in the record as their own run. Real slots keep plain names. The files upload at once, because their slot is not the one in use. Waiting for the slot to end could take months | Kept. `updated` in the Collection stays ahead |
| Card swap | The record is in NVS, so card B continues with `_02` | Kept |
| Old card comes back | Its files upload late under their own names | Kept |
| Flash fallback and copy back (0004) | Card and flash share the record, so names never meet. The copy uploads late | Kept |
| Rows held before the first UTC (0005) | They are dated and named by their own slot | Kept |
| Upload retry after a lost reply | The PUT gets 412 for the same bytes and is booked as a retry, see [above](#when-the-store-already-has-the-name) | Kept |
| 412 on a key with other bytes | Needs someone else who writes the key, or the three faults [above](#the-record-of-used-names). An error line and the upload status show it | Kept on the card, not in the store |
| Location, mobility, deployment or codec change | The open file is finalized, the next number follows. One file still has one location rule and one footer | Kept |
| A slot needs more than 99 files | Further files get the boot name | Kept |
| NVS cannot be read or written | Boot names, see above | Kept |
| Factory reset | New Thing id, new folder, new record | Kept |

## What holds the facts now

| Fact | Before | After |
| --- | --- | --- |
| Boot id | Name, footer `firmware.boot_id`, row columns `boot_id_hi` and `boot_id_lo` | Item `opensensor:boot_id`, footer, rows |
| Row range | Name, row column `sequence` | Item `opensensor:sequence_range`, rows |
| File counter | **Only the name** | Footer `file.counter`, Item `opensensor:file_counter` |
| Slot length | Footer `file.rotation_interval_s` | The same, always 900 |

The Item copies let a reader of the JSON alone put files in order and see
missing rows. The counter needs the footer because an Item must be rebuildable
from its Parquet. The footer change does not move `dict` or `desc`.

## One slot length

The owner fixed the slot at 15 minutes on every board on 2026-12-22. Nothing
in NVS, `SET_CONFIG` or the app sets it today. One serial command does, and it
is lost at a restart. So little has to go.

| Where | What goes | What stays |
| --- | --- | --- |
| Firmware settings | The serial command `parquet interval 600\|900\|1800\|3600` and its `PARQUET CONFIG interval_s=` line, the variable `rotation_seconds` in `os_logger.cpp`, `interval_seconds` in `os_logger_status.h` and `interval_s=` in the `PARQUET STATUS` and `PARQUET BEGIN` lines | One constant of 900 in `os_logger_cadence.h`, used by `os_logger_rotation.h`. The bench script `tools/parquet_device.py` loses the four commands |
| Wire contract | `int_s` in STATUS over BLE and LAN | Nothing else on the wire holds it. `proto` stays 3 |
| App | `intervalSeconds` in `JsonModels.kt`, the row "new file every" in `TodayCards.kt` with its strings in both languages, and `int_s` in the demo sensor. The app has no control for it | The four lengths in `OpenSensorFooter.kt` and `FileItems.kt`, for older files |
| Spec | `opensensor:rotation_interval_s` in the Item and the Collection, which the first draft had added | The footer `file.rotation_interval_s`, 900 for a slot name and else one of four |

`int_s` goes and does not stay as a constant, because a key that never changes
tells the app nothing. An app from before the change reads it as missing and
shows no value.

`opensensor:rotation_interval_s` **does not earn its place**. It would say 900
in every Item, and the name already says so. The footer keeps the number,
because files from before this change can have 600, 1800 or 3600, and their
Item cannot be rebuilt without it. If the slot length ever changes, that is a
new name rule in the spec and not a new value in a field.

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

**Late files.** There is no upper limit on how late a file can be, so a look
back of 7 days is too short. Readers look at today and yesterday each hour, at
this and last month each day and at the whole Thing each month.

**Files with no Item.** A file with no location has no Item, so it is in no Item
list and no month Catalog, and it does not move `updated`. It follows the same
name rule. So readers ask for the `.parquet` and never for the `.json` first.

**Limits.** Only a listing is complete.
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

## Review by an outside developer

A developer who did not know this record reviewed the names on 2026-12-22, with
copies of the cards of one CoreS3 and one ePaper-3.97 and with the store. They
prefer unique names and a listing. The owner chose names from the time, so each
finding is answered for those. The counts marked "again" were taken again from
the same two copies for this record.

| Finding | Checked | Answer |
| --- | --- | --- |
| With one plain name per slot, 1,227 rows are lost in a create only store and 1,045 in a store that overwrites | **True.** Again gives 1,272 and 1,053 of 207,227 dated rows, with the files of a slot in time order. The small gap is not explained, and the order of the files changes both counts | No file shares a name. The second file is `_02`, and the [record of used names](#the-record-of-used-names) holds across cards. So these rows are kept without a join |
| Boot id and time alone are not unique | True. Again gives 13 further files of the same slot and boot, in 8 slots | A counter and not the boot id tells files apart |
| Four files have no Item, 193 rows with no location | True, again the same | They have the same names, and readers ask for the `.parquet`, see [above](#how-a-reader-finds-a-file) |
| Drop repeats by boot id and sequence, not by time | **True.** `sequence` starts at 0 in each boot and only grows, and a clock change does not reset it. Again gives no repeat by either key in both copies | Changed in the spec, its example query and `integrating.md` |
| `closed`, `gap through`, `since` and `_items_rebuilt.json` are more than a reader needs | Agreed | All are gone, see [No day index](#no-day-index) |
| A look back of 7 days is too short. 250 of 343 CoreS3 files came over a day late and 502 ePaper files 23 to 30 days late | The times are from the store and were not taken again. The code sets no limit on how late a file can be | Three looks, up to the whole Thing each month |
| Do not continue a listing from the last key | True. A late file has an older name and sorts before it | In the spec |
| A 404 does not say late, off or never | True, and no name can fix that | The spec says an empty slot is empty for now. `updated` helps, and the later looks find the file |
| Many requests, 193 GETs for a full day and about 71 listing pages a year | Follows from 96 files and 96 Items a day | A plain name does not change the number of files. A listing is the cheap way for the wide looks |
| No `catalog.json` or `collection.json` in the store | Not taken again. The board needs the owner fields, and the host job must run | Not part of this record. `integrating.md` has the steps |
| `month` and `day` come back as different types in DuckDB | True | `integrating.md` now sets `hive_types` |
| PM2.5 has two column names | True | Not part of this record. `integrating.md` explains it |
| 4,656 rows without a time are only on the ePaper card | True, again the same | `unsynced/` files are never uploaded. Since [0005](0005-record-only-with-time-and-setup.md) no new ones are written |

No finding shows a row loss that names from the time cannot avoid. The one
that is left needs [three faults together](#the-record-of-used-names).

A second independent review came on the PR the same day. Its findings are in
the rules above. They are a missing record read as damaged, two results for a
412, stores with create only off, files from a clock that was ahead, and the
model in this repo.

## Files with old names

They stay on cards, phones and stores for ever, and are never renamed or
rewritten.

| Who | What it does |
| --- | --- |
| Board | Lists, serves and uploads them under their old name, with the Item they have. Writes a new one only by the rules above |
| Crosslink check | A new pair has the same stem. The old rule stays for old pairs |
| Phone | Accepts both forms, in the archive, in the Item check and in the cloud |
| Reader | Finds them with a listing, the glob or the month Catalog. Names cannot be guessed. The same holds for the few new files with a boot name |

The first slot after the update can hold old names only, since the board has no
record yet. Plain names start with the next slot.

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
| `firmware/common/upload/src/os_upload_planner.*`, `os_upload_engine.cpp`, `os_upload_request.cpp` | Order in a slot, the name of the PUT with no ledger line, `exists` and `taken`, `Cache-Control` |
| `firmware/common/upload/src/os_upload_status.{h,cpp}` | The count of taken names on page 11 |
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
| `core/protocol/.../JsonModels.kt`, `feature/today/.../TodayCards.kt` and its strings, `core/sync/.../DeviceSession.kt` | No `int_s`, see [One slot length](#one-slot-length). The new count of taken names. The comment at `ReplyLimits` counts in 10 minute files, its limit stays |
| `core/demo/.../DemoSensor.kt`, `tools/make_parquet_fixtures.py` | New names, no `int_s` |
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
  repeated key. No file with other bytes may be booked as `exists`.
- A missing record with an old Thing id, and one with a new Thing id.
- A file of a future slot uploads while the clock is right again.
- Old and new names in one folder through LIST, LIST_SINCE, crosslink check,
  flash copy and upload.
- CrowPanel charts restored from new names, from old names and from both.

### Bench tests before it ships

A host test cannot show these. Each needs a dated bench record. Until then the
new names must not ship.

| # | Open risk | Test and pass |
| --- | --- | --- |
| 1 | The NVS save is slow, fills the 20 KB partition or fails while Wi-Fi, BLE and an upload run | Time each save on every board, read free entries before and after a day. No sample deadline missed, no entry count that keeps falling |
| 2 | A power cut repeats a name or loses more than the open file | Cut before the save, between save and rename, after the rename and between Parquet and Item. No name twice, finished files intact, cut file in quarantine |
| 3 | A card swap in a slot repeats a name | Swap cards inside one slot, with a real store. `_02` arrives, no `taken`, every row in the store. Then PUT other bytes under the next name first, and see the error in the log and the app |
| 4 | An old card or the flash fallback brings a name back | Run without a card, put it in, then put in an older card. Every file uploads once under its own name |
| 5 | FLUSH and a restart in one slot | Both files upload when the slot is no longer in use, in number order |
| 6 | A clock set back, or far ahead and then fixed | Do both. No name twice, the files from the future upload, real slots get plain names, note what `updated` says |
| 7 | An unreadable or full NVS record | Damage it and also remove it. Files of old slots get boot names, upload, and one line says so |
| 8 | Stores answer a repeated PUT or `Cache-Control` in another way | Upload to each supported provider. Only CoreS3 with source.coop has upload evidence today. A store without create only must be named in `upload-providers.md` |
| 9 | CrowPanel charts after a restart | Restore from old names, new names and a card with both |
| 10 | The phone mixes two days with the same `data_1300` | Sync two days over BLE and LAN and open both days in the app and in the cloud view. Every file once, in the right day |
| 11 | Stack, internal memory and image size | Static stack check and free memory on every board, CrowPanel image within its limit |
| 12 | The first boot after the update | Update a board with old files on its card. One slot has boot names, then plain names, and nothing uploads twice |
| 13 | More further files or boot names than expected | Run each board for 48 hours. Count `_02`, boot names and missing `sequence` numbers |

## What would reopen this

- A reader that cannot send more than one GET per day.
- A bench measurement that the NVS save is too slow or wears too much.
- Boot names in new files more often than a few per thousand.
