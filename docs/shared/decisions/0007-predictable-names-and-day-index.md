# 0007 Predictable names and a day index

| | |
| --- | --- |
| Status | Proposed. The lead recommends it after independent review on 2026-12-22, pending owner sign off on [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145). Not built |
| Date | 2026-12-22 |
| Review | [Independent review](https://github.com/walkthru-earth/opensensor-space-firmware/pull/306#issuecomment-7931356060) of `22669d9` and the [second check](https://github.com/walkthru-earth/opensensor-space-firmware/pull/306#issuecomment-7931839794) of `c4567c7`, whose narrower first version is taken here |
| Issue | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145), owner questions of 2026-12-22 |
| Code | None yet. The change would sit in `firmware/common/upload/` and `firmware/common/logger/src/os_logger_upload*.cpp` |
| Read at | Firmware `21ca104`, stac-opensensor [`dbcc4a41`](https://github.com/walkthru-earth/stac-opensensor/blob/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/PROFILE.md), mobile [`d645e681`](https://github.com/walkthru-earth/opensensor-space-mobile/tree/d645e68103c194df369b2290b9ead91deb0bcfdb) |
| Related | [0001](0001-standalone-thing-stac.md), [0002](0002-small-parquet-files.md), [0004](0004-flash-fallback-archive.md), [0005](0005-record-only-with-time-and-setup.md), [0006](0006-upload-to-any-object-storage.md), bridge decisions 13, 16 and 33 |

## The two questions

1. Can the firmware publish one STAC collection of all JSON Items when a day
   ends and a new one starts?
2. Other systems, such as OpenAQ, will ask for files by name and wait for them.
   Can they work out the name from the time alone?

## Proposal in short

One new object answers both. The Parquet and File Item names stay as they are.

```text
<prefix>/thing=<uuid>/year=YYYY/month=MM/day=DD/_items.json
```

- `_items.json` is a STAC ItemCollection, a GeoJSON FeatureCollection whose
  features are the File Items of that UTC day, copied byte for byte.
- The path needs only the Thing UUID and the UTC date.
- The board writes it to the object store with the first upload of a day, again
  at most once per UTC hour while the day is open, and once more after the day
  has ended and every file it knows of is up. That last one says
  `"opensensor:closed": true`.
- `closed` is a hint and not a promise. It means the day is over and the board
  knows of nothing left to send. A card the board no longer holds may have more.
- A late file writes the index again with more Items. The board replaces an
  index only when its own record shows that no Item is dropped.
- The board publishes no index for days before the feature started on that
  store, and none for the day it starts. Only a host can cover those days, and
  that host tool does not exist yet.
- Athena skips files that start with `_`, says its
  [guide](https://docs.aws.amazon.com/athena/latest/ug/troubleshooting-athena.html).
- A reader polls one URL and follows the hrefs. It never guesses a Parquet name
  and never lists a bucket.
- A reader that does not know our Things starts at the root `catalog.json`,
  which links every Thing. The catalog host writes it, and that job
  ([stac-opensensor #14](https://github.com/walkthru-earth/stac-opensensor/issues/14))
  must run in every public store. The day index does not replace it.

This is option B below.

## The outside reader

The network should be easy to join. So the first test is a reader with a clock,
a store address and no knowledge of our ids.

| Step | HTTP GET only | S3 list |
| --- | --- | --- |
| Find the Things | GET `<prefix>/catalog.json`, one `child` per Thing. **Missing today**, no host job writes it. On source.coop `opensensor-space/catalog.json` exists, but it is another catalog with no Things, so the job must merge with it or use another prefix | List `<prefix>/` with delimiter `/`, which gives each `thing=<uuid>/`. Works today |
| Find a day | GET `thing=<uuid>/year=YYYY/month=MM/day=DD/_items.json`. **Missing today**, this record adds it | List the day folder. Works today |
| Know the day is over | `opensensor:closed`, a hint | No sign today. The same field, after this record |
| Get values | Window means in the Items, or GET each Parquet href | The same |

The UUID stays in the path. It never changes for a Thing, so a reader learns it
once, as IQAir and CPCB do with a station list. The boot id and counters in a
file name change all the time, and no reader can learn those.

Boards hold upload only keys and cannot share a file, so a day file for the
whole network would be a later host product.

## What exists today

The names, checked in the code.

| Fact | Where |
| --- | --- |
| A dated file is `data_HHMM_<boot>_<first>-<last>-<attempt>.parquet`. `HHMM` is the UTC window start. Boot, sequence and attempt cannot be known from outside | `firmware/common/logger/src/os_logger.cpp:988` and `:1374` |
| The File Item takes the same stem with `.json` | `firmware/common/logger/src/os_logger.cpp:1183` |
| The object key is the prefix and the archive name, unchanged | [0006 object layout](0006-upload-to-any-object-storage.md#object-layout) |
| Parquet and Items are create only. A 412 is recorded as already uploaded | `firmware/common/upload/src/os_upload_policy.cpp:458`, `os_upload_engine.cpp:586` |
| The board overwrites `collection.json`, README.md and AGENTS.md after each batch | `firmware/common/upload/src/os_upload_engine.cpp:599` |
| The month Catalog that links every Item is written by a host tool that does not exist yet | `PROFILE.md` lines 71 and 377, `firmware/common/upload/AGENTS.md` "Not built yet" |
| No day level object exists. The profile has no day Catalog | [0006 device and host](0006-upload-to-any-object-storage.md#device-and-host) |

A window can hold several files, after a reboot, a `FLUSH`, a clock correction,
or a location or codec change. A full file closes early at eight row groups.

The uploader is built into all four board images (#281, #284) and stays off
until the owner sets a target. Only CoreS3 with source.coop has bench evidence
(#297).

### Who depends on the names

A change of the Parquet name touches all of these. A new object beside the
files touches only the upload code and the profile.

| Repo | Places |
| --- | --- |
| Firmware, `firmware/common/` | `src/sync_codec.h:87`, `logger/src/os_logger.cpp:1539`, `os_logger_list_since.h:340`, `os_logger_directory.h:367` and `:410`, `os_logger_flash_copy.h:271`, `stac/src/os_stac_item.cpp:152`, `upload/src/os_upload_policy.cpp:196`, the ledger and planner, and `tools/compact_archive.py:76` |
| Mobile | `FileIdentity.kt:29`, `HivePartition.kt:31`, `FileItems.kt:166-193`, `CloudCatchUp.kt`, `FileGrouping.kt:62`, `ThingCollections.kt:379` and `:394` |
| stac-opensensor | `PROFILE.md:65-99` and `:148-162`, `scripts/canonical.mjs:68`, `:146` and `:209`, `scripts/checks.mjs:379` and `:511`, `scripts/portolan.mjs:313` |

## How consumers fetch data

### OpenAQ

OpenAQ pulls. We found no push API for providers in its docs or repos. The
concern is right, since three of its active adapters build a file name from
the date or hour.

| Adapter | How it finds data | Active |
| --- | --- | --- |
| [IQAir](https://github.com/openaq/openaq-lcs-fetch/blob/c173b7f8f26c8233acae9e20b4059471fd90c79f/fetcher/providers/iqair.js#L128-L185) | `<station>/<station>-YYYY-MM-DD.csv` for the current UTC day, scheduled hourly. Before 12:00 UTC it also reads the day before "to fill gaps" | Yes |
| [CPCB](https://github.com/openaq/openaq-lcs-fetch/blob/c173b7f8f26c8233acae9e20b4059471fd90c79f/fetcher/providers/cpcb.js#L75-L83) | The bucket object `v1/cpcb-YYYY-MM-DD.csv`, with no listing | Yes |
| [AirNow](https://github.com/openaq/openaq-fetch/blob/a549ca1594da355ea2299db2daf07c1aa9f46f66/src/adapters/airnow-http.js#L85-L89) | `HourlyData_yyyyMMddHH.dat`, about one hour behind the clock | Yes |

Most other low cost sensor adapters call the provider's HTTP API.

- `openaq-fetch` says it is in "maintenance-only status" while OpenAQ moves to
  a new process. The newer
  [openaq-transform](https://github.com/openaq/openaq-transform/tree/ca90a310659501b95b8421d173615c19c7a03c2a)
  library builds URLs from a template and can read the next URL from a JSON
  response.
- openaq-transform ships JSON, CSV, TSV and XML parsing and no Parquet parser.
  Its `s3://` reader is a commented stub. So a predictable Parquet name alone
  would not make our files readable there. A JSON day file would.
- The [FAQ](https://docs.openaq.org/about/faq) asks for an open licence,
  concentration values, coordinates and times, a frequency "between 10 minutes
  and 24 hours", and stationary ground level sensors. Fixed Things with a 900 s
  window fit on frequency. OpenAQ must still say whether an H3 resolution 8
  cell is precise enough. Moving Things do not fit.

OpenAQ also publishes one file per location and day at a
[fixed name](https://docs.openaq.org/aws/about) and says files "may be
retroactively patched". A day file that can be rewritten is normal there.

### Others

- **DuckDB** lists the store for a
  [glob](https://duckdb.org/docs/current/core_extensions/httpfs/s3api#globbing)
  and needs no fixed name.
- **Athena** computes the folders with
  [partition projection](https://docs.aws.amazon.com/athena/latest/ug/partition-projection.html)
  and reads every file in them. The `data_*.json` sidecars already beside the
  Parquet may break a Parquet table. That risk exists today and needs its own
  test.
- **A STAC crawler** follows links. The year and month Catalogs it needs wait
  for the host tool.
- **Any reader that can list** may ask for the prefix `day=DD/data_1300_` and
  get every file of that window. This works on source.coop, tested 2026-12-22.

## Options

| | A. `data_HHMM.parquet`, then `data_HHMM-1.parquet` | B. Unique names and a day index by the board | C. Alias or daily file by the uploader or a host | D. List by the `data_HHMM_` prefix | E. The host's month Catalog |
| --- | --- | --- | --- | --- | --- |
| Name known from time | The first file only | The index | The alias or daily file | The prefix | `month=MM/catalog.json` |
| Several files in a window | A reader cannot know if `-1` will come. After a reboot the first file holds part of the window | All listed | An alias has the problem of A. A daily file merges all | All listed | All listed, titled with the window |
| Flash copy (0004) | Card and flash can both make `data_1300.parquet` with different rows. The flash one goes to `flash-conflict/`, which never uploads | Listed after its upload | Host merges later | Appears after its upload | Listed at the next host run |
| Immutable Parquet | At risk. After a card swap the new file meets the old key, gets 412 and is recorded as uploaded, so its rows never reach the store | Kept. Only the index is rewritten | Kept. Derived data is rewritten | Kept | Kept |
| HTTP only reader | Works for the first file only | Works, given the Thing | Works, given a host | Cannot work | Works, given a host. Links only, so one more GET per Item for values |
| Cost | Every row of the names table, new fixtures in three repos, and a rule for old files | One object kind in the uploader, a profile section, and one more overwrite right in each owner's key policy | A host in every store, or double upload | Docs only | A host in every store, run after each upload |
| Fails when | Card swap, reboot, flash fallback | The board is offline, like every upload | No host runs. An alias in the tree doubles rows | The reader has only HTTPS or no list right | No host runs, or it runs late |

A is refused because it can lose rows without an error. C is a good later
addition, see [compactor](#a-later-daily-parquet-file). D needs no work and
should be documented.

E is the closest rival. It is already in the profile and needs no firmware
change. B is still better for three reasons. A single owner's bucket works with
only the board and no server. It does not wait for a host run, though an Item
can be about one hour late because of the hourly limit. The reader gets values
and an end of day hint in one GET. E stays as the STAC link tree, and both are
needed for a complete public store.

In the review's simulation a reader of fixed names that tries `-1` and `-2`
found 189 of 190 files, and an index reader that checks recent days found all
190. So the case against A is the lost rows and not the reader.

Inside B, a day Catalog was refused because the profile asks each Catalog for
its own README.md and AGENTS.md, and its links carry no values. An index per
hour was refused because it adds 24 names a day, and IQAir shows that OpenAQ
already reads one growing file per day.

## The day index

### Shape

```json
{"type":"FeatureCollection","features":[<File Item>,<File Item>],"links":[],"numberReturned":2,"opensensor:closed":false}
```

- An ItemCollection is defined in the
  [STAC API spec](https://github.com/radiantearth/stac-api-spec/blob/604ade6158de15b8ab068320ca41e25e2bf0e116/fragments/itemcollection/README.md),
  not in core STAC, which moved it out. It is GeoJSON "augmented with foreign
  members", so the extra field is allowed. The profile must call it a
  companion file and not part of the link tree.
- Features sort by file name in byte order.
- It sits in the same folder as the Items, so every relative href inside a
  copied Item still points at the right object.
- A reader joins each asset href with the URL of `_items.json`. The review found
  that pystac 1.16.1 and stac-js do not do this for a copied Item.
- Content-Type is `application/geo+json`.
- Cache-Control is `no-cache`, see [Stores](#stores).
- Each Item already has the mean, minimum and maximum of each measured column
  for its window. A JSON only reader can use 15 minute means and skip Parquet.
- A Parquet file with no File Item, such as one with no located row, is not in
  the index. The glob still finds it.

### When the board writes it

1. Only Items that are in the upload ledger are listed, so the index never
   names an object that is not up.
2. In a batch the order is files, then `_items.json`, then README.md, AGENTS.md
   and the Collection.
3. While the UTC day is open it is written at most once per UTC hour.
4. `closed` is worked out again for each write. It is true when trusted UTC is
   past midnight, no open file, RAM batch or held row (0005) belongs to the day,
   nothing of the day is waiting on the card or on flash, and the day is after
   `gap through`. So it may go back to false after a wrong clock is fixed.
5. A board that was off at midnight writes the last index after its next start.
   The upload census finds the day.
6. A day with no Item has no `_items.json`.
7. A Thing with no card cannot upload today, since the ledger needs the card.
   Its flash files, and their index, go up after copy back.

### When the board may replace it

Upload keys cannot read, so the board cannot look at the published file. It
keeps three things in NVS, on the device and not on the card.

| Kept | Meaning |
| --- | --- |
| One record per UTC day, 8 at most | The number of listed Items and a hash of their names in **ledger order**. The ledger is append only, so a late file is at its end even when its name sorts first |
| `since`, one date | From this day on, a missing record proves that the board published nothing |
| `gap through`, one date | No day up to this date says closed |

The whole rule for a day that is due

1. **A record exists.** Check that the first `n` distinct Item names in the
   ledger still give the stored hash. If not, leave the published index alone,
   move `gap through` to at least that day and log it. If they do, save the new
   count and hash, then overwrite.
2. **No record, and the day is on or after `since`.** Save the record, then
   write.
3. **No record, and the day is before `since`.** Skip it.

Every listed sidecar must also be readable and match the size and CRC-32 of its
ledger line. If not, nothing is saved or sent. The record is saved before the
send, so a lost reply or a power cut leaves a record that the next try can
check. All writes are plain overwrites, so Backblaze B2 and Garage need no
special case.

**What changes `since`.** It only moves forward, except when NVS is erased.

- It becomes tomorrow when the records are first created, and after an erase.
- It becomes tomorrow, with an empty table, when the destination or the Thing
  id changes. The destination is what `ledger_id()` covers
  (`os_upload_target.h:306`), the kind and flavour, endpoint scheme, host and
  port, bucket or container, product, account and prefix. A new key or region is
  not a change.
- Two endpoint names for one bucket count as two destinations. So does going
  back to an earlier one. The board cannot tell, and tomorrow is
  safe unless the clock is behind.
- When the table is full the oldest day is dropped, and `since` becomes at least
  the day after it.

**What changes `gap through`.** A card change moves it forward to today,
never back, as soon as UTC is trusted. The new serial and the date are saved
together, so a restart before UTC is trusted does not hide the change. The
serial is compared at each mount and before every index write, closed ones
included, also when the new card has sent no Item. The logger already reads the
FAT volume serial of the card through a hook (`os_logger.h:134`), and all four
board apps set it. The last value goes to NVS, 4 bytes. It must be the raw serial and not the LIST_SINCE
mount epoch, which also counts copies from flash. Today the worker reads the raw
serial in `measure_volume()` (`os_logger.cpp:2570`) and keeps only the shifted
`mount_epoch`, so the firmware PR must keep the raw value there. A
serial of 0 means unknown and counts as a change. A cloned card has the same
serial, and then only the hash can notice.

**The price.** The archive from before the feature, the day it starts and the
day of each destination change get no `_items.json`. Only a host that lists
the bucket can cover them. An owner with no host has the Items and the Parquet
files for those days, but no day file.

### Known limits

- With all faults combined, the review's model still published an index with
  fewer Items in 50 of 8,000 runs. None of them said closed wrongly. The traced
  one needed a clock ten days ahead, erased records and a swapped card. These
  are model numbers with made-up fault rates, not field rates.
- A clock that runs behind can break the rules when a second card is involved.
  In 5,000 runs per case of the same model, two cards gave 7 wrong `closed`
  values. Two cards with two names for one bucket gave 82 indexes with fewer
  Items and 18 wrong `closed` values.
- One card gave no failure with any single fault, the clock ahead or behind
  included. Two cards with one other fault gave none while the clock was not
  behind. A second, smaller model by the author gave none in 60,000 runs.
  Neither is the engine.
- In a failed case a reader sees an index that lost Items it had before. The
  Items themselves are still in the store. The reader keeps what it already
  has, and the host repairs the day with `_items_rebuilt.json`.
- A store that applies two writes in the wrong order can keep the older index.
  The next write corrects it, or the host does after the last one.
- A board that goes silent after a wrong clock may leave `closed` wrong.

**The data is not at risk in any of these cases.** The index goes to its own
key. Parquet files and Items are create only (`os_upload_policy.h:129`), and
the uploader has no delete (`os_upload_device.cpp:165`). On a store with create
only off, a repeated PUT of a unique name sends the same finalized file again.
Only the index can be short or late.

### Rules that were tried and dropped

Earlier drafts had a confirmed flag, a create only first write with an
exception for its 412, a settle line in the ledger, records for two
destinations and a mark per day. With a second card they could still replace
an index with a shorter one or close a day with Items missing. A record saved
only after a 2xx could freeze a day when the reply was lost. Fewer rules did
better in the review's model.

### Two files, one writer each

| File | Writer | `opensensor:closed` |
| --- | --- | --- |
| `_items.json` | The board only | Always there |
| `_items_rebuilt.json`, same folder and shape | A host that lists the bucket | Left out |

A host never writes `_items.json`, because the board cannot see that change and
would replace it. Neither file wins. Both hold copies of Items that never
change, so a reader takes the union by Item `id`.

A job that copies a private intake product to a public one is a transport and
not a writer. It copies `_items.json` unchanged each time it changes, after the
files it lists, with its Cache-Control.

### What a reader does

- Poll today and the **7 UTC days before**, closed or not, with `If-None-Match`
  where the store supports it. The board's table holds these 8 days when it
  records every day.
- For any older day also try `_items_rebuilt.json`, even when `_items.json`
  says closed, and take the union.
- Never forget an Item because a later index does not list it.
- Order rows by time and drop repeated Thing and time pairs, as the profile
  already asks.
- With an S3 list, the folder itself is always the full answer.

### Stores

| Store | Cache behaviour | What the board sends |
| --- | --- | --- |
| Google Cloud Storage | A public object with no Cache-Control is served with [`public, max-age=3600`](https://docs.cloud.google.com/storage/docs/metadata#cache-control), so a reader could see an index one hour old | `Cache-Control: no-cache` |
| Azure Blob | The stored value comes from its [own header](https://learn.microsoft.com/en-us/rest/api/storageservices/put-blob) | `x-ms-blob-cache-control: no-cache` |
| S3, R2, source.coop and other S3 stores | Cache-Control is object metadata. A CDN in front may have its own rules. The source.coop proxy sent `no-cache` by itself on 2026-12-22 | `Cache-Control: no-cache` |

`If-Match` could check the old index on the store, but on S3 it
[needs `s3:GetObject`](https://docs.aws.amazon.com/AmazonS3/latest/userguide/conditional-writes.html)
and our keys are write only.

Keys made from today's [how-to](../upload-providers.md) may overwrite only the
three Collection files. On AWS each owner must add
`thing=<uuid>/year=*/month=*/day=*/_items.json` to the overwrite rule. Google
Cloud needs the same in its custom role condition.

### What must change in today's engine

An index failure must not stop or delay Parquet and Item uploads. Today it
would. A 401 or 403 is a stop class (`os_upload_status.h:94`), and
`Engine::fail` then stops the whole task until the key changes
(`os_upload_engine.cpp:489`). Any other failure backs off the whole task, an
Azure 409 included. The review saw one refused overwrite stop all uploads.

- The index gets its own error, failure count and retry time. It never calls
  `Engine::fail` and never touches `policy_`.
- A 401, 403 or other refusal pauses the index only, until the target or key
  changes or the board restarts.
- A 409, 429, 5xx or a lost link backs off the index only. The next file PUT
  finds out by itself whether the store is down.
- An index failure does not hold back README.md, AGENTS.md or the Collection.
- Each pause prints one serial line with the day and the reason, and no secret.

The upload test in the app writes under `_probe/` and does not try
`_items.json`, so it passes with an old AWS policy. Page 11 shows no index
error either, because the wire does not change (decision 5). An owner sees the
problem only in the log. The how-to must say this.

### Is it possible on the device

Yes by design. Nothing here was measured on a board.

Real sizes come from one bench Thing on source.coop for UTC day 2026-12-19.

| Measure | Value |
| --- | ---: |
| Items in the day, 900 s window | 96 |
| All 96 Items joined, before the `closed` field | 376,837 bytes |
| Parquet of the same day | 2,209,712 bytes |
| 144 Items joined, projected | about 565 KB |
| Upload per day if written hourly | about 4.7 MB |
| Upload per day if written after every window | 18.3 MB |

- **Memory.** No JSON is built and no whole file sits in RAM. The body is a
  short head, the sidecars with commas between them, and a tail, streamed in
  the uploader's two passes.
- **Sampling.** Each read is one bounded worker job. The hash pass reads 4096
  bytes and the send pass 1024 (`os_upload_scratch.h:19`), so 96 Items need
  about 480 reads and 144 Items about 720.
- **Restart.** The record also keeps whether its last send got a 2xx, and the
  `closed` value it sent. A day is due when the ledger has more Items, when
  `closed` would change, or when the last send is not confirmed. This flag only
  decides when to send and never whether a replace is allowed.
- **NVS.** Eight small records, two dates, the destination id and the card
  serial. The firmware PR measures the free entries first.
- **Stack.** The upload task measured 10,064 of 11,072 bytes in
  `tools/stack_budget.json`, so the new code has about 1,000 bytes.
- **Limit.** One Item may reach 426,832 bytes for a Thing that crosses many
  cells. An index over a fixed limit, 4 MiB proposed, is skipped and logged.

On a laptop pystac 1.14.1 opens the joined file as 96 Items, and DuckDB and
JMESPath read it. The Portolan validator rashid at `3ffa10f4` gives the same
findings for the stac-opensensor examples with and without the new files.

### A later daily Parquet file

A host could also write one Parquet file per Thing and day at a fixed name,
under a separate prefix (bridge decision 13). It waits for 0002, who runs the
host, and for stac-opensensor
[#6](https://github.com/walkthru-earth/stac-opensensor/issues/6) and
[#8](https://github.com/walkthru-earth/stac-opensensor/issues/8). The day index
waits for neither, since it only copies published Items. The host's
`items.parquet` ([#10](https://github.com/walkthru-earth/stac-opensensor/issues/10))
is for history and not for polling.

## What changes, in order

| PR | Repo | Content |
| --- | --- | --- |
| 1 | stac-opensensor | `PROFILE.md` layout, writers and a Day index section with the reader rules, `closed` as a hint, `_items_rebuilt.json` and the union by Item `id`. A reference builder in `canonical.mjs`, checks, examples, changelog and decision register. One line about `_items.json` in the Collection README.md and AGENTS.md renderers, with new fixtures. No schema, footer or template change, so `dict` and `desc` stay |
| 2 | Firmware | New object kind in `os_upload_policy`, planner, engine, ledger and `os_logger_upload.cpp`. The index error state, `Cache-Control` and the NVS record. Pinned fixtures and the Markdown renderer follow PR 1. The required tests below with mutants, stack budget, four board builds, a new firmware identity. Docs in the same PR are `telemetry-pipeline.md`, `integrating.md`, `upload-providers.md` with the wider overwrite rule, record 0006, `firmware/common/upload/AGENTS.md` and `mobile-migration.md` |
| 3 | Mobile | A test that the cloud catch up skips `_items.json`. `CloudCatchUp.kt` already files any name that is no dated Parquet under `NOT_A_DATA_FILE`. No wire or screen change |
| 4 | Host job, stac-opensensor #14 or `upload-catalog` | Writes the root Catalog, which an HTTP only reader needs to find Things. Started 2026-12-22. It reads only `data_*.json` as Items. It writes `_items_rebuilt.json` for days before `since` and for days that need a repair, never `_items.json` |

PR 2 waits for PR 1, because the spec is the contract. PR 3 can land with
PR 2. An OpenAQ adapter waits for the owner action below and blocks nothing.

### Required tests for the firmware PR

1. A closed day gets a late file whose name sorts first. The index is replaced,
   has every Item and says closed.
2. Card A until noon, card B until 15:00, then card A again. The store has 96
   Items, the index has the 84 of card A and it never says closed.
3. Card A offline all morning, then card B from noon. The day never says closed.
4. The same morning on card A with no record. Then the card fails, flash takes
   the afternoon, and card B goes in the next day. The day never says closed.
5. The reply to the first write is lost, and power is cut before and after each
   record write. The index still grows afterwards. One case ends the day after
   the lost send and a restart, with no later Item, and the index is still sent.
6. The reply to the first write is lost, then card B goes in. Card B never
   replaces the index of card A.
7. An old card with a ledger for a day before `since`. Nothing is sent.
8. NVS is erased and an index already exists. It is never replaced.
9. The destination changes and changes back, also between two endpoint names of
   one bucket. No published index loses an Item.
10. The table is full and drops a day, then a late file for that day arrives.
11. The store answers 401, 403, 409, 429 and 503 to the index only. Every
    Parquet file, Item and the Collection still go up.
12. A clock one day ahead closes today, then is corrected. The next write says
    not closed.
13. A listed sidecar is missing or changed on the card. The index is not sent.
14. A card serial of 0, and a copy back from flash with the same card. The first
    counts as a card change and the second does not.
15. Card B goes in before midnight and sends no Item. The day never says closed.

### Bench gate

No index work ships on a board before that board has a dated upload bench
record with DMA headroom. Today only CoreS3 has one, with a DMA minimum of 7,452
bytes on 2026-12-20 and 11,232 bytes under BLE, LAN and upload load on
2026-12-22, after #311 ([bench record](../../boards/m5stack-cores3/bench-verified.md)). The
review names ePaper-3.97 as the tightest board, with 3,352 bytes measured with
upload off on `21ca104`. After #311 the same board measured 27,584 with upload
off ([bench record](../../boards/waveshare-esp32-s3-epaper-397/bench-verified.md)).
It has no upload bench yet, so it is benched with plain uploads first. The other
two boards need their own record.

The index itself then needs a bench run with one day boundary, one reboot
inside a window, one late flash copy, one card swap and no sample gap.

A tool that globs every `*.json` in a day folder will now see the index too. It
must use `data_*.json`.

## Recommended decisions

The lead recommends these after independent review on 2026-12-22. They are not
final until the owner signs off on
[#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145).

| # | Recommended decision | Reason |
| --- | --- | --- |
| 1 | The Parquet and Item names stay unique and unchanged | A fixed name can lose rows after a card swap with no error |
| 2 | The board publishes one day file per Thing and UTC day | It is the only option that works with a board and no server |
| 3 | It grows during the day, at most one write per hour | Hourly readers need it, and it costs about 4.7 MB a day |
| 4 | A closed day may be written again for a late file | Late files are normal here, and OpenAQ patches its own day files too |
| 5 | It lives only in the object store. The card, LIST, the phone and the wire do not change | The card and the phone already hold every Item |
| 6 | Only the owner contacts OpenAQ. This is an open owner action and does not block PR 1 | Contact with an outside network belongs to the owner |
| 7 | The root Catalog job has started, [stac-opensensor #14](https://github.com/walkthru-earth/stac-opensensor/issues/14) | A reader with only HTTP cannot find a Thing without it |
| 8 | The name is `_items.json` | Athena and Hive style readers skip names that start with `_` |
| 9 | The board is the only writer of that path. A host rebuild goes to `_items_rebuilt.json`, and readers take the union | The board cannot see a host's change and would replace it |
| 10 | One device record per day, one `since` date and one `gap through` date decide if the index may be written. Days before `since` are left to the host | The board cannot read the store, and fewer rules failed less |
| 11 | `closed` is a hint. Readers check the 7 days before today again | A board cannot know what is on a card it no longer holds |

### Open owner action

Ask OpenAQ whether it wants the data, in which format, and whether an H3
resolution 8 cell is precise enough.

## What would reopen it

OpenAQ asks for another format or push, a bench run shows sample gaps while an
index uploads, Items grow so that a day passes the limit, or owners without a
host need day files for the time before `since`.

## Sources

All read on 2026-12-22.

- OpenAQ repos at the commits linked above, the
  [FAQ](https://docs.openaq.org/about/faq) and
  [Open Data on AWS](https://docs.openaq.org/aws/about).
- STAC [spec 1.1.0](https://github.com/radiantearth/stac-spec/tree/v1.1.0) and
  its changelog, best practices at `d18ec806`, API spec at `604ade61`,
  [pystac ItemCollection](https://pystac.readthedocs.io/en/stable/api/item_collection.html).
- Portolan spec at `b1ec9bd5` and rashid at `3ffa10f4`.
- DuckDB, AWS, Google Cloud, Azure and Cloudflare R2 pages, linked above or in
  the [provider how-to](../upload-providers.md#sources).
- The harness, models, reader simulation and store tests of the two reviews
  linked at the top. Those runs are the reviewer's and were not repeated here.
- Anonymous listing and reads of `https://data.source.coop/walkthru-earth`.
