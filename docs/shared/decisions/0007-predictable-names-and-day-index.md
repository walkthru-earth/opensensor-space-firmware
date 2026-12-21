# 0007 Predictable names and a day index

| | |
| --- | --- |
| Status | Proposed, pending owner sign off |
| Date | 2026-12-22 |
| Issue | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145), owner questions of 2026-12-22 |
| Code | None yet. The change would sit in `firmware/common/upload/` and `firmware/common/logger/src/os_logger_upload*.cpp` |
| Read at | Firmware `21ca104`, stac-opensensor [`dbcc4a41`](https://github.com/walkthru-earth/stac-opensensor/blob/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/PROFILE.md), mobile [`d645e681`](https://github.com/walkthru-earth/opensensor-space-mobile/tree/d645e68103c194df369b2290b9ead91deb0bcfdb) |
| Related | [0001](0001-standalone-thing-stac.md), [0002](0002-small-parquet-files.md), [0004](0004-flash-fallback-archive.md), [0005](0005-record-only-with-time-and-setup.md), [0006](0006-upload-to-any-object-storage.md), bridge decisions 13, 16 and 33 |

## The two questions

1. Can the firmware publish one STAC collection of all JSON Items when a day
   ends and a new one starts?
2. Other systems, such as OpenAQ, will ask for files by name and wait for them.
   Can they work out the name from the time alone?

## Recommendation

One new object answers both. The Parquet and File Item names stay as they are.

```text
<prefix>/thing=<uuid>/year=YYYY/month=MM/day=DD/items.json
```

- `items.json` is a STAC ItemCollection, a GeoJSON FeatureCollection whose
  features are the File Items of that UTC day, copied byte for byte.
- The path needs only the Thing UUID and the UTC date.
- The board writes it to the object store with the first upload of a day, again
  at most once per UTC hour while the day is open, and once more after the day
  has ended and every file of it is up. That last one says
  `"opensensor:closed": true`.
- A late file for a closed day writes it again with more Items. It never loses
  an Item.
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
| Find the Things | GET `<prefix>/catalog.json`, one `child` per Thing. **Missing today**, no host job exists | List `<prefix>/` with delimiter `/`, which gives each `thing=<uuid>/`. Works today |
| Find a day | GET `thing=<uuid>/year=YYYY/month=MM/day=DD/items.json`. **Missing today**, this record adds it | List the day folder. Works today |
| Know the day is complete | `opensensor:closed` | No sign today. The same field, after this record |
| Get values | Window means in the Items, or GET each Parquet href | The same |

The UUID stays in the path. It is random, but it is stable for the life of a
Thing, so a reader learns it once. The IQAir and CPCB adapters do the same,
they first read a station list from a fixed name. The boot id and the counters
in a file name change all the time, and those are what no reader can learn.

One request per Thing and poll is the price. A network wide day file would
need one writer that can read the store. Boards hold upload only keys and
cannot share a file, so that would be a later host product.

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

The uploader is wired and on in all four board images since #281 and #284.
The uploader section of [telemetry pipeline](../telemetry-pipeline.md) still
says no board uploads. That text is out of date and needs its own fix.

### Who reads and writes the names

| Repo | Place | What it relies on |
| --- | --- | --- |
| Firmware | `common/src/sync_codec.h:87-122`, `:158-190` | Dated name shape and the sidecar rule of BLE and LAN |
| Firmware | `common/logger/src/os_logger.cpp:1539` | LIST sends the sidecar after its Parquet |
| Firmware | `common/logger/src/os_logger_list_since.h:340` | Reads `<first>` from the name for LIST_SINCE |
| Firmware | `common/logger/src/os_logger_directory.h:367` and `:410` | Matches a `.partial` to its finalized file by name |
| Firmware | `common/logger/src/os_logger_flash_copy.h:188`, `:271` | Copy back by equal name, `flash-conflict/` when the bytes differ |
| Firmware | `common/stac/src/os_stac_item.cpp:152-175`, `:270` | Item id and the `HHMM` window check |
| Firmware | `common/upload/src/os_upload_policy.cpp:196` | Which names may upload |
| Firmware | `common/upload/src/os_upload_ledger.h`, `os_upload_planner.h` | One ledger file per day, keyed by name |
| Firmware | `tools/compact_archive.py:76` | Source path pattern of the compactor |
| Mobile | `core/archive/.../FileIdentity.kt:29`, `HivePartition.kt:31` | Board file and Hive path patterns |
| Mobile | `core/stac/.../FileItems.kt:166-193` | Dated name, Item links, Item path |
| Mobile | `core/sync/.../CloudCatchUp.kt` | Raw, compacted and other keys of a bucket listing |
| Mobile | `feature/files/.../FileGrouping.kt:62` | `HHMM` shown as local time |
| Mobile | `core/stac/.../ThingCollections.kt:379`, `:394` | Glob and year links |
| stac-opensensor | `PROFILE.md:65-99`, `:148-162` | Catalog layout, file name, writers |
| stac-opensensor | `scripts/canonical.mjs:68`, `:146`, `:209` | Partition, name pattern, Item links |
| stac-opensensor | `scripts/checks.mjs:379-385`, `:511` | Item links, month Catalog hrefs |
| stac-opensensor | `scripts/portolan.mjs:313-370` | Year and month Catalogs |

A change of the Parquet name touches every row. A new object beside the files
touches the upload rows and the profile.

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
| [Netherlands](https://github.com/openaq/openaq-fetch/blob/a549ca1594da355ea2299db2daf07c1aa9f46f66/src/adapters/netherlands.js#L15-L27) | Parses a web server directory listing and takes the newest files | Yes |
| [CMU](https://github.com/openaq/openaq-lcs-fetch/blob/c173b7f8f26c8233acae9e20b4059471fd90c79f/fetcher/providers/cmu.js) | Lists a Google Drive folder | No |

Most other low cost sensor adapters call the provider's HTTP API. In
`openaq-lcs-fetch`, 15 of 18 sources are active.

- The adapters write to OpenAQ's own bucket. S3 events then start its
  [ingestor](https://github.com/openaq/openaq-ingestor/blob/66e6d966d24de1ddd805d49a21d12cfdc61c3884/README.md).
  That bucket is internal and is not a provider drop box.
- `openaq-fetch` says it is in "maintenance-only status" while OpenAQ moves to
  a new process. The newer
  [openaq-transform](https://github.com/openaq/openaq-transform/tree/ca90a310659501b95b8421d173615c19c7a03c2a)
  library builds URLs from a template and can feed values from one JSON
  response into the next request with JMESPath.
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

| Consumer | How it finds files | Needs a predictable file name |
| --- | --- | --- |
| DuckDB | A glob uses [ListObjectsV2](https://duckdb.org/docs/current/core_extensions/httpfs/s3api#globbing), and Hive keys [prune folders](https://duckdb.org/docs/current/data/partitioning/hive_partitioning#filter-pushdown) | No, on a store it may list |
| Athena | Computes partition folders with [partition projection](https://docs.aws.amazon.com/athena/latest/ug/partition-projection.html) and reads what is in them | No. It also [reads files a crawler excluded](https://docs.aws.amazon.com/athena/latest/ug/troubleshooting-athena.html), so the `.json` sidecars already beside the Parquet may break a Parquet table. This needs a test and exists today |
| STAC crawler | Follows `child` and `item` links | No, but the year and month Catalogs do not exist until the host tool runs |
| Plain HTTPS client | Cannot list | Yes |

A reader that can list may ask for the prefix `day=DD/data_1300_` today and get
every file of that window. This works on source.coop now, tested 2026-12-22.

## Options

| | A. `data_HHMM.parquet`, then `data_HHMM-1.parquet` | B. Unique names and a day index by the board | C. Alias or daily file by the uploader or a host | D. List by the `data_HHMM_` prefix | E. The host's month Catalog |
| --- | --- | --- | --- | --- | --- |
| Name known from time | The first file only | The index | The alias or daily file | The prefix | `month=MM/catalog.json` |
| Several files in a window | A reader cannot know if `-1` will come. After a reboot the first file holds part of the window | All listed | An alias has the problem of A. A daily file merges all | All listed | All listed, titled with the window |
| Reboot | Counter must be found on the card again | Nothing new | Host merges | Nothing new | Nothing new |
| Unsynced files | Stay local | Stay local, not listed | Stay local | Stay local | Stay local |
| Flash copy (0004) | Card and flash can both make `data_1300.parquet` with different rows. The flash one goes to `flash-conflict/`, which never uploads | Listed after its upload | Host merges later | Appears after its upload | Listed at the next host run |
| Immutable Parquet | At risk. After a card swap the new file meets the old key, gets 412 and is recorded as uploaded, so its rows never reach the store | Kept. Only the index is rewritten | Kept. Derived data is rewritten | Kept | Kept |
| Mobile | Name patterns, identity, tests | A test only | Reads the compacted prefix already | None | None |
| stac-opensensor | Name, Item id, checks, every fixture | One added document | A derived product section | None | None, already specified |
| HTTP only reader | Works for the first file only | Works, given the Thing | Works, given a host | Cannot work | Works, given a host. Links only, so one more GET per Item for values |
| Cost | Every row of the names table, new fixtures in three repos, and a rule for old files | One object kind in the uploader, a profile section, and one more overwrite right in each owner's key policy | A host in every store, or double upload | Docs only | A host in every store, run after each upload |
| Fails when | Card swap, reboot, flash fallback | The board is offline, like every upload | No host runs. An alias in the tree doubles rows | The reader has only HTTPS or no list right | No host runs, or it runs late |

A is refused because it can lose rows without an error. C is a good later
addition, see [compactor](#a-later-daily-parquet-file). D needs no work and
should be documented.

E is the closest rival. It is already in the profile and needs no firmware
change. B is still better for three reasons. A single owner's bucket works with
only the board and no server. The data is as fresh as the upload, not as the
last host run. The reader gets values and a clear end of day in one GET. E
stays as the STAC link tree, and both are needed for a complete public store.

If the firmware work has to wait, a host can write the same `items.json` at the
same path from the same Items. Readers would see no difference, apart from the
delay. So the path and the shape are the real decision, and the writer can
change later.

Two smaller choices inside B.

- **A day Catalog instead of an ItemCollection.** A Catalog is core STAC, but
  the profile asks every Catalog for its own README.md and AGENTS.md. Its links
  carry no measurements, so a reader needs up to 144 more requests. The
  [best practice](https://github.com/radiantearth/stac-best-practices/blob/d18ec8065e7af7e9f08587b7c20d1ecbfc8f0922/best-practices-catalog-and-collection.md#catalog-layout)
  is also to link an Item from one place, which is the month Catalog here.
- **An index per hour.** It uploads less, but adds 24 names a day. The IQAir
  adapter shows OpenAQ already works with one growing file per day.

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
- Content-Type is `application/geo+json`.
- Each Item already has the mean, minimum and maximum of each measured column
  for its window. A JSON only reader can use 15 minute means and skip Parquet.
- A Parquet file with no File Item, such as one with no located row, is not in
  the index. The glob still finds it.

### Rules

1. Only Items that are in the upload ledger are listed, so the index never
   names an object that is not up.
2. In a batch the order is files, then `items.json`, then README.md, AGENTS.md
   and the Collection.
3. While the UTC day is open it is written at most once per UTC hour.
4. It closes when trusted UTC is past midnight, no open file, RAM batch or held
   row (0005) belongs to the day, and nothing of the day is waiting on the card
   or on flash.
5. A board that was off at midnight closes the day after its next start. The
   upload census finds the day.
6. A late file reopens nothing. The board writes the index again with the added
   Item and keeps `closed` true. Causes are a copy back from flash, a clock
   correction or a long time offline.
7. An index never drops an Item it listed before. If the board cannot prove
   that, for example after a card swap in the middle of a day, it leaves the
   published index alone and logs it. A host tool can list the bucket and
   rebuild it.
8. A day with no Item has no `items.json`.
9. A refused or failed index write never stops the Parquet and Item uploads.
   Keys made from today's [how-to](../upload-providers.md) may overwrite only
   the three Collection files, so on AWS each owner must add `items.json` to
   the overwrite rule. Until then the store answers 403 and the board logs it.
10. Boards may upload to a private intake product first. The job that copies to
   the public one must copy `items.json` again each time it changes, and after
   the files it lists.
11. A Thing with no card cannot upload today, since the ledger needs the card.
   Its flash files, and their index, go up after copy back.

A reader polls today, and yesterday until it is closed, with `If-None-Match`
where the store supports it. It keys on the Item `id`, orders by time and drops
repeated Thing and time pairs, as the profile already asks.

### Is it possible on the device

Yes by design. Nothing here was measured on a board.

Real sizes come from one bench Thing on source.coop for UTC day 2026-12-19.

| Measure | Value |
| --- | ---: |
| Items in the day, 900 s window | 96 |
| All 96 Items joined, before the `closed` field | 376,837 bytes |
| Parquet of the same day | 2,209,712 bytes |
| Projection for 144 Items at the same size | about 565 KB |
| Upload per day if written hourly | about 4.7 MB |
| Upload per day if written after every window | 18.3 MB |

- **Memory.** No JSON is built and no whole file sits in RAM. The body is a
  short head, the sidecars with commas between them, and a tail. The uploader
  already sends a body in two passes, one to hash and one to send, and reads
  files in 4096 byte jobs through the storage worker. The day's names and sizes
  already sit in the planner's PSRAM block (`os_upload_planner.h`). No
  `json::Sink` is needed.
- **Sampling.** Each read is one bounded worker job, so the 10 s rule and the
  heartbeat rule hold. 144 Items need about 140 reads per pass.
- **Card.** Nothing new is stored in the archive. LIST, LIST_SINCE, OPEN and
  copy back do not change.
- **Restart.** The day's ledger file gets one line when a closed index is sent.
  A day that is over, has Items and has no such line after its last Item is
  due. The ledger reader must accept that name.
- **Rule 7.** NVS holds a small record of the last published day, with the
  date, the count and a checksum of the first name. The firmware PR settles
  days older than that record.
- **Limit.** One Item may reach 426,832 bytes for a Thing that crosses many
  cells. An index over a fixed limit, 4 MiB proposed, is skipped and logged.

The joined file was tested on a laptop. pystac 1.14.1 opens it as an
ItemCollection of 96 Items, the first Item validates against its schemas,
DuckDB reads it as JSON and a JMESPath query returns times and hrefs. The
Portolan validator rashid at `3ffa10f4` gives the same findings for the
stac-opensensor examples with and without an `items.json` in each day folder.

### A later daily Parquet file

`tools/compact_archive.py` (0002, #136) writes one file per board, not per
Thing, with a digest in its name. A host job could also write
`<compacted prefix>/thing=<uuid>/year=YYYY/month=MM/day=DD/day.parquet` with
repeats removed, once `items.json` says closed. It must stay outside
`thing=<uuid>/` of the raw tree (bridge decision 13). It depends on 0002
question 1, who runs the host, so it is not part of this record.

## What changes, in order

| PR | Repo | Content |
| --- | --- | --- |
| 1 | stac-opensensor | `PROFILE.md` layout, writers and a Day index section. A reference builder in `canonical.mjs`, checks, examples, changelog and decision register. One line about `items.json` in the Collection README.md and AGENTS.md renderers, with new fixtures. No schema, footer or template change, so `dict` and `desc` stay |
| 2 | Firmware | New object kind in `os_upload_policy`, planner, engine, ledger and `os_logger_upload.cpp`. Pinned fixtures and the Markdown renderer follow PR 1. Host tests with mutants, stack budget, four board builds, a new firmware identity. Docs in the same PR are `telemetry-pipeline.md`, `upload-providers.md` with the wider overwrite rule, record 0006, `firmware/common/upload/AGENTS.md` and `mobile-migration.md` |
| 3 | Mobile | A test that the cloud catch up skips `items.json`. `CloudCatchUp.kt` already files any name that is no dated Parquet under `NOT_A_DATA_FILE`. No wire or screen change |
| 4 | Host job, stac-opensensor #14 or `upload-catalog` | Writes the root Catalog, which an HTTP only reader needs to find Things. This can start now. It reads only `data_*.json` as Items and may rebuild an index after a card swap |
| 5 | Outside | Ask OpenAQ whether it wants the data, the coordinate question above and the format. Then one small adapter |

PR 2 waits for PR 1, because the spec is the contract. PR 3 can land with
PR 2. A bench run must then show one day boundary, one reboot inside a window,
one late flash copy and one card swap.

A tool that globs every `*.json` in a day folder will now see `items.json` too.
It must use `data_*.json`.

### Related open issues in stac-opensensor

| Issue | Effect here |
| --- | --- |
| [#6](https://github.com/walkthru-earth/stac-opensensor/issues/6) derived products | Owns the prefix and id of a daily Parquet file. `items.json` is not derived data, it is a copy of published Items, so it does not wait for #6 |
| [#8](https://github.com/walkthru-earth/stac-opensensor/issues/8) footer of derived day files | Blocks a daily Parquet file. No effect on `items.json`, which has no footer |
| [#10](https://github.com/walkthru-earth/stac-opensensor/issues/10) `items.parquet` | All Items of a Thing in one Parquet file by the host. Good for history. It does not say a day is closed and a JSON only reader cannot use it |
| [#14](https://github.com/walkthru-earth/stac-opensensor/issues/14) catalog host | Writes the root Catalog. The day index lowers the need for fast host runs, but not for the host |

## Questions for the owner

1. Keep the Parquet and Item names exactly as they are, yes or no?
2. Should the board publish `items.json` for each UTC day, yes or no?
3. May it grow during the day, at most one write per hour, yes or no? With no,
   it appears only after midnight UTC and an hourly reader has to list the
   bucket.
4. May the board rewrite a closed day to add a late file, yes or no? Parquet
   and Items are still never rewritten.
5. Is it fine that `items.json` lives only in the object store, yes or no? With
   no, it also goes on the card and to the phone, which changes the BLE and LAN
   contract.
6. Should we contact OpenAQ before the firmware PR, yes or no?
7. Should the root Catalog job (stac-opensensor #14) start now, beside this
   work, yes or no? An HTTP only reader cannot find a Thing without it.

The recommended answer to all seven is yes.

## What would reopen it

OpenAQ asks for another format or push, a bench run shows sample gaps while an
index uploads, Items grow so that a day passes the limit, or a host job takes
over the catalog and can write the index itself.

## Sources

All read on 2026-12-22.

- OpenAQ repos at the commits linked above, the
  [FAQ](https://docs.openaq.org/about/faq) and
  [Open Data on AWS](https://docs.openaq.org/aws/about).
- STAC [spec 1.1.0](https://github.com/radiantearth/stac-spec/tree/v1.1.0) and
  its changelog, best practices at `d18ec806`, API spec at `604ade61`,
  [pystac ItemCollection](https://pystac.readthedocs.io/en/stable/api/item_collection.html).
- Portolan spec at `b1ec9bd5` and rashid at `3ffa10f4`.
- DuckDB and AWS Athena pages linked above.
- Anonymous listing and reads of `https://data.source.coop/walkthru-earth`.
