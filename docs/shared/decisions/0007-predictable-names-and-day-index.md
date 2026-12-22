# 0007 Predictable file names

**Accepted by the owner on 2026-12-22 and built.** No bench test is done yet, so
no row of [the bench list](#bench-tests-before-it-ships) is proven. A board on an
older image still writes names with a boot id.

## The naming rule

```text
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.parquet      13:00 to 13:15 UTC
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300.json         its STAC Item
<prefix>/thing=<uuid>/year=2026/month=10/day=24/data_1300_02.parquet   a second file of that slot
```

1. `HHMM` is the UTC start of a slot of **15 minutes, on every board**.
2. A further file of a slot gets `_02`, then `_03`, up to `_99`.
3. When the board cannot prove which numbers are used, it takes a **random free
   number from 10 to 89**, such as `data_1300_47`.
4. A file is uploaded once, and never while its slot is the one in use.
5. Boot id, row range and file counter are in the Item and the footer.

```text
^data_(?:[01][0-9]|2[0-3])(?:00|15|30|45)(?:_(?:0[2-9]|[1-9][0-9]))?\.(?:parquet|json)$
```

**This is the only name form**, in the spec, the firmware, the app and the tools
(owner, 2026-12-22). Any other name, `unsynced/` too, is ignored. It is not
listed, served, uploaded or charted, and **no code renames or deletes it**. The
lead moves such files by hand, before a board is updated, since a phone cannot
fetch them after. An open file is `data_1300.partial`.

Issue [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145).
The spec, stac-opensensor OD-2026-12-22-1, owns the name, the fields and the
reader rule. The page keeps its file name so links still work.

## What we do not do

| Idea | Why not |
| --- | --- |
| One plain name per slot | In two card copies 30 of 2,321 slots have more than one file, up to 9. A second `data_1300` is refused or replaces the first |
| Join the pieces on the board | It rewrites finished files, mixes boots under one footer, and a late piece still needs `_02` |
| A day index `_items.json` | Readers can work out the names, and the month Catalog lists the files with an Item |
| Take the next number after a 412 | It renames a finished file that a phone may hold, and does nothing on a store that never answers 412 |
| Use a number again when only its `.partial` exists | The next card can use it, and then the first card comes back |

## The record of used names

The owner can swap the card, so it cannot tell which names are used. The board
keeps one NVS blob of 192 bytes in the namespace `parquet`, bound to the
Thing id. It holds up to 8 **runs** of used slots, up to 33 **counts** of slots
with more than one file, and a **floor**, the newest slot whose count was dropped,
with the **highest number** ever dropped.

| The slot is | Name |
| --- | --- |
| In the counts | The next number |
| In no run | `data_HHMM` |
| In a run, after the floor | `_02` |
| In a run, not after the floor | One above the highest dropped number, which then counts on |
| In a run, not after the floor, and the record was lost | A random free number from 10 to 89, which then counts on |
| Any, but the record cannot be saved | A random free number from 10 to 89 above the one it could not save, and a `PARQUET ERROR` line |

- If the card or the flash already has that slot name **with any extension**,
  take the next free number, or draw again. Only an error of the root the file
  goes to stops it. If the **other** root cannot answer, the board prints
  `PARQUET ERROR operation=name-check` and the file takes a random number, so a
  bad internal flash never stops the card.
- To close a file, **save the record first and rename the `.partial` second**. A
  cut between the two skips a number and never repeats one.
- When the counts are full, drop the smallest, the oldest slot first and never
  the slot in use. When the runs are full, join the two nearest.
- **A missing or damaged record** becomes one run with a floor at the later of
  now and the newest file on the card and in flash. Old slots then get random
  numbers and new slots plain names. ESP-IDF 6.1.1 says `ESP_ERR_NVS_NOT_FOUND`
  for a damaged entry too, so missing means damaged, unless the Thing id was made
  in this same boot. The first boot after the update takes this path. While a
  folder cannot be read the record stays damaged and every number is random. The
  board keeps those names in RAM and puts them in the new record. A restart before
  that forgets them.
- **No number left up to 99.** The closed file keeps `.partial` and **moves to
  quarantine at once**, as `close_failed` does today, so the next file of the slot
  can open. It prints `PARQUET ERROR operation=name reason=slot-full` and adds one
  to the error count. Its rows stay on the card and are never uploaded.
  While it is open it is `data_HHMM_full.partial`. A slot has 90 samples, so one
  pass through it cannot need more than 90 files.

**Why 10 to 89.** A slot seldom has ten files, so a random number in practice only
meets another random one. A start at 89 still leaves ten numbers.

**Accepted limits.** A new Thing whose record was never lost and always saved
repeats no name. In these three cases a name can be used twice.

- **Lost record, random number.** The record is lost or not saved twice for one
  slot, the first file is on another card, and the draw hits, 1 in 80.
- **Lost record, plain name.** The record is damaged, the clock was ahead before,
  and the file from that time is on another card.
- **Record once lost, old slots.** This is **every updated board**, because its
  first boot finds no record. The highest dropped number is then unknown for the
  life of the Thing. An old slot whose count was dropped takes a random number
  again, also with an intact record. It needs a clock that is set back over old
  slots more than once. On the real header one old day, passed twice on two cards,
  repeated 258 names in 57,900 files, and none on a new Thing.

**A [model](https://github.com/walkthru-earth/opensensor-space-firmware/blob/23f25f64447fe8cf1b28835f3abe747ca5394b82/docs/shared/decisions/0007-slot-name-model.py), not a measurement**, with the random number in place of its boot
name and made-up fault rates set high. In 4.5 million files no name was used
twice and 1,247 were random. With faults ten times as frequent 931 were used
twice. A smaller record gave 58,599 random numbers, which a quick look misses. No
slot ran out of numbers.

**Size.** The build first had 32 counts in 252 bytes, 10 NVS entries. A CoreS3 has
few free entries ([NVS budget](../ble-sync-protocol.md#nvs-budget)), so the blob
is packed to 33 counts in 192 bytes, 8 entries. Fewer counts would save two more
and were refused. On a new Thing they repeat no name, but after a lost record a
dropped slot takes a random number again. One day passed twice on two cards then
repeated a name in 2,002 of 3,000 model runs with 17 counts, 1,836 with 32 and
1,824 with 33.

**Cost.** About 96 saves a day of 8 of the 630 NVS entries, one or two
erases a day for each page, by arithmetic.

## When the store already has the name

Today every 412 counts as done (`classify_put` in `os_upload_policy.cpp`), which
hides a lost file. The build tells two cases apart. Azure 409
`BlobAlreadyExists` is treated the same way.

| 412 on | The board |
| --- | --- |
| The [remembered PUT](#the-remembered-put), so our own retry | Ledger etag `exists`. Counts in `done` |
| Any other name | Ledger etag `taken`, `PARQUET ERROR operation=upload reason=taken`, `last_err` set. **Never counts in `done`**. The upload goes on with the next file, and this one stays on the card |

- **An Item is uploaded only after its Parquet is `sent` or `exists`.** The Item
  of a `taken` Parquet would describe other bytes, so it stays on the card, out
  of `queued` and out of the Collection. The planner already sends the Parquet
  first, but any ledger line lets the Item follow (`plan_next`).
- **Status.** Page 11 gets one key, `taken`, a u32. The archive walk counts it
  like `queued`, null before the first walk, so it is still there after a
  restart. Page 11 grows to at most 467 of 470 bytes, `proto` stays 3.
- **App.** Above 0, the cloud upload card warns, in both languages, that the
  store already holds these names and the files are still on the card.
- A false `taken` is possible and loses no rows. A restart can give one, and a
  card copied without `upload/ledger` gives one per object.
- **A store with create only off gives no 412**, such as the presets for
  Backblaze B2 and Garage. There the second file replaces the first with no error.

### The remembered PUT

A 412 is our own retry only when the store may hold the bytes we sent. The
board remembers one PUT, as object name, size, CRC-32 and `ledger_id()`. A 412
must match all four. In NVS the name is packed to 4 bytes and the entry to 24.

- **Remembered**, when the whole body was written and then no answer came, or a
  5xx that is not throttling, or a 2xx whose ledger line is not written yet.
- **Not remembered**, after a failed DNS, connect or TLS, a busy client, a body cut
  or a read error before its end, any 3xx or 4xx, 412 included, throttling such
  as 503 `SlowDown`, or a 2xx when the bytes sent are not the bytes hashed before.
- Such a result changes nothing, so an earlier remembered PUT stays. A new one
  replaces it, and the old file can then give one false `taken`.
- **Cleared** when its ledger line is written, when the target changes and at a
  factory reset.
- A lost answer, a 5xx and a failed ledger write also go to NVS `osup/put`, read
  at boot and erased when cleared. A reset before that save can give one false
  `taken`, never a false `exists`.

**Limit. The lost answer may itself have been a 412.** Then the retry says
`exists` for other bytes, and the file counts in `done` with no error. It needs
a name used twice, by the faults above, and a reply lost on that same PUT. The
file is still on its card. An alarm on every lost reply would be false nearly
every time. A real check must read the object, and a write only key cannot, so
none is planned.

## Each case

No case below loses a finished file.

| Case | What happens |
| --- | --- |
| Restart in a slot | The open `.partial` goes to quarantine with its rows, as today. New rows get the plain name when the slot has no finished file, else the next number |
| FLUSH, or a location, mobility, deployment or codec change | The open file is finished, the next number follows |
| Clock set back | A used slot gets the next number, or one above the highest dropped number when it is not after the floor |
| Clock far ahead, then fixed | The wrong slots are a run of their own and upload at once. Real slots get plain names. `updated` stays ahead |
| Card swap, flash fallback and copy back ([0004](0004-flash-fallback-archive.md)) | All share the record in NVS, so the next file goes on with `_02`. An old card uploads late under its own names |
| Rows held before the first UTC ([0005](0005-record-only-with-time-and-setup.md)) | Named by their own slot |
| Factory reset or erased NVS | New Thing id, new folder, new record |

## One slot length

One constant of 900 s in `os_logger_cadence.h`. The serial command
`parquet interval` with its `PARQUET CONFIG` line, `rotation_seconds`, the
`interval_s=` in log lines, `int_s` in STATUS, the app row "new file every" and
`opensensor:rotation_interval_s` in the spec go. The footer keeps
`rotation_interval_s`, always 900.

## How a reader finds a file

The rule is in [integrating.md](../integrating.md#find-a-file-from-the-time) and
the spec. Asking for names is a **quick look**. It misses a file behind two
skipped numbers and most random numbers, and `updated` counts only files with an
Item. Only a listing is complete.

Uploads go oldest first, the files of a slot in number order, the Collection
last. `collection.json`, README.md and AGENTS.md get `Cache-Control: no-cache`,
on Azure `x-ms-blob-cache-control`. Without it Google Cloud Storage lets caches
keep a public object for
[one hour](https://docs.cloud.google.com/storage/docs/metadata#cache-control).

## Review by an outside developer

They read the store and two card copies and prefer unique names and a listing.
The owner chose names from the time. Their main finding is true. Plain names
alone lose 1,272 of 207,227 rows in a create only store, so `_02` and the record
exist. Their other points are in `integrating.md` and the spec.

## Files to change in the build

Every branch for another name, slot length or Item form goes. Do not add one.

**Firmware**, in `firmware/common/` unless a path says more.

| File | Change |
| --- | --- |
| `logger/src/os_logger_slot_names.h`, new | The record, the naming rule and the name parser, host testable |
| `logger/src/os_logger.cpp` | `create_file`, `finalize_file`, `write_sidecar`, NVS load and save, `slot-full`, [one slot length](#one-slot-length) |
| `logger/src/os_logger_directory.h` | `crosslink_pair` takes a same stem pair, and `data_HHMM.partial` with a random number of that slot, for a cut after a failed save. Boot quarantine takes only a `.partial` this firmware can have written, since no code renames a file with another name |
| `os_logger_list_since.h`, `os_logger_flash_copy.h`, `src/sync_codec.h` | The one form. The `unsynced/` branches go. Flash copy skips other names and keeps them in flash |
| `os_logger_footer.h`, `os_logger_upload_render.cpp`, `stac/src/` | `file.counter`, the text of AGENTS.md, Item `id` with the date, the three fields, one `parent` |
| `upload/src/os_upload_policy.*`, `os_upload_planner.*`, `os_upload_ledger.*`, `os_upload_engine.cpp`, `os_upload_status.*` | No upload while the slot is in use, number order, the remembered PUT, `exists`, `taken` and its count, no Item for a `taken` Parquet |
| `upload/src/os_upload_http.h`, `os_upload_device.cpp`, `os_upload_request.cpp`, `os_logger_upload.cpp` | Say whether the whole body was written, which `TransportError` does not. `Cache-Control`, `osup/put` |
| `firmware/esp-idf-crowpanel-epaper/logger/history_restore.cpp`, `restore_order.h` | Order by day, `HHMM` and number. The boot comes from the footer |
| `tools/compact_archive.py`, `parquet_device.py`, `opensensor_client/client.py`, `analyze_discharge.py`, `contract_copies.json` | The one form, the boot from the footer, the pin of the merged spec commit |

**Mobile**

- `FileIdentity.kt`, `FileGrouping.kt`. Only the one form, the date of the Item id
  from the path, and the number of a further file on screen.
- `CloudCatchUp.kt`, `HivePartition.kt`, `SyncPlanner.kt`, `RoomArchiveIndex.kt`,
  `ArchiveIndexRepair.kt`. Key files by the full path, or `data_1300` of one day
  hides that of another. Files with other names stay on disk, and no repair or
  cleanup deletes them.
- `FileItems.kt`, `ThingCollections.kt`, `OpenSensorFooter.kt`, `JsonModels.kt`,
  `TodayCards.kt`. The new Item fields, `file.counter`, no `int_s`.
- `UploadTarget.kt`, `CloudUploadCard.kt`, both string files. `taken` and its warning.

Tests, fixtures and docs of both repos follow, with an entry in
`mobile-migration.md`. Find them by `data_HHMM_`, `unsynced`, `int_s` and
`parquet interval`.

**Order.** The spec PR merges. The lead moves the old files off the cards, phones
and stores, **and empties the internal flash of each board**. With a card in, the
firmware of today copies the flash files to it, and the lead checks that none is
left. After the update nothing copies or serves them, and they take room from the
fallback. Then app and firmware ship together, with a new firmware identity, and
every board is flashed again.

### Host tests the firmware PR must have

- Each row of [Each case](#each-case) that a host test can reach, and a random run
  like the model on the real header. No name twice while the record is intact.
- A cut before the save, between save and rename, and after the rename.
- A missing record with an old and a new Thing id, a failed save, and a slot with
  no number left, which keeps every row and prints the error.
- **After a full slot the next file of that slot opens**, since the closed one is
  already in quarantine, and its rows are kept too.
- A lost answer, then a failed connect, then a 412 for the same bytes, gives
  `exists`, also with a restart in between. After a target change it gives `taken`.
- **A failed connect, a TLS failure, a cut body or a refused PUT, then a 412, gives
  `taken`.** It is never in `done` and is still counted after a restart.
- **The Item goes after `sent` and `exists`, and never after `taken`.** Then it is
  not in `queued` or in the Collection.
- A file of a future slot uploads after the clock is right again.
- **Files with other names stay byte for byte** through LIST, LIST_SINCE,
  crosslink check, flash copy, upload and chart restore, and appear in none.

### Bench tests before it ships

**Every row must pass, with a dated bench record, before a release.** **R** marks
the tests the independent reviewer asked for.

| # | Test | Pass |
| --- | --- | --- |
| 1 R | NVS full, and a day with Wi-Fi, BLE and upload, on every board. Time each save | No missed sample, free entries do not keep falling, a failed save gives a random number |
| 2 R | Cut power before the save, between save and rename, after the rename, and between Parquet and Item | No name twice, finished files intact, the cut file in quarantine |
| 3 R | Delete only the name record and swap the card in the same slot. Also damage it | Old slots get random numbers, one line says so, every row is in the store |
| 4 R | Lose an upload reply, with and without a restart. Also reset during the PUT | No error in the first two, at most one false `taken` after the reset, the file is in the store |
| 5 R | Set the clock ahead, close a file, correct the clock. Also set it back | The file uploads at once, no name twice, real slots get plain names |
| 6 R | Fall back to flash in a slot, copy back to another card, put in an older card | Every file uploads once under its own name |
| 7 R | Swap cards in a slot, on a store with create only off and on one with it on | Both files are in the store |
| 8 | PUT other bytes under the next name first | `taken` in the log, on page 11 and in the app, also after a restart. Not in `done`, and no Item in the store |
| 9 | FLUSH and restart in one slot | Both files upload after the slot, in number order |
| 10 | Upload to each supported provider. Only CoreS3 with source.coop has evidence today | A repeated PUT and `Cache-Control` work as `upload-providers.md` says |
| 11 | Restart the CrowPanel with several files in one slot | The charts come back |
| 12 | Sync two days with the same `data_1300` over BLE and LAN | Every file once, in the right day |
| 13 | Update a board and an app that still hold files with old names | They are not listed or uploaded, and none is changed or gone |
| 14 | Each board for 48 hours, with free memory, stacks and image size | Every `_NN` and missing `sequence` is explained, all limits hold |

## What would reopen this

- NVS saves that are too slow or wear too much on a board.
- Random numbers in new files more often than a few per thousand.
