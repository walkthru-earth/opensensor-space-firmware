# 0007 Predictable names and a day index

| | |
| --- | --- |
| Status | Accepted, decided by the lead on 2026-12-22 under the owner's overnight delegation. The owner may reverse it. Not built |
| Date | 2026-12-22 |
| Review | [Independent review](https://github.com/walkthru-earth/opensensor-space-firmware/pull/306#issuecomment-7931356060) of `22669d9` |
| Issue | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145), owner questions of 2026-12-22 |
| Code | None yet. The change would sit in `firmware/common/upload/` and `firmware/common/logger/src/os_logger_upload*.cpp` |
| Read at | Firmware `21ca104`, stac-opensensor [`dbcc4a41`](https://github.com/walkthru-earth/stac-opensensor/blob/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/PROFILE.md), mobile [`d645e681`](https://github.com/walkthru-earth/opensensor-space-mobile/tree/d645e68103c194df369b2290b9ead91deb0bcfdb) |
| Related | [0001](0001-standalone-thing-stac.md), [0002](0002-small-parquet-files.md), [0004](0004-flash-fallback-archive.md), [0005](0005-record-only-with-time-and-setup.md), [0006](0006-upload-to-any-object-storage.md), bridge decisions 13, 16 and 33 |

## The two questions

1. Can the firmware publish one STAC collection of all JSON Items when a day
   ends and a new one starts?
2. Other systems, such as OpenAQ, will ask for files by name and wait for them.
   Can they work out the name from the time alone?

## Decision in short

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
- A late file writes the index again with more Items. The board never replaces
  an index unless it can prove that the new one holds every Item of the old one.
- The leading `_` makes Athena skip the file. Its
  [guide](https://docs.aws.amazon.com/athena/latest/ug/troubleshooting-athena.html)
  says files that start with `_` or `.` are hidden.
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

The uploader is built into all four board images (#281, #284) and stays off
until the owner sets a target. Only CoreS3 with source.coop has bench evidence
(#297).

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
only the board and no server. It does not wait for a host run, though an Item
can be about one hour late because of the hourly limit. The reader gets values
and an end of day hint in one GET. E stays as the STAC link tree, and both are
needed for a complete public store.

The review ran three HTTP readers against each design. A reader of fixed names
that tries `-1` and `-2` found 189 of 190 files. A reader of the index that
also checks recent days found all 190. So fixed names are workable for a
reader, and the case against A is the lost rows.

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
   nothing of the day is waiting on the card or on flash, and the day has no
   gap mark (rule 11). So it may go back to false after a wrong clock is fixed.
5. A board that was off at midnight writes the last index after its next start.
   The upload census finds the day.
6. A day with no Item has no `_items.json`.
7. A Thing with no card cannot upload today, since the ledger needs the card.
   Its flash files, and their index, go up after copy back.

### When the board may replace it

Upload keys cannot read, so the board cannot look at the published file. It
keeps its own proof, on the device and not on the card.

8. **Record.** NVS holds one record per ledger id and UTC day. It has the
   number of listed Items, a hash of their names in **ledger order**, whether
   the first write is confirmed, and the gap mark. The ledger is append only, so a late file is always
   at its end, even when its name sorts first in the index.
9. **Replace.** With a confirmed record, the board overwrites only when the first `n`
   distinct Item names of the ledger still give the stored hash. Every listed
   sidecar must also be readable and match the size and CRC-32 in its ledger
   line. If not, it leaves the published index alone and logs it.
10. **First write.** With no confirmed record, the write is create only. A 412 means
   leave it alone and log it. Rule 12 has the one exception.
11. **Gap mark.** A failed hash check marks the day. So does a card change,
   which marks today and every recorded day that is not closed. The board
   remembers the identity of the last archive card for this. The mark stays,
   and a marked day never says closed. The check runs at the first Item upload
   after a start or a mount and does not wait for the hourly slot.
12. **Save before send.** The new count and hash are saved before each PUT,
   and the first write is confirmed after its 2xx. If that reply is lost, the retry of a first write gets
   a 412 from the board's own object. It may count that as its own only when
   an earlier send is on record, the hash still matches and the day is on or after the `since` date.
   `since` is the day after the record store was created, so from then on a
   missing record proves that this board published nothing. Dropping a record
   early moves `since` forward.
13. **Seven days.** Records cover today and the 7 UTC days before. An older day
   gets one write, create only, after all its known files are up. Then a line
   in that day's ledger file settles it, for a 2xx and for a 412. Without that
   line each start would send every old day again.
14. **Stores without create only.** The board skips the index for a day before
   `since`, unless the target test has shown that the store enforces create
   only. Backblaze B2 and Garage are such stores.

Rule 12 adds to the rule from the review, which saves the record after a 2xx.
A random model of one day shows why. It has late files, card swaps and 8
percent of requests lost before and 8 percent after the store commits. These
rates are made up to find holes and are not field rates.

| Rule | Runs that lost a listed Item | Runs that closed a day with a gap | Runs with one card and a complete ledger left stale |
| --- | ---: | ---: | ---: |
| Record after a 2xx, 60,000 runs | 0 | 0 | 2,904 of 36,645 |
| Record before the send, 60,000 runs | 0 | 0 | 0 of 36,642 |
| Record before the send, records erased at random, no `since`, 30,000 runs | 2,634 | 0 | 0 |
| The same with `since`, 30,000 runs | 0 | 0 | 0 |

The model marks a card change perfectly and covers one destination. It is not
the engine, so the tests below are still needed.

### One writer

The board is the only writer of `_items.json`. A host never writes that path,
because the board cannot see a change and would replace it with a shorter list.
A host that rebuilds a day from a bucket listing writes
`_items_rebuilt.json` in the same folder, with the same shape. Relative hrefs
still work there and Athena skips it too.

Boards may upload to a private intake product first. The job that copies to
the public one is a transport and not a writer. It copies `_items.json`
unchanged each time it changes, after the files it lists, and keeps its
Cache-Control.

### What a reader does

- Poll today and the **7 UTC days before**, with `If-None-Match` where the store
  supports it. Do this for closed days too.
- The number comes from rule 13. After those 7 days a published index does not
  change, so a longer check finds nothing new in it.
- An older day can still appear for the first time, when a Thing was offline
  for more than a week. A reader that wants those days checks missing ones now
  and then.
- Key on the Item `id`, order by time and drop repeated Thing and time pairs,
  as the profile already asks.
- If a day older than 7 days is not closed, or its index is missing, look for
  `_items_rebuilt.json` or list the folder.

### Stores

| Store | Cache behaviour | What the board sends |
| --- | --- | --- |
| Google Cloud Storage | A public object with no Cache-Control is served with [`public, max-age=3600`](https://docs.cloud.google.com/storage/docs/metadata#cache-control), so a reader could see an index one hour old | `Cache-Control: no-cache` |
| Azure Blob | The stored value comes from its [own header](https://learn.microsoft.com/en-us/rest/api/storageservices/put-blob) | `x-ms-blob-cache-control: no-cache` |
| S3, R2 and other S3 stores | Cache-Control is stored as object metadata. A CDN in front may have its own rules | `Cache-Control: no-cache` |
| source.coop | Its proxy answered with `no-cache` by itself on 2026-12-22 | `Cache-Control: no-cache`, harmless |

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
- An expired source.coop session is refreshed once, as for every PUT.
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
  heartbeat rule hold. The hash pass reads 4096 bytes and the send pass reads
  1024 (`os_upload_scratch.h:19`). A day of 96 Items needs about 480 reads and
  144 Items about 720.
- **Card.** Nothing new is stored in the archive. LIST, LIST_SINCE, OPEN and
  copy back do not change.
- **Restart.** A day is due when the ledger has more Items than its record, or
  when it can now say closed. The ledger reader must accept the settle line of
  rule 13.
- **NVS.** Records are a small fixed table, 16 entries for two destinations of
  8 days. The firmware PR measures the free entries first.
- **Card identity.** The logger has none today. The card's CID register, which
  [ESP-IDF 6.1.1 decodes](https://github.com/espressif/esp-idf/blob/v6.1.1/components/sdmmc/include/sd_protocol_types.h#L50-L59)
  with a serial number, is the candidate. The firmware PR checks it on each board.
- **Stack.** The upload task measured 10,064 of 11,072 bytes in
  `tools/stack_budget.json`, so the new code has about 1,000 bytes.
- **Limit.** One Item may reach 426,832 bytes for a Thing that crosses many
  cells. An index over a fixed limit, 4 MiB proposed, is skipped and logged.

The joined file was tested on a laptop. pystac 1.14.1 opens it as an
ItemCollection of 96 Items, the first Item validates against its schemas,
DuckDB reads it as JSON and a JMESPath query returns times and hrefs. The
Portolan validator rashid at `3ffa10f4` gives the same findings for the
stac-opensensor examples with and without an `_items.json` in each day folder.

### A later daily Parquet file

`tools/compact_archive.py` (0002, #136) writes one file per board, not per
Thing, with a digest in its name. A host job could also write
`<compacted prefix>/thing=<uuid>/year=YYYY/month=MM/day=DD/day.parquet` with
repeats removed, some days after `_items.json` says closed. It must stay outside
`thing=<uuid>/` of the raw tree (bridge decision 13). It depends on 0002
question 1, who runs the host, so it is not part of this record.

## What changes, in order

| PR | Repo | Content |
| --- | --- | --- |
| 1 | stac-opensensor | `PROFILE.md` layout, writers and a Day index section with the reader rules, `closed` as a hint and `_items_rebuilt.json`. A reference builder in `canonical.mjs`, checks, examples, changelog and decision register. One line about `_items.json` in the Collection README.md and AGENTS.md renderers, with new fixtures. No schema, footer or template change, so `dict` and `desc` stay |
| 2 | Firmware | New object kind in `os_upload_policy`, planner, engine, ledger and `os_logger_upload.cpp`. The index error state, `Cache-Control` and the NVS record. Pinned fixtures and the Markdown renderer follow PR 1. The required tests below with mutants, stack budget, four board builds, a new firmware identity. Docs in the same PR are `telemetry-pipeline.md`, `integrating.md`, `upload-providers.md` with the wider overwrite rule, record 0006, `firmware/common/upload/AGENTS.md` and `mobile-migration.md` |
| 3 | Mobile | A test that the cloud catch up skips `_items.json`. `CloudCatchUp.kt` already files any name that is no dated Parquet under `NOT_A_DATA_FILE`. No wire or screen change |
| 4 | Host job, stac-opensensor #14 or `upload-catalog` | Writes the root Catalog, which an HTTP only reader needs to find Things. Started 2026-12-22. It reads only `data_*.json` as Items. After a card swap it may write `_items_rebuilt.json`, never `_items.json` |
| 5 | Outside, owner action | The owner asks OpenAQ whether it wants the data, the coordinate question above and the format. Then one small adapter |

PR 2 waits for PR 1, because the spec is the contract. PR 3 can land with
PR 2. PR 5 blocks nothing.

### Required tests for the firmware PR

1. A closed day gets a late file whose name sorts first. The index is replaced,
   has every Item and says closed.
2. Card A until noon, card B until 15:00, then card A again. The store has 96
   Items, and the index has the 84 of card A and never says closed.
3. Card A offline all morning, then card B from noon. The day never says closed.
4. An old card with a ledger for a day that has no record. The published index
   stays as it is.
5. The reply to the first write is lost, and power is cut before and after each
   record write. The index still grows afterwards.
6. NVS is empty and an index already exists. It is never replaced.
7. The destination changes and changes back.
8. The store answers 401, 403, 409, 429 and 503 to the index only. Every Parquet
   file, Item and the Collection still go up.
9. A clock one day ahead closes today, then is corrected. The next write says
   not closed.
10. A listed sidecar is missing or changed on the card. The index is not sent.

### Bench gate

No index work ships on a board before that board has a dated upload bench
record with DMA headroom. Today only CoreS3 has one, with a DMA minimum of 7,452
bytes ([bench record](../../boards/m5stack-cores3/bench-verified.md)). The
review names ePaper-3.97 as the tightest board, with 3,352 bytes measured with
upload off, and that number is not in its board docs. So it is
benched with plain uploads first. The other two boards need their own record.

The index itself then needs a bench run with one day boundary, one reboot
inside a window, one late flash copy, one card swap and no sample gap.

A tool that globs every `*.json` in a day folder will now see `_items.json` too.
It must use `data_*.json`. The Item sidecars beside the Parquet are still a risk
for Athena, and that needs its own test.

### Related open issues in stac-opensensor

| Issue | Effect here |
| --- | --- |
| [#6](https://github.com/walkthru-earth/stac-opensensor/issues/6) derived products | Owns the prefix and id of a daily Parquet file. `_items.json` is not derived data, it is a copy of published Items, so it does not wait for #6 |
| [#8](https://github.com/walkthru-earth/stac-opensensor/issues/8) footer of derived day files | Blocks a daily Parquet file. No effect on `_items.json`, which has no footer |
| [#10](https://github.com/walkthru-earth/stac-opensensor/issues/10) `items.parquet` | All Items of a Thing in one Parquet file by the host. Good for history. It does not say a day is closed and a JSON only reader cannot use it |
| [#14](https://github.com/walkthru-earth/stac-opensensor/issues/14) catalog host | Writes the root Catalog. The day index lowers the need for fast host runs, but not for the host |

## Decisions

Taken by the lead on 2026-12-22 under the owner's overnight delegation. The
owner may reverse any of them.

| # | Decision | Reason |
| --- | --- | --- |
| 1 | The Parquet and Item names stay unique and unchanged | A fixed name can lose rows after a card swap with no error |
| 2 | The board publishes one day file per Thing and UTC day | It is the only option that works with a board and no server |
| 3 | It grows during the day, at most one write per hour | Hourly readers need it, and it costs about 4.7 MB a day |
| 4 | A closed day may be written again for a late file | Late files are normal here, and OpenAQ patches its own day files too |
| 5 | It lives only in the object store. The card, LIST, the phone and the wire do not change | The card and the phone already hold every Item |
| 6 | Only the owner contacts OpenAQ. This is an open owner action and does not block PR 1 | Contact with an outside network belongs to the owner |
| 7 | The root Catalog job has started, [stac-opensensor #14](https://github.com/walkthru-earth/stac-opensensor/issues/14) | A reader with only HTTP cannot find a Thing without it |
| 8 | The name is `_items.json` | Athena and Hive style readers skip names that start with `_` |
| 9 | The board is the only writer of that path. A host rebuild goes to `_items_rebuilt.json` | The board cannot see a host's change and would replace it |
| 10 | A device record per ledger and day decides if the index may be replaced. Without proof the published one stays | The board cannot read the store |
| 11 | `closed` is a hint. Readers check the 7 days before today again | A board cannot know what is on a card it no longer holds |

### Open owner action

Ask OpenAQ whether it wants the data, in which format, and whether an H3
resolution 8 cell is precise enough.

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
- DuckDB, AWS, Google Cloud, Azure and Cloudflare R2 pages, linked above or in
  the [provider how-to](../upload-providers.md#sources).
- The host harness, reader simulation and store tests of the review linked at
  the top. Those runs are the reviewer's and were not repeated here.
- Anonymous listing and reads of `https://data.source.coop/walkthru-earth`.
