# OpenSensor Thing Profile

| Item | Value |
| --- | --- |
| Title | OpenSensor Thing Profile |
| Profile schema | <https://walkthru-earth.github.io/stac-opensensor/v0.2.0/profile.json> |
| Template schema | <https://walkthru-earth.github.io/stac-opensensor/v0.2.0/template.json> |
| Footer schema | <https://walkthru-earth.github.io/stac-opensensor/v0.2.0/footer.json> |
| Version | 0.2.0 |

The [extension](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/README.md) defines fields. This profile fixes how a whole catalog of Things uses them,
so any client can read any Thing without guessing.
A Thing is the OGC SensorThings term for a device that carries sensors. It is fixed in one place or moving.
The profile says which extensions each document must declare, which fields each column must carry and which vocabularies to use.

A document follows the profile when it lists the profile schema in `stac_extensions`.
STAC validators then check the profile like any other extension.

- [Full example](#full-example)
- [Profile schema](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/profile.json)
- [Template schema](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/template.json)
- [Footer schema](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/footer.json)
- [Registry schema](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/registry.json), [property registry](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/properties.json), [scale registry](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/scales.json) and [board registry](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/boards.json)
- [Decision register](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/docs/decisions.md)

## Versioning

The extension schema, the profile schema, the template schema and the footer share one version, now 0.2.0.
The template carries it as `template_version` and the footer as `version`.
While the version is 0.x, a minor bump is a breaking change.
Readers compare the major and minor parts and refuse a pair they do not know. A patch bump never breaks a reader.
Once a version is published, its schema files are never edited in place. A fix ships as a new version.
The schemas use the `$id` host `walkthru-earth.github.io`, which answers with a 301 redirect to `walkthru.earth`, the organization's own domain.
The `$id` stays as it is. Validators follow the redirect and fetch the same bytes.

## Layers

One Thing is described by three layers. Each layer has one owner.

| Layer | Owner | Where | Holds |
| --- | --- | --- | --- |
| Board template | Firmware build | Firmware repo, `docs/shared/templates/<board>/<dict>.json` at a pinned commit | Columns and their meaning, sample interval, instruments, LIVE keys, protocol floor |
| Thing Collection | The board, see [Writers](#writers) | `thing=<uuid>/collection.json` | Template columns, mobility, location extent, partitions, license and links |
| Display hints | Template, owner config, [property registry](https://github.com/walkthru-earth/stac-opensensor/tree/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry) | Column fields, `opensensor:primary`, `registry/` | Column titles in each language, decimals, group, main metric, health scale |

The board template is plain JSON, not STAC. A firmware build generates it, and its SHA-256 is the descriptor digest.
A device can serve it over BLE or LAN. A Thing Collection is the template's columns with facts about the Thing added.
Display hints are published. A template and a Collection MAY carry them, see [Display hints](#display-hints).
A client that finds none falls back to the property registry, then to a prettified column name.
A user's own choices, such as card order or a renamed card, stay in the app and are never published.

### Template hosting

A template is found by an immutable URL, commit pinned or content addressed, whose bytes hash to the digest that names it.
The canonical publisher is the firmware repo pinned to a full 40 character commit, at `docs/shared/templates/<board>/<dict>.json`.
A catalog MAY mirror a template at `templates/<board>/<template sha256>.json`.
Readers MUST check the SHA-256 of the bytes they fetch against the footer `template.sha256` or the link `file:checksum`.
No schema can tell that a URL is immutable, so that check is a reader MUST, and a URL on a moving branch fails it once the branch moves.
Template bytes are minified, carry no final newline and are never reformatted, so the digest stays stable.
The `templates/` folder of this repository holds example copies only. It is not a template host.

## Catalog layout

```text
catalog.json, README.md, AGENTS.md                    root Catalog, one child link per Thing, by the host
thing=<uuid>/collection.json                          Thing Collection, columns in item_assets, by the board
thing=<uuid>/README.md, AGENTS.md                     the Collection's README and agent guide, by the board
thing=<uuid>/thumbnail.png                            map preview of the Thing's cells, by the host
thing=<uuid>/items.parquet                            optional item mirror, every file Item as one row
thing=<uuid>/year=YYYY/catalog.json                   year Catalog, one child link per month, by the host
thing=<uuid>/year=YYYY/month=MM/catalog.json          month Catalog, one item link per File Item, by the host
thing=<uuid>/year=YYYY/month=MM/day=DD/<file>.parquet one uploaded file, 15 minutes
thing=<uuid>/year=YYYY/month=MM/day=DD/<file>.json    its Item, same name
templates/<board>/<template sha256>.json              optional template mirror
```

Each year and month Catalog has its own README.md and AGENTS.md beside it. [Portolan](#portolan) has the rules.

Each child link href is `./thing=<uuid>/collection.json`, with the `./` and the UUID in lower case, so every
catalog host writes the same link.

`<file>` is `data_HHMM`, or `data_HHMM_02` and up for a further file of the same window, see [File names](#file-names).
`HHMM` is the UTC start of the 15 minute window that holds the earliest row.
The earliest row is the one with the smallest `event_time_utc_us`, so rows need not be stored in time order.
The window start is floor(earliest row seconds ÷ 900) × 900.
A board that boots at 13:07 writes `data_1300` whose earliest row is 13:07.
`<board>` is the board slug, such as `m5stack-cores3`. Every slug is listed in [registry/boards.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/boards.json),
and [CONTRIBUTING.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/CONTRIBUTING.md#1-claim-a-board-slug) says how a new board claims one.
`<dict>` is the 64 hex digest of the firmware dictionary. The footer holds it as `dictionary.sha256` and the template as `firmware.dict`.
A template is keyed by `<dict>` because one schema can ship with several dictionaries.

Only dated `data_HHMM` files are published. Any other name is not a data file of this profile.
Boards, apps and hosts ignore it, and never upload, rename or delete it.
The glob reads every Parquet file of the day folders, so a store keeps no other Parquet file there.
An owner who has some moves them out of `thing=<uuid>/` by hand.
A board closes a file at the end of every rotation window and uploads a file only when its window is not the one in use.
The window is 15 minutes on every board and cannot be set. It divides an hour, so a window never crosses an hour or a day,
and the date of the window is the date of its earliest row.
While a Thing is online, the newest data is about one window old. After a time offline it can be weeks old.
More than one file may share a window, after a reboot for example. Readers order rows by time.
The Thing id, the boot id and `sequence` together identify a row. Readers drop repeats by those three and never by time,
because after a clock correction two real rows can have the same time.
The column `boot_id` is the first 64 bits of the boot id, and the footer `firmware.boot_id` has all 128 as hex.
So a row still names its boot after a tool merges files and drops their footers.
Day or longer roll-ups are derived products under a separate prefix, never inside `thing=<uuid>/`.

### File names

A file name says when, and nothing else. A reader with a clock and the Thing UUID can work it out.

```text
^data_(?:[01][0-9]|2[0-3])(?:00|15|30|45)(?:_(?:0[2-9]|[1-9][0-9]))?\.(?:parquet|json)$
```

| Name | Meaning |
| --- | --- |
| `data_1300.parquet` | The first file of the window that starts at 13:00 UTC |
| `data_1300_02.parquet` | The second file of that window, then `_03` and so on to `_99` |
| `data_1300.json`, `data_1300_02.json` | The File Item of each, when it has one |

| Rule | Level |
| --- | --- |
| A Thing never gives one path to two files with different bytes, also after a card swap, a clock change or a lost upload ledger | MUST |
| The first file of a window has no suffix, and each further file takes the next number | SHOULD |
| A board that cannot prove which numbers of a window are used takes a random free number from 10 to 89 | MUST |
| A board uploads a data file create only, `If-None-Match: *`, when the store supports it. When the path holds other bytes, it keeps the file and reports an error | MUST |
| A board that has no number left up to 99 keeps the file, reports an error and does not publish it | MUST |
| A reader accepts a missing number, such as `data_1300_03` with no `data_1300_02`, or only `data_1300_47` | MUST |
| A file keeps its name for ever. A board, an app and a host never rename one | MUST |

A window gets a further file when the board restarts, the owner flushes or moves the Thing,
or the clock is set back. No row is held back or merged for the sake of one file.
Names in byte order are in time order, since `.` sorts before `_`.

A file name is unique only within its day folder, so a tool that keys files uses the path or the Item `id`.
The boot id, the row range and the file counter are in the footer and the File Item, see [File Item](#file-item).

### Find a file from the time

A reader needs HTTP GET, the store address and the Thing UUID, and never a listing.

1. Read `thing=<uuid>/collection.json`. `updated` is the end of the newest uploaded file **that has an Item**.
2. A window that starts after `updated` is normally not uploaded yet. A file with no Item does not move `updated`,
   so it can be there before. Neither would a file that a phone uploads, which no app does today.
   List the day folder to find such files.
3. For any other window GET `data_HHMM.parquet`, then `data_HHMM_02.parquet`, `data_HHMM_03.parquet` and so on,
   and stop after two in a row are missing. **This is a quick look and not a complete one.** A board can skip numbers,
   so a file behind two missing numbers is not found. Only a listing or the glob is complete.
4. When the first two are missing, treat the window as empty for now and ask again later.

Look for the `.parquet` and not for the `.json`. A file with no location has no Item, so it is in no Item list and in
no month Catalog, and only its own name or a listing finds it. When there is an Item, it has the same name with `.json`.

A missing file answers 404. Amazon S3 answers 403 instead to a reader that may not list the bucket.
Neither answer says whether the file is late, was never written or will never come.
`updated` follows the board clock, so after a clock error it can be ahead of the uploads.

A file can arrive late, after days without a network, from internal flash or from an older card. There is no upper limit.
In one real store 250 of 343 files came more than a day late, and in another Thing 502 files came 23 to 30 days late.
So a reader that wants every row looks again, for example like this.

| How often | What to look at |
| --- | --- |
| Each hour | Today and yesterday |
| Each day | This month and last month |
| Each month | The whole Thing |

Fetch each path once, since a file never changes. A listing costs far less than a GET for each name, so use one for the
two wide looks when the store allows it. Do not continue a listing from the last key seen, because a late file sorts before it.

## Partitions

A Thing's files are a Hive partitioned table. The Collection says so with the
[Partition extension](https://github.com/portolan-sdi/stac-partition-extension) v1.0.0, which is incubating.
A reader can then query every file of a Thing in one call without walking Items.

| Field | Value |
| --- | --- |
| `partition:scheme` | `hive` |
| `partition:strategy` | `temporal` |
| `partition:keys` | `year`, `month` and `day`, in that order, each `int32`, the UTC date of the rotation window, with the description `UTC <key> of the file window, zero padded on disk` |
| `partition:glob` | `s3://walkthru-earth/opensensor-space/thing=<uuid>/year=*/month=*/day=*/*.parquet`, its scheme and bucket from the [upload target](#upload-targets) |

Partition values are written zero padded, `year=2026/month=09/day=05`, so paths sort by date.
They are read as `int32`. A reader that infers types sees `09` as text, so it MUST cast the keys.
The glob uses a listable scheme, `s3`, `gs` or `az`, because a glob needs listing, which plain HTTPS does not give.
The scheme, bucket and prefix come from the owner's upload target, see [Upload targets](#upload-targets).
A store that is not Amazon S3 names the endpoint people read it at in `storage:schemes`, so a reader knows where `s3://<bucket>` lives.
`partition:file_count` is left out, because new files keep landing.
`thing` is not a key of one Thing, since it is fixed for the whole Collection.
A query across Things globs `thing=*/year=*/month=*/day=*/*.parquet` from the catalog root.

### Reading

Files of one Thing can come from several board templates after a firmware update, so their columns can differ.
Readers union by column name and never by position.
In DuckDB that means `union_by_name = true`, plus `hive_types` so the padded keys are integers.

```sql
SELECT * FROM read_parquet(
  's3://walkthru-earth/opensensor-space/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/year=*/month=*/day=*/*.parquet',
  hive_partitioning = true,
  hive_types = {'year': 'INTEGER', 'month': 'INTEGER', 'day': 'INTEGER'},
  union_by_name = true)
WHERE year = 2026 AND month = 10 AND day = 24;
```

A name means one thing on every board, see [Shared columns](#shared-columns). So one query reads PM2.5 from every Thing.
The queries below are for files of that column list. A file with `boot_id_hi` is older and has no `sensor_status`, so the
filter would drop its rows with no message. Keep older files in another place, or read them by property, see the end of this part.

```sql
SET TimeZone = 'UTC';
WITH samples AS (
  SELECT DISTINCT ON (thing, boot_id, sequence) *
  FROM read_parquet('s3://<bucket>/<prefix>/thing=*/year=*/month=*/day=*/*.parquet',
    hive_partitioning = true, union_by_name = true,
    hive_types = {'year': 'INTEGER', 'month': 'INTEGER', 'day': 'INTEGER'}))
SELECT thing, date_trunc('hour', event_time_utc_us) AS hour, avg(pm25_ug_m3) AS pm25_ug_m3
FROM samples WHERE sensor_status = 4
GROUP BY ALL ORDER BY ALL;
```

- `DISTINCT ON` drops a row that is in two files, by the three values that identify it.
- `pm25_ug_m3` is always the main particle sensor. A second sensor has its own names, such as `sen6x_pm25_ug_m3`.
  A board never fills a plain name from a second sensor, since the series would change instrument with no mark in the row.
  A reader who accepts a mix writes `coalesce(pm25_ug_m3, sen6x_pm25_ug_m3, sps30_pm25_ug_m3)` and leaves the status filter
  out, because each of these values is null unless its own sensor is valid. A Waveshare V2 with only a SEN63C needs this.
  Only a Waveshare V2 has the last two columns. With no V2 file under the glob DuckDB does not find them and the query fails,
  so name only the columns the files have.
- Plantower and Sensirion values come from different instruments. The footer `sensors` names the model of each file.
  The main sensor is the entry with the empty prefix. With no such entry `main_sensor` is null.
  A file with no `opensensor` footer, such as a merged one or one from a power cut, keeps all its rows and gives null too.
  That needs the `LEFT JOIN`. A plain `JOIN` drops those rows with no message.

```sql
SELECT * FROM read_parquet('**/*.parquet', union_by_name = true, filename = true)
LEFT JOIN (SELECT file_name AS filename, (footer->>'$.sensors[*].model')[
        list_position(footer->>'$.sensors[*].prefix', '')] AS main_sensor
      FROM (SELECT file_name, decode(value)::JSON AS footer
            FROM parquet_kv_metadata('**/*.parquet') WHERE decode(key) = 'opensensor')) USING (filename);
```

**Settled rows.** Status 4 means the warm up is over and the value is valid. It does not mean the value is settled.
A Plantower has status 1 for 30 seconds, and its columns have `opensensor:settle_s` 180. A row is settled when its status
is 4 and its time since boot, from the footer [`clock`](#parquet-footer), is at least `opensensor:settle_s` of the column.

```sql
WITH footers AS (
  SELECT file_name AS filename, decode(value)::JSON AS footer
  FROM parquet_kv_metadata('**/*.parquet') WHERE decode(key) = 'opensensor'),
timed AS (
  SELECT * EXCLUDE (footer), (epoch_us(event_time_utc_us) - (footer->>'$.clock.anchor_utc_us')::BIGINT
    + (footer->>'$.clock.anchor_mono_us')::BIGINT) / 1e6 AS since_boot_s
  FROM read_parquet('**/*.parquet', union_by_name = true, filename = true, hive_partitioning = true)
  LEFT JOIN footers USING (filename)),
samples AS (
  SELECT DISTINCT ON (thing, boot_id, sequence) * FROM timed
  ORDER BY thing, boot_id, sequence, since_boot_s NULLS LAST)
SELECT *, sensor_status = 4 AND since_boot_s >= 180 AS settled FROM samples;
```

- 180 is the largest `opensensor:settle_s` of all four boards, so it is safe for every sensor. The template of a file has the
  exact value of each column, such as 30 for the PM of a SEN63C.
- `settled` is null for a row with status 4 in a file with no footer, because its time since boot is not known.
  `WHERE settled` drops such rows, so count them first.
- Close to the limit a row can be judged wrong by the size of a clock correction later in its file, see
  [Parquet footer](#parquet-footer). A higher limit, such as 190, makes that less likely. It is no
  guarantee, since the sum of the corrections has no fixed limit.
- For a second sensor use its own status, such as `sen6x_status`.
- A sensor that lost power while the board ran on has status 1 again. The time since boot does not show that, so there
  count `opensensor:settle_s` from the first of those rows.

A tool that must also know units, gates and columns of other boards maps them by `opensensor:property`,
as [query-by-property.sql](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/docs/examples/query-by-property.sql) does.

Without `hive_types`, DuckDB reads `month=09` as the text `09` and `month = 9` matches nothing.

A Thing writes about 96 Items a day. A catalog host MAY add a
[stac-geoparquet](https://radiantearth.github.io/stac-geoparquet-spec/latest/) item mirror at
`thing=<uuid>/items.parquet`, so a client reads all Items in one request. It is a Collection asset with type
`application/vnd.apache.parquet` and role `collection-mirror`. The Item JSON stays the source of truth,
and the mirror MUST hold exactly the published Items, one row each, or not exist.

## Writers

Each document has one writer. Firmware [DR 0001](https://github.com/walkthru-earth/opensensor-space-firmware/pull/137) records the same split.

| Document | Writer | When |
| --- | --- | --- |
| File Item | The board | At file close, as the sidecar `<file>.json`, only for dated `data_HHMM` files |
| Thing Collection | The board | From its upload ledger and owner config, after each upload |
| Collection README.md and AGENTS.md | The board | With the Collection, rendered from it, see [Portolan](#portolan) |
| Root Catalog, its README.md and AGENTS.md | The catalog host's publish job | When a Thing joins or leaves the catalog |
| Year and month Catalogs, their README.md and AGENTS.md | The catalog host | After each upload, from the File Items in the store |
| Thing thumbnail | The catalog host | When the Thing's cells change |
| `items.parquet` | The catalog host | Optional, rebuilt from the Item JSON |

The board writes `collection.json`, its README.md and AGENTS.md and every `<file>.json` and never reads the bucket.
The catalog host writes only the root files, the year and month Catalogs with their README.md and AGENTS.md,
`thing=<uuid>/thumbnail.png` and `thing=<uuid>/items.parquet`. It never edits a board document.

The phone app and an indexer transport and validate these documents.
They MAY rebuild a File Item or a Thing Collection from the files, the footers, the templates and the owner config.
A rebuilt document MUST equal the board's under [Canonical form](#canonical-form), and a tool never publishes one that differs.
The owner config is not published. An indexer takes the owner fields of the source table below from the published Collection
and rebuilds the rest.
The phone writes a File Item only when it is the Thing, that is when the phone itself logs and uploads the file.
When the phone uploads a board's file after a BLE or LAN sync, the file and its Item are published,
but the Collection does not list it in its extent until the board learns of that upload. Telling the board is future work.

The File Item travels with its Parquet file, so the data `href` is relative, `./<file>.parquet`.
Its links are relative too. `root` is `../../../../catalog.json`, `parent` is `../catalog.json`, the month Catalog,
and `collection` is `../../../collection.json`. On a card or in a phone archive there is no
month Catalog, so `parent` does not resolve there. Readers of those copies read Items by path.
A standalone owner bucket has the same links. Its owner runs the catalog host tool on it, see [Catalog host documents](#catalog-host-documents).

The board fills the Thing Collection from four sources.

| Source | Fields |
| --- | --- |
| Template | `item_assets.data` columns with their display hints, `table:primary_datetime`, `table:primary_geometry`, `keywords`, `instruments`, `opensensor:sample_interval_s`, `opensensor:primary`, `opensensor:scales`, the dictionary link |
| Footer of the latest file | `id` from `thing.id`, `opensensor:mobility`, the template link `href` and `file:checksum` |
| Upload ledger | `extent`, the union of uploaded Item boxes and the earliest uploaded `start_datetime`, `updated`, the latest uploaded `end_datetime`, and the year child links |
| Owner config | `title`, `description`, `providers`, contacts, the upload `target` that gives `partition:glob` and `storage:schemes`, `source_url` for the `via` link of a mirror, column display hints, `opensensor:primary`, `opensensor:scales` |

The latest file is the one with the latest window start. A reboot or a firmware update can leave two files in one window,
and their footers can name different templates. Then the one with the latest `end_datetime` wins,
then the greater file name in byte order, so the board and an indexer take the same footer.
The owner sets the owner config at setup, and the board stores it. Everything else is fixed by this profile.
A board never shrinks `extent`. It keeps the ledger summary, the first start time, the latest end time and the union box, in NVS,
so an SD card swap or a lost ledger file does not reset it.

### Canonical form

Two writers that follow these rules produce equal documents.
Equal means the same JSON value. Key order and white space do not matter, array order does.
Numbers compare as IEEE 754 doubles, so any printing that reads back to the same double is fine, such as C `%.17g`.
Geometry coordinates, `bbox` and the Collection `extent.spatial` compare within 1e-9 degrees.
[scripts/canonical.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/canonical.mjs) is the reference builder, and `npm run check-profile` rebuilds every example from its rows.
`npm run --silent canonical -- item <file.parquet>` reads a data file, finds its template in `templates/` by the footer
`template.sha256` and prints the canonical File Item. `--silent` keeps npm's banner out of the JSON.
`--templates <dir>` searches another folder, and `--template <file.json>` names one file, whose bytes must hash to the same digest.
`--expect <item.json>` prints the differences instead, and `npm run --silent canonical -- compare <a.json> <b.json>` compares two documents.
The command exits 0 when equal, 1 on a difference, 2 on bad input and 3 when the file gets no Item.
Bad input is a file it cannot read, an empty option, a template of another digest or a footer it cannot build from.
[fixtures/golden/](https://github.com/walkthru-earth/stac-opensensor/tree/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/fixtures/golden) holds one Parquet data file per board with the board's column types,
its `opensensor` and `geo` keys, and its expected Item beside it as `<file>.json`.
`npm test` builds the Item of each committed file and compares it with the expected one.
[scripts/make-golden.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/make-golden.mjs) writes them from `fixtures/`, uncompressed, since the JavaScript writer has no LZ4.
`npm test` does not rerun it, so a change to `fixtures/` needs it run and its diff committed.
Files written by a board join the set once captured.
A firmware or mobile writer test loads these files at a full 40 character commit of this repo and expects the same Item.
Every rule fits an ESP32-S3. Each needs one pass over the rows, sums in doubles and H3 C.

| Topic | Rule |
| --- | --- |
| Datetimes | RFC 3339 in UTC with `Z`. Whole seconds have no fraction, otherwise the microseconds with trailing zeros removed, such as `13:00:00.4123Z` |
| Item `id` | The UTC date of the window as `YYYY-MM-DD`, `_` and the file name without its extension |
| Item times | `start_datetime` and `end_datetime` are the smallest and largest `event_time_utc_us`, `datetime` is `null` |
| Item `opensensor:sample_interval_s` | The footer `sample_interval_ms` ÷ 1000 |
| Item boot, rows and counter | `opensensor:boot_id` is the footer `firmware.boot_id`, `opensensor:sequence_range` the smallest and largest `sequence` of the rows, `opensensor:file_counter` the footer `file.counter` |
| Statistics columns | Every column whose role is `physicalMeasurement` or `modelResult` and whose type is numeric, int8 to uint64, float or double, in template order, and only columns the file has |
| Statistics entry | `name`, `type` and `statistics`, nothing else. `table:columns` is left out when no column qualifies |
| Counted rows | The value is not null, is finite after a float32 value is widened exactly to a double, and passes `opensensor:valid_when`. A gate on a missing or null column fails. `opensensor:settle_s` does not remove rows |
| `minimum` and `maximum` | The widened values, unrounded |
| `mean` | The sum of counted values in row order ÷ their count, rounded to 2 decimals |
| `valid_percent` | 100 × counted rows ÷ `table:row_count`, rounded to 2 decimals. A column with no counted row has only `valid_percent` `0` |
| Rounding | Half away from zero, sign(v) × floor(\|v\| × 100 + 0.5) ÷ 100 in doubles, each operation rounded on its own with no fused multiply add. C and Kotlin Native builds use `-ffp-contract=off` |
| Item `stac_extensions` | Table, File, Grid for a fixed Thing only, Anonymized Location, the OpenSensor extension, this profile, in that order |
| Item `links` | `root`, `parent` to `../catalog.json`, `collection`, in that order, each with type `application/json` |
| Item data asset | `href`, `type` `application/vnd.apache.parquet`, `roles` `["data"]`, `title` `Parquet data file`, `description` `One rotation window of the Thing samples, one row per sample, with a native GEOMETRY point column.`, `file:size`, `file:checksum`, `table:row_count` and the statistics |
| Item properties | `datetime`, `start_datetime`, `end_datetime`, `opensensor:mobility`, `opensensor:sample_interval_s`, `opensensor:boot_id`, `opensensor:sequence_range`, `opensensor:file_counter`, `grid:code` for a fixed Thing, `anon:size`, `anon:warning` |
| Geometry | The steps in [File Item](#file-item). H3 C 4.5.0 is the reference, the version the firmware vendors and h3-js 4.5.0 wraps |
| Collection `stac_extensions` | Table, CF, Classification, File, Partition, Storage v2.0.0 when the target has a scheme, Contacts when the owner gives a contact, Portolan v0.3.0, the OpenSensor extension, this profile, in that order |
| Collection `title` and `description` | The owner's, else the template `title` and `A <mobility> Thing, <template title>. Each Item is one Parquet file of <interval> second samples.` |
| Collection `providers` | The owner's providers in the owner's order, with the one `host` provider moved last |
| Collection `updated` | The latest uploaded `end_datetime`, compared as int64 microseconds |
| Collection `links` | `root`, `parent`, the README `describedby`, `agents`, the dictionary `describedby`, the template `describedby` titled `Board template`, `via` for a mirror, `license`, then one `child` per UTC year, in that order |
| Collection README and agent links | `{"rel": "describedby", "href": "./README.md", "type": "text/markdown", "title": "README"}` and `{"rel": "agents", "href": "./AGENTS.md", "type": "text/markdown", "title": "Guide for AI agents"}` |
| Collection `via` link | Only for a mirror, `href` the owner's `source_url`, type `text/html`, title `Thing source` |
| Collection `child` links | `./year=YYYY/catalog.json`, type `application/json`, title `Files of YYYY`, one per year from the `extent` start to `updated` |
| Collection `assets` | `thumbnail` with `href` `./thumbnail.png`, type `image/png`, roles `["thumbnail"]`, title `Map preview`, description `The H3 cells of the Thing, drawn by the catalog host.` |
| Collection `storage:schemes` | One entry named `upload`, see [Upload targets](#upload-targets). Left out for Google Cloud Storage |
| Collection `extent` | One `bbox` from the ledger and one interval from the ledger start to `null`. The ledger start is the earliest instant, compared as int64 microseconds, never as text |
| Collection `license` | `CC-BY-4.0` |
| Collection `root` and `parent` links | `href` `../catalog.json`, type `application/json` |
| Collection dictionary link | The template's `describedby` link of type `text/plain`, copied unchanged |
| Collection template link | `href` from the footer template `href`, type `application/json`, title `Board template`, `file:checksum` `1220` and the footer template `sha256` |
| Collection `license` link | `href` `https://creativecommons.org/licenses/by/4.0/`, type `text/html`, title `CC BY 4.0` |
| Collection columns | The template columns in template order, with the owner's display hints merged over the template's, key by key |
| Collection `opensensor:primary` | The owner's, else the template's, else left out |
| Collection `opensensor:scales` | The template's scales overlaid by the owner's, keeping only ids a column names. Left out when none is named |

A file gets no Item when its name is not a [file name](#file-names) of this profile, its footer has no Thing id or mobility, it has no rows,
a row has no UTC time, no row is located, a cell is not resolution 8, or a fixed Thing file holds more than one cell.
It also gets none when its name or partition is not the window of its earliest row, its footer `rotation_interval_s` is not 900,
its footer has no `file.counter` or a row has no `sequence`.
A null or zero `h3_cell_id` is not located.

## Thing Collection

| Rule | Level |
| --- | --- |
| `stac_extensions` lists Table v1.3.0, the OpenSensor extension and this profile | MUST |
| `license`, `keywords` and `instruments` are set | MUST |
| `opensensor:sample_interval_s` is set | MUST |
| `opensensor:mobility` is set, the same value as `thing.mobility` in the footer | MUST |
| `stac_extensions` lists the Partition extension v1.0.0 and the fields in [Partitions](#partitions) are set | MUST |
| `providers` holds the Thing's owner as `producer` and the data host as `host` | MUST |
| The owner's point of contact uses the [Contacts](https://github.com/stac-extensions/contacts) extension | MAY |
| `item_assets.data` is a Parquet asset with role `data`, `table:primary_datetime` and `table:columns` | MUST |
| `item_assets.data` sets `table:primary_geometry` to `geometry` when the files have that column | SHOULD |
| One `describedby` link of type `text/plain` points at the firmware dictionary with its `file:checksum` | MUST |
| A `describedby` link of type `application/json` points at the board template with its `file:checksum` | SHOULD |
| Columns equal the template's columns in template order, apart from the [display hints](#display-hints) | MUST |
| `opensensor:scales` holds every scale a column points at | MUST |
| `opensensor:primary`, when set, names a column | MUST |
| A scale whose id is in the [scale registry](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/scales.json) equals that registry entry | MUST |
| `root`, `parent` and `child` links are relative | MUST |
| No `item` links on the Collection. The month Catalogs link each Item, and readers also use the glob or `items.parquet` | SHOULD |
| The rules in [Portolan](#portolan) hold | MUST |
| `extent.spatial` covers every published Item `bbox` | MUST |
| `extent.temporal` starts at the first published `start_datetime` and ends `null` while the Thing publishes | MUST |
| `extent` never shrinks | MUST |

## Portolan

A store that holds Things is a [Portolan](https://github.com/portolan-sdi/portolan-spec) catalog, so Portolan tools,
browsers and AI agents can read it with no OpenSensor knowledge.
Every Catalog and Collection lists `https://schemas.portolan-sdi.org/portolan/v0.3.0/schema.json` in `stac_extensions`.
File Items inherit it from their Collection.
Version 0.3.0 is the newest published Portolan schema and the one the rashid 0.4.0 validator applies.
The v0.4.0 draft has the same rules and no published schema yet, so this profile moves to it once it is published.

| Rule | Level |
| --- | --- |
| Every Catalog and Collection has a non-empty `title` and `description`. A Collection `title` and `description` hold no control character | MUST |
| Every Catalog and Collection links its README.md and AGENTS.md as in [README.md and AGENTS.md](#readmemd-and-agentsmd) | MUST |
| Every `child` and `item` link has a `title`. Item links have type `application/geo+json` | MUST |
| `license` is an SPDX identifier, never `proprietary` or `other`. A Thing Collection is `CC-BY-4.0` | MUST |
| Exactly one provider has the `host` role, listed last, with an http or https `url` or an `email` address | MUST |
| A mirror has a `via` link of type `text/html` to an https source, see [Providers and mirrors](#providers-and-mirrors) | MUST |
| The Collection has `updated` and a `thumbnail` asset of type `image/png`, `image/jpeg` or `image/webp` | MUST |
| `partition:glob` is an absolute `s3`, `gs` or `az` URL, never a relative path or an https URL | MUST |
| An `s3` glob has an `aws-s3` or `custom-s3` scheme whose `bucket` is the glob bucket, an `az` glob an `ms-azure` scheme whose `container` is the glob container | MUST |
| The Storage extension v2.0.0 is listed exactly when `storage:schemes` is set | MUST |
| The `platform` of every `custom-s3` scheme is `http://` or `https://`, a host and an optional port of 1 to 5 digits, with nothing after it, see [Platform](#platform) | MUST |
| The `region` of every scheme that has one is 1 to 32 lower case letters, digits and hyphens | MUST |
| Every File Item is linked by an `item` link of its month Catalog, and every `item` link names a File Item in the store | MUST |

### Upload targets

The owner config `target` names where the board uploads. It holds no secret.
Access keys, session tokens, source.coop keys and SAS tokens stay on the device and never reach a published file.

| `kind` | `flavor` | Owner fields | `partition:glob` starts | `storage:schemes.upload` |
| --- | --- | --- | --- | --- |
| `s3` | `aws` | `bucket`, `region`, `prefix` | `s3://<bucket>/<prefix>/` | `type` `aws-s3`, `platform` `https://{bucket}.s3.{region}.amazonaws.com`, `bucket`, `region`, `title` `Amazon S3` |
| `s3` | `generic` | `bucket`, `endpoint`, `public_endpoint` when people read at another address, `region` when the store needs one, `prefix` | `s3://<bucket>/<prefix>/` | `type` `custom-s3`, `platform` the `public_endpoint`, else the `endpoint`, `bucket`, `region` when given, `title` `S3 compatible object storage`. With the `public_endpoint` `https://data.source.coop` it is the scheme of `sourcecoop` |
| `s3` | `gcs` | `bucket`, `prefix` | `gs://<bucket>/<prefix>/` | None, and the Storage extension is left out |
| `sourcecoop` | | `account`, `product`, `prefix` | `s3://<account>/<product>/<prefix>/` | `type` `custom-s3`, `platform` `https://data.source.coop`, `bucket` the account, `region` `us-west-2`, `title` `Source Cooperative` |
| `azure_sas` | | `account`, `container`, `prefix` | `az://<container>/<prefix>/` | `type` `ms-azure`, `platform` `https://{account}.blob.core.windows.net`, `account`, `container`, `title` `Azure Blob Storage` |

`prefix` is optional. It is slash separated segments of letters, digits, dots, hyphens and underscores, with no empty segment.
The glob always continues with `thing=<uuid>/year=*/month=*/day=*/*.parquet`.
A generic `endpoint` is `http` or `https` with a host and an optional port and no path, such as `http://minio.local:9000`.
It starts with `{bucket}.` for a store that only serves virtual host style.
The generic flavor covers MinIO, RustFS, Ceph, Cloudflare R2 and other S3 compatible stores.
Source Cooperative serves objects path style at `https://data.source.coop/<account>/<product>/`, so the account is the bucket
and follows the bucket rule below.
A `bucket` and a Source Cooperative `account` are 3 to 63 lower case letters, digits, dots and hyphens,
starting and ending with a letter or digit. Google Cloud Storage also allows underscores, but this profile does not.
A `region` is 1 to 32 lower case letters, digits and hyphens, such as `eu-west-1` or `auto`. Amazon S3 needs one.
A generic target with no `region` or an empty one publishes none, unless its `public_endpoint` is
`https://data.source.coop`, see [Public endpoint](#public-endpoint).
Any other text is refused, also behind a `public_endpoint`.
A store in virtual host style, an `endpoint` starting `{bucket}.`, is read in DuckDB with that endpoint less `{bucket}.`
and `URL_STYLE 'vhost'`, since DuckDB puts the bucket in front itself.
A target the board cannot map gives no Collection, and the board reports it at setup.

#### Platform

The `platform` of a `custom-s3` scheme is the address people read the store at. The rule is about its form only.
The host is a name, an IPv4 address or an IPv6 address in square brackets. A name holds ASCII letters in either case, digits, dots,
hyphens and underscores, characters that are not ASCII and are no space or control character, and placeholders of the Storage
extension, such as `{bucket}` or `{region}`. A placeholder is letters, digits and underscores in braces.
Another writer may use all of these. A board writes only what [Upload targets](#upload-targets) and
[Public endpoint](#public-endpoint) allow, and `{bucket}.` is the only placeholder the README.md and AGENTS.md of this profile fill in.

These are refused, also in a scheme that is not the one of the glob.

- **A user or a password.** It can be a secret, and a public store needs none.
- **A path, a query or a fragment, also a single slash at the end.** Readers put the bucket and the key right after the address,
  and the DuckDB and GDAL settings take its host and port only.
- **Any other character in the host.** That is a space, a control character and every other ASCII sign, such as a quote,
  a backtick, a backslash, `<`, `>`, `|`, `;`, `$`, `(`, `)` and `%`. No host name has them.
- **A port that is not 1 to 5 digits.** Such a text is no address.

#### Public endpoint

A board can upload to one address while people read the same objects at another, for example through a gateway that speaks S3.
Then a generic target gives `public_endpoint`, the address people read at. It is optional, and with no `public_endpoint`
nothing changes.

- **Use.** It is the `platform` of `storage:schemes`, so every read address in the Collection, README.md and AGENTS.md comes
  from it. The upload `endpoint` appears in no published file, unless the two are the same address, which is allowed.
- **Same place.** The public store MUST serve each object under the same bucket and key, path style, as
  `<public_endpoint>/<bucket>/<prefix>/thing=<uuid>/`. This holds for an upload in virtual host style too.
  A public address that leaves out the bucket or changes the prefix cannot be named here.
- **Form.** `https://`, a host, then an optional port. No path, no slash at the end, no user, query or fragment. At most 96 bytes.
- **Host.** A DNS name in lower case with two or more labels. A label has 1 to 63 letters, digits and hyphens, with a letter
  or digit at each end, and the last label starts with a letter. So an IP address and `{bucket}.` are refused.
- **Port.** 1 to 65535 with no leading zero. 443 is refused, since it is the default and one address has one form.
- **Other targets.** Only a generic target takes it. Every other target has one fixed address and refuses the field.
- **Empty.** An empty text is refused. A writer with no value leaves the field out.
- **Product.** With `https://data.source.coop` the first segment of `prefix` is the product, so a target with no `prefix` or an
  empty one is refused. It would make `thing=<uuid>` the product, and no such place exists. The same holds for a generic target
  with no `public_endpoint` and that address as its `endpoint`.
- **Known to the board.** A board that does not know the field publishes the upload `endpoint`. So an app MUST NOT set up a target
  that needs `public_endpoint` on such a board.

The form cannot tell that an address is public. `https://minio.local` fits the rules and only a LAN can read it.
So whoever sets up a target SHOULD read one uploaded object at its public address.

There is no public form of `region`. The one `region` signs the upload and is published, so a gateway takes the region of the
store behind it. Source Cooperative is the one public store this profile knows. With `https://data.source.coop` the scheme
has the `region` `us-west-2` and the `title` `Source Cooperative`, whatever `region` the upload signs for.
The documents then equal those of a `sourcecoop` target for the same place, byte for byte.
The provider with the role `host` does not come from the target and stays what the owner config says.
For files at source.coop that is Source Cooperative, see [Providers and mirrors](#providers-and-mirrors).

[fixtures/upload-targets.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/fixtures/upload-targets.json) holds accepted targets with their glob, scheme and https folder,
and targets that MUST be refused, for the tests of the board and the app.

### README.md and AGENTS.md

Each Catalog and Collection has a README.md for people and an AGENTS.md for AI agents in its own folder.
They are plain Markdown with no HTML, in UTF-8. Owner text, a title, a description or a provider name, goes in with
`<`, `>`, `|`, `[`, `]` and `\` escaped by a backslash, so it never turns into HTML, a link or a broken table row.
The board renders the Collection pair from its Collection each time it writes it and uploads the three files together.
The catalog host renders the pair of each Catalog it writes.
[scripts/portolan.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/portolan.mjs) holds the reference renderers. Another writer MAY word the text differently,
but it MUST keep the sections below as level 2 headings in this order. More sections MAY follow them.
The files never hold a secret, a Wi-Fi name, a device PIN or a position finer than the H3 cell.

| File | Writer | Link from its document | Required content |
| --- | --- | --- | --- |
| Collection README.md | The board | `describedby`, `./README.md`, type `text/markdown`, title `README` | First line `# <title>`. Sections `Data`, `Columns`, `Reading`, `License`, `Provenance`. The glob in a code span, every column name in a code span, the license identifier |
| Collection AGENTS.md | The board | `agents`, `./AGENTS.md`, type `text/markdown`, title `Guide for AI agents` | A level 1 heading. Sections `Access`, `Schema`, `Quality`, `Queries`, `Related`. The glob in a code span, `hive_types` and `union_by_name` |
| Catalog README.md | The catalog host | The same `describedby` link | First line `# <title>`. Sections `Contents`, `License`, `Provenance` |
| Catalog AGENTS.md | The catalog host | The same `agents` link | A level 1 heading. Sections `Access`, `Layout` |

The README `Reading` section and the AGENTS `Queries` section give a DuckDB query for the target.
It sets an anonymous secret for the store when DuckDB needs one, then reads the glob with `hive_types` and `union_by_name`.
Every text value in it is in single quotes with a single quote inside doubled. A column name with another character than
ASCII letters, digits and underscores, or with a digit first, is in double quotes. A file whose query would hold a control character is not written.
The AGENTS `Access` section also gives the GDAL path of one file, `/vsis3/`, `/vsigs/` or `/vsiaz/`, with its config options,
since GDAL takes no glob. The README column table names each quantity by its CF standard name, linked to its property URI.

### Providers and mirrors

The provider with the role `host` is, in the words of STAC, "the actual provider offering the data on their storage".
It is not who runs an upload service, gives the keys or does removals. It is not the cloud company under a bucket either,
so an owner who publishes from a bucket of their own is the host.

Source Cooperative is the host of every Thing whose files are at source.coop, whoever has the account there and whether the board
uploads directly or through a gateway. The owner config then gives the provider `Source Cooperative` with the role `host`,
and its `url` is the page of the product, `https://source.coop/<account>/<product>`.
For the shared place that is `https://source.coop/walkthru-earth/opensensor-space`.
Walkthru.Earth runs that place and its upload service, and is who to ask for a key or a removal. It does not host the files.

Portolan calls a Collection a mirror when no `producer` provider has the host's name, compared trimmed and case folded.
A Thing whose owner is also the host lists one provider with the roles `producer`, `licensor` and `host` and is official.
A Thing with another host, such as Source Cooperative or a community network, is a mirror.
Its owner stays the `producer` and `licensor`.
A mirror MUST link its source with `via`, so the owner config then MUST give `source_url`, an https page about the Thing.
A board with no `source_url` for a mirror publishes no Collection and reports it at setup.

The `source_url` SHOULD NOT lead to the store that holds the files, such as its product page, since the reader is there already.
A hosted Thing is a mirror, because its owner produces the data and somebody else hosts it. Its `source_url` is the owner's page
about the Thing. When there is none, it is the address of the Thing on the page of the OpenSensor registry,
`https://registry.opensensor.space/#<uuid>`, with the UUID in lower case. That page is not part of the store.
The address follows from the UUID, so a board or an app can fill it in at setup, before the Thing is listed.
It opens the row of the Thing once the page has a row with that UUID as its `id`. Until then it opens the top of the page,
which lists other Things and does not name this one. So it is a fallback, and a page of the owner is better.
An official Collection has no `via` link. Every Collection carries `updated`, which Portolan asks of a mirror.

### Catalog host documents

The catalog host runs after uploads, reads the File Items in the store and writes the documents below.
It never edits a board document. The board names `thumbnail.png` and the year Catalogs before the host has written them,
so a store is complete only after the host has run.

| Document | `id` | `title` | Links after `root`, `parent`, README and `agents` |
| --- | --- | --- | --- |
| Root Catalog | The host's | The host's | One `child` per Thing, `./thing=<uuid>/collection.json`, titled with the Collection title, then `license` |
| Year Catalog | `<uuid>-YYYY` | `<Collection title>, YYYY` | One `child` per month with a File Item, `./month=MM/catalog.json`, type `application/json`, titled `<Month> YYYY` |
| Month Catalog | `<uuid>-YYYY-MM` | `<Collection title>, <Month> YYYY` | One `item` per File Item, `./day=DD/<file>.json`, type `application/geo+json`, titled `<D> <Month> YYYY, window from HH:MM UTC`, with `, file <n>` for a further file, sorted by href |

The root Catalog `root` is `./catalog.json` and it has no `parent`. It carries `updated`, the latest Collection `updated`,
and leaves it out while it links no Thing.
A new Thing whose Collection is missing or not valid gets no link and no year or month Catalogs.
A published link stays until the owner takes it out by name, since a listing of the store can end early.
The root README.md names it under a `Things without a Collection` heading after the required sections.
A root MAY also link other datasets, each as `./<folder>/collection.json` or `./<folder>/catalog.json`.
The host then keeps those links and the fields, README.md and AGENTS.md of that root, and `updated` never goes back there.
A year Catalog has `root` `../../catalog.json` and `parent` `../collection.json`.
A month Catalog has `root` `../../../catalog.json` and `parent` `../catalog.json`.
Each lists the Portolan schema in `stac_extensions` and has a description.
The thumbnail is a PNG of the union of the Thing's Item geometries.
The Collection names it without `file:size` and `file:checksum`, since the board cannot know the bytes.
Portolan reports that as a warning. A standalone owner bucket with no catalog host still needs these documents,
so the owner runs the host tool on it.
[scripts/catalog-host.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/catalog-host.mjs) is that tool. It writes all of them but the thumbnail,
and [docs/catalog-host.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/docs/catalog-host.md) says how to run it.
Portolan core names a collection folder by its id. Here the folder is `thing=<uuid>`, the hive key the glob reads,
and the id is the bare `<uuid>`. rashid does not flag the difference.

### Validation

`npm run check-profile` rebuilds every file of `examples/` with [scripts/make-examples.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/make-examples.mjs),
checks every README.md and AGENTS.md, builds a Collection for each upload target and rejects broken Portolan documents.
The examples were also checked with the Portolan validator rashid 0.4.0 at commit `382f355`, which applies profile v0.3.0.
It reports no error. It warns that a Thing id, a UUID, can start with a digit and that the thumbnail has no size or checksum.
With the golden Parquet files beside their Items it adds warnings for the missing bbox covering column
and for columns with no description, and still no error.
rashid reads a `custom-s3` store only over https, so for an `http` endpoint such as a LAN MinIO it reports an info
and skips the data pass.

## Columns

Every column has `name`, `type` and exactly one value in `roles`. The role decides what else is required.

| Role | Meaning | Required beyond name, type and roles |
| --- | --- | --- |
| `physicalMeasurement` | Environmental reading | `unit`, `opensensor:property`, `opensensor:procedure`, `opensensor:field_id`, `opensensor:aggregate`, `opensensor:valid_when` |
| `auxiliaryInformation` | Board health such as battery or board temperature | `opensensor:procedure`, `opensensor:field_id`, `opensensor:aggregate` |
| `qualityInformation` | Status or code column | `opensensor:procedure`, `opensensor:field_id`, `opensensor:aggregate` |
| `modelResult` | Derived column | `unit`, `opensensor:derived`, `opensensor:aggregate` |
| `referenceInformation` | Identity or bookkeeping | Nothing more |
| `coordinate` | Time or position | Nothing more |

`opensensor:aggregate` says how a derived product rolls a column up over a longer period.
Two values are not CF `cell_methods` words and need their own rule.

| Value | Meaning | Roll-up |
| --- | --- | --- |
| `delta` | A counter stored as its change since the previous row, never negative | Sum of the deltas. A reader never differences them again |
| `circular_mean` | An angle in degrees, such as a wind direction | atan2(Σ sin, Σ cos) of the counted values, in [0, 360). See below for null |

A `circular_mean` is null in two cases, which a reader tells apart by the counted rows.
With no counted rows there is no value, and a reader shows no data, as for any missing measurement.
With counted rows whose resultant length √((Σ sin)² + (Σ cos)²) is at most 1e-9 times the counted rows,
such as 0 and 180, there is no direction, and a reader shows no prevailing direction instead of an angle.

A product that rolls a `circular_mean` up over longer periods keeps Σ sin, Σ cos and the counted rows of each window and adds them.
That gives the row-level result exactly, and its null cases follow from the totals.
Weighting each window's mean direction by its counted rows drops the resultant length, so it is not the same.
Windows of 0 and 120 and of 90 and 90 give 75 that way, and about 80.1 from the rows.
The Item core `statistics` `mean` stays the arithmetic mean of [Canonical form](#canonical-form),
so a reader never rolls a `circular_mean` column up from it.

### Shared columns

[registry/columns.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/columns.json) lists every column name with its one type, unit, property and Parquet `field_id`,
and the columns of each board. This list is the contract, and a board template follows it (OD-2026-12-22-2).

| Rule | Level |
| --- | --- |
| A row holds the time, the place, what the sensors measured and why a value is missing. Facts of the file, the boot or the board go in the footer | MUST |
| A column name has the same meaning, type, unit and `field_id` on every board | MUST |
| New names go at the end of the list. A name or an id is never changed or used again, also when no board writes it any more. `npm run check-columns` compares the list with the one on `main` | MUST |
| Ids from 1000 up are for tools, such as the `thing_id` of a merged file | MUST |
| The main sensor has the plain names. A second sensor has a prefix, `sen6x_` or `sps30_` | MUST |
| A PM, count or CO2 value is null unless its sensor status is 4 | MUST |

The order of the columns in a file carries no meaning, and a board leaves out the ids of columns it does not have.
Iceberg finds a column by its `field_id`, so files of every board fit one table.

The first seven columns are in every file. The last four are in every file of a board with a particle sensor,
which all four boards of today have.

| Column | Type | Meaning |
| --- | --- | --- |
| `event_time_utc_us` | int64 | UTC start of the reading, microseconds. In Parquet it MUST be `TIMESTAMP(MICROS, UTC)`, so readers see a time and not a number |
| `boot_id` | int64 | First 64 bits of the boot id. `printf('%016x', boot_id)` in DuckDB gives the first 16 characters of the footer value |
| `sequence` | int32 | Sample number since boot. A gap is a lost row |
| `time_source` | uint8 | Who set the clock, 1 phone, 2 clock chip, 3 network |
| `h3_cell_id`, `location_source`, `geometry` | int64, uint8, geometry | See [Location](#location) |
| `sensor_status` | uint8 | Main particle sensor, 0 missing, 1 warming, 2 stale, 3 sensor error, 4 valid, 5 other model than expected, 6 sleeping |
| `pm1_ug_m3`, `pm25_ug_m3`, `pm10_ug_m3` | float | Mass concentration of the main sensor. The atmospheric value of a Plantower, not CF=1 |

Notes on the others.

- Temperature and humidity of a SEN63C are stored as measured, also while the sensor warms up. Filter on its status to
  leave out the warm up. Those of a PMS5003T, the plain names on a Waveshare V2, are null unless the status is 4.
- `co2_ppm` has no prefix, since no board has two CO2 sensors. On a Waveshare V2 its gate is `sen6x_status`.
- `sensor_flags`, `sen6x_flags` and `sps30_flags` are the 32 bit status register of the sensor. The highest documented bit is 21.
- `battery_percent` stops at 100 on a CoreS3. On a Waveshare V2 it is the value of the fuel gauge, up to about 120.
- After a merge without footers, a `pm25_cf1_ug_m3` value marks a Plantower row and a `pm4_ug_m3` value a Sensirion row.

The firmware generates the templates in `templates/` from this list, and the checks hold every template to it.

## Display hints

Display hints tell a client how to show a column. They never change what a value means, so a reader that ignores them loses nothing.
A template MAY carry them, as the firmware build knows them, and the owner config MAY add or replace column hints key by key.

| Field | Where | Meaning |
| --- | --- | --- |
| `title` | Column | Default label, plain text |
| `description` | Column | Default longer text, plain text |
| `opensensor:title_i18n` | Column | Language code to label, for every other language |
| `opensensor:description_i18n` | Column | Language code to description, for every other language |
| `opensensor:title_i18n` | Class or bit field | Language code to the label of a `classification:classes` entry or a bit field |
| `opensensor:description_i18n` | Class or bit field | Language code to the description of a class or a bit field |
| `opensensor:decimals` | Column | Digits after the point when a value is shown, 0 to 9. Display only, the [Canonical form](#canonical-form) rounding of statistics does not change |
| `opensensor:group` | Column | One of the groups below |
| `opensensor:scale` | Column | Id of the health scale in `opensensor:scales` |
| `opensensor:primary` | Template or Collection | Name of the column a client shows first, such as `pm25_ug_m3` |
| `opensensor:scales` | Template or Collection | Scales by id, a registry scale copied whole |

Core `title` and `description` stay plain strings, as STAC defines them, so every STAC tool shows them.
Other languages go in the `_i18n` maps, keyed by a BCP 47 language code such as `ar`, the same shape as a Step `label`.
STAC has no inline translation field. The Language extension links whole translated documents, which a board cannot write.
A client picks the map entry for its language, else the plain field, else the registry English label.

`opensensor:group` is one of `particulate`, `gas`, `climate`, `light`, `motion`, `location`, `power`, `time` and `device`.
A client uses it to place an unknown column next to its kin.

### Fallback order

| Hint | Order |
| --- | --- |
| Column label | Column `opensensor:title_i18n` for the language, column `title`, registry `label` for the column's `opensensor:property`, then the column name with `_` as spaces |
| Class label | Class `opensensor:title_i18n` for the language, class `title`, then the class `name` with `-` and `_` as spaces |
| Bit field label | Bit field `opensensor:title_i18n` for the language, then the bit field `name` with `-` and `_` as spaces |
| Thing name | Collection `title`, template `title`, then the footer `thing.board` |
| Decimals | Column `opensensor:decimals`, registry `decimals`, then 0 for an integer column and 2 otherwise |
| Group | Column `opensensor:group`, then registry `group` |
| Scale | Column `opensensor:scale`, registry `scale`, then none. A registry `null` means none on purpose |
| Main metric | Collection `opensensor:primary`, template `opensensor:primary`, the first `physicalMeasurement` column with a scale, then the first `physicalMeasurement` column |

The owner's hints win over the template's because the owner config is merged over the template in the Collection.
A user's own overrides, such as a renamed card or a hidden column, stay in the app. They never enter STAC.

### Property registry

[registry/properties.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/properties.json) holds one entry per `opensensor:property` URI that a bundled template uses,
and entries for common measurements a new board may use, such as air pressure and NO2.
Each entry has a `label` and `definition` in English, and may have a `short_label`.
Measurements a card shows, such as temperature, PM2.5, CO2 and battery charge, also have Arabic.
A newer entry, such as the particle number concentrations, stays English until a speaker has checked its Arabic.
A client falls back to the English text when a label lacks the user's language.
Diagnostic and device labels stay English.
It also has an optional `symbol`, the `group`, an optional ASCII UCUM `unit` the templates use, default `decimals` and an optional default `scale`.
[registry/scales.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/scales.json) holds the shared scales by id.
Both validate against [json-schema/registry.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/registry.json).
The [Publish JSON Schema](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/.github/workflows/publish.yaml) workflow serves them beside the schemas,
at `https://walkthru-earth.github.io/stac-opensensor/<tag>/registry/properties.json` and `.../scales.json`.

`npm run check-profile` fails when a template column names a property the registry lacks or a unit that differs from the registry's.
So a new board that uses a new quantity adds its registry entry in the same change.
A client that meets an unknown sensor needs only the registry and the template to label it, round it and group it.

The WHO 2021 PM2.5 and PM10 24-hour scales are the only shared scales, the same steps and colours the app draws.
Every scale names the averaging period its bounds apply to in `period`, an ISO 8601 duration such as `P1D`.
A client that compares a shorter or longer mean against a scale says which period it shows.
PM1, PM4, the CF=1 particle columns, the PM2.5 batch candidate and CO2 point at `null`.
WHO 2021 sets no guideline for PM1 or PM4, CF=1 values are uncorrected, and the batch candidate is still under review.
CO2 is a documented TODO for the owner, who chooses a scale and its source before a client shows CO2 bands.

### Bit fields

A `{bitmask}` column SHOULD list its bits with `classification:bitfields` from
[Classification](https://github.com/stac-extensions/classification) v2.0.0, so a client can name a set bit without firmware source.
Each field has `offset`, `length` and `classes`, and MAY have `name` and `description`.
The SEN63C status register, `sensor_flags` or `sen6x_flags`, follows the Sensirion SEN6x device status register.
Bit 4 is `fan-error`, 6 `rht-error`, 11 `pm-error`, 12 `co2-error` and 21 `fan-speed-warning`,
as in the firmware [os_sen6x.h](https://github.com/walkthru-earth/opensensor-space-firmware/blob/e2eb30b6b1fb30b3e237d63e24ff5683a50cd185/firmware/common/sensors/src/os_sen6x.h#L128-L135).
Each bit field has the classes `0` `ok` and `1` `set`.
Today's firmware does not emit bit fields yet. `npm run check-profile` checks a template that does.

A class in `classification:classes` and a bit field or its classes MAY carry `opensensor:title_i18n` and `opensensor:description_i18n`,
the same maps as on a column, so a client shows a status in any language without its own strings.
A class keeps its plain `title` and `description` from Classification. A bit field has no `title`, so its map translates the `name`.
Class and bit field translations come from the template only. The owner config does not add or replace them.

## File Item

One Item describes one uploaded file, and has its name with `.json`.
Its `id` is the UTC date of the window, `_` and the file name without `.parquet`, such as `2026-10-24_data_1300`.
`data_1300` comes back every day, and STAC asks for an `id` that is unique in its Collection.
A file with no located row gets no Item. It is still uploaded with its footer, adds nothing to the Collection extent
and is found only by listing the partition.

| Rule | Level |
| --- | --- |
| `stac_extensions` lists Table, Anonymized Location v1.0.0, the OpenSensor extension and this profile | MUST |
| `stac_extensions` lists Grid v1.1.0 for a fixed Thing and leaves it out for a moving Thing | MUST |
| `collection` names the Thing | MUST |
| `id` is `YYYY-MM-DD_<file>` | MUST |
| `opensensor:mobility` is set, the same value as in the Collection | MUST |
| A fixed Thing's geometry is its H3 cell polygon, and `grid:code` is `H3-` plus the 15 character cell | MUST |
| A moving Thing's geometry is the union of the H3 cells its rows visited, a Polygon or MultiPolygon, with no `grid:code` | MUST |
| Every cell is resolution 8 | MUST |
| Geometry is never a device position, a cell centre or a track | MUST |
| `bbox` is the bounding box of the geometry | MUST |
| `anon:size` is `0.01` and `anon:warning` is the text below | MUST |
| `start_datetime` and `end_datetime` are the smallest and largest `event_time_utc_us`, `datetime` is `null` | MUST |
| `assets.data` is the Parquet file with role `data` and `table:row_count` | MUST |
| `assets.data` `href` is relative, `./<file>.parquet` | MUST |
| `root`, `parent` and `collection` links are relative | MUST |
| `parent` is the month Catalog `../catalog.json`, and `assets.data` has a `title` and a `description` | MUST |
| A writer uploads an Item only after the store holds its Parquet file with the bytes the Item describes | MUST |
| `assets.data` carries `file:size` and a SHA-256 multihash `file:checksum` of the uploaded bytes, with File v2.1.0 listed | MUST |
| `opensensor:sample_interval_s` is the footer `sample_interval_ms` ÷ 1000 | MUST |
| `opensensor:boot_id`, `opensensor:sequence_range` and `opensensor:file_counter` are set | MUST |
| Measurement columns carry core `statistics` for the file, as in [Canonical form](#canonical-form) | MUST |

Geometry is built the same way by every writer, so a regenerated Item is equal to the board's.

1. Take the distinct located `h3_cell_id` values of the file, not null and not zero, as 15 character lowercase H3 strings.
2. Sort them in ascending order.
3. Call H3 `cellsToMultiPolygon` on that list with GeoJSON order, longitude first and closed rings.
4. One polygon becomes a GeoJSON Polygon, more become a MultiPolygon. Coordinates are kept as H3 returns them.

A fixed Thing follows the same steps with its one cell. `bbox` is the minimum and maximum of every coordinate.

`anon:size` is twice the mean H3 edge length at resolution 8 in degrees at 111.32 km a degree.
That is 2 × 0.5314 km ÷ 111.32 km = 0.00955, rounded up to `0.01`. It is the same for fixed and moving Things.

| Mobility | `anon:warning` |
| --- | --- |
| `fixed` | `The geometry is the H3 cell chosen by the owner, not the device position.` |
| `moving` | `The geometry is the H3 cells the device visited, not its track.` |

`statistics` holds `minimum`, `maximum` and `mean` of the counted rows, and `valid_percent`, the counted rows over all rows.
A row counts when its value is finite and passes `opensensor:valid_when`. [Canonical form](#canonical-form) has the exact rules.

### Boot, rows and counter

The file name holds only the time. With these three fields a reader of the JSON alone can order the files of a window and see gaps.

| Field | From | Use |
| --- | --- | --- |
| `opensensor:boot_id` | Footer `firmware.boot_id` | Files with the same id come from one run of the board |
| `opensensor:sequence_range` | Rows, column `sequence` | Within one boot, a next file that does not start one higher means rows of another file or missing rows, see below |
| `opensensor:file_counter` | Footer `file.counter` | Within one boot, a missing number is a file this reader has not seen, see below |

A gap in the counter or in the row range is a reason to look further. The missing file can have no Item because
it has no location, still be on its way, or never have been finished. A GET for the next name does not find the first,
so look in a listing, or in the month Catalog for a file that has an Item. For a reader with only HTTP GET this gap is the only sign.

The window length is not a field, since it is 15 minutes for every file.
Each is one value and not a list, since each file has its own Item and holds rows of one boot.

## Location

The rows hold the location. The footer `opensensor` key holds none.

| Column | Type | Meaning |
| --- | --- | --- |
| `h3_cell_id` | int64, nullable | H3 cell of the row |
| `location_source` | uint8, nullable | Where the cell came from, see below |
| `geometry` | Parquet GEOMETRY, nullable | WKB Point at the cell centre, longitude and latitude in OGC:CRS84, no `crs` member |

A row with no location has null in all three columns. Never a 0 and never a partial set.

| `location_source` | Meaning |
| --- | --- |
| 0 | Reserved and never written. Kept in `classification:classes` as `nodata` |
| 1 | Configured by the owner, the usual case for a fixed Thing |
| 2 | The device's own GNSS fix |
| 3 | A fix sent by the phone app |

Every published Thing uses resolution 8, fixed or moving. A cell is about 0.74 km² with an edge of about 530 m.
The resolution is part of the cell id, so it has no column of its own. A publisher never coarsens.

In `table:columns`, `h3_cell_id` is type `int64`, role `referenceInformation`.
`location_source` is type `uint8`, role `qualityInformation`, aggregate `mode`.
Its codes go in `classification:classes` like every other code column.
`geometry` is type `geometry`, role `coordinate`, with no `unit`, and the data asset sets `table:primary_geometry` to `geometry`.

A fixed Thing writes its configured cell in every row with `location_source` 1.
When the owner moves a fixed Thing to a new cell, the firmware starts a new file and mobility stays `fixed`.
The Collection extent then covers every published cell.
Rows of the old cell stay in the old files unless the owner deletes those files.

A moving Thing writes the cell of each fix, so one file can hold many cells.
Its Item `bbox` is the box of the cell union, and the Collection extent is the union of the Item boxes.

The geometry is always the cell centre, never the raw fix, so the resolution sets how much a row reveals.
Parquet geospatial statistics on `geometry` give each row group a bounding box, and readers take the file box from them.
A file with a `geometry` column MUST also carry the standard GeoParquet 2.0.0 `geo` key, which belongs to GeoParquet, not to this profile.
It holds `version` `"2.0.0"` and `primary_column` `geometry`.
For that column it holds `encoding` `WKB`, `geometry_types` `["Point"]` and the file `bbox`, with no `crs`.
That `bbox` is over the cell centres of the located rows. A file with no located row has no `bbox`.
Without the `geo` key geopandas refuses the file. GDAL, DuckDB and pyarrow with geoarrow read the native type either way.
Points are 2D. GDAL reports a Point Z layer as an unknown type, so a height goes in its own column.
Moving Features trajectories are out of scope for now.

## Conventions

These choices hold for every Thing.

| Topic | Choice |
| --- | --- |
| Units | UCUM codes in core `unit`, for example `ug/m3`, `Cel`, `%`, `[g]` and `{particles}/dL` |
| Firmware unit labels | Kept in the template as `firmware.unit_labels` when they differ from the UCUM code |
| Roles | ACDD `coverage_content_type` values, one per column |
| Aggregation | CF `cell_methods` words, `mean` for readings, `point` for levels such as battery, `mode` for codes |
| Code meanings | `classification:classes` on the column, `nodata` on the missing value |
| CF names | `cf:standard_name` only where the CF definition matches exactly, never on CF=1 particle columns |
| Property URIs | Board neutral. A NERC P07 term first, then `http://vocab.nerc.ac.uk/standard_name/<cf name>/` for an exact CF match, else `urn:walkthru-earth:property:<quantity>`. Board and sensor go in `opensensor:procedure`, never in the property |
| Column ids | `opensensor:field_id` comes from [registry/columns.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/columns.json), one list for every board, append only. OD-2026-12-22-2 is a fresh baseline. An id of an older file has another meaning, so never put older files in the same Iceberg table |
| Time | `event_time_utc_us`, int64 microseconds since the Unix epoch, as `table:primary_datetime` |
| Location | H3 cell per row, resolution 8 for fixed and moving Things alike, see [Location](#location) |
| Health scales | WHO 2021 24-hour guideline and interim targets for PM2.5 and PM10 in [registry/scales.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry/scales.json), `period` `P1D`, labels in English and Arabic, `color_hint` per step. PM1, PM4 and CO2 have none yet |
| Checksums | SHA-256 multihash in `file:checksum`, the `1220` prefix then 64 hex characters |
| License | CC BY 4.0 |
| Firmware facts | LIVE keys, protocol floor and unit labels stay in the template under `firmware` |
| Display | Published [display hints](#display-hints) first, then the property registry, then the column name. A user's own overrides stay in the app |
| Bit masks | `classification:bitfields` on a `{bitmask}` column, one field per documented bit |

## OGC SensorThings mapping

The profile reuses the SensorThings words so a SensorThings client maps it without guessing.

| SensorThings entity | OpenSensor |
| --- | --- |
| Thing | One Thing Collection, `thing=<uuid>/`, footer `thing.id` |
| Datastream | One measurement column of the Thing, its `table:columns` entry with `opensensor:field_id` and `unit` |
| ObservedProperty | `opensensor:property` of the column |
| Sensor | `opensensor:procedure` of the column, listed in `instruments` |
| Observation | One value in one row. `phenomenonTime` is `event_time_utc_us`, `result` is the value |
| Location | The H3 cell. For a fixed Thing the Item `grid:code`, for a moving Thing the row `h3_cell_id` |
| HistoricalLocation | The rows over time. Each row carries the cell it was taken in |
| FeatureOfInterest | The air in the H3 cell of the row |

## Parquet footer

Every data file carries one key of ours, `opensensor`, in its Parquet key-value metadata, modelled on the GeoParquet `geo` key.
The standard `geo` key sits beside it, see [Location](#location).
The value is compact UTF-8 JSON that validates against [json-schema/footer.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/json-schema/footer.json).
No other key of ours is part of the contract.
A file stands alone, so a writer can build its Thing Collection and Item from the footer, the rows and the template it names.

| Field | Type | Description |
| --- | --- | --- |
| version | string | **REQUIRED**. The shared version, `0.2.` then the patch, such as `"0.2.0"`, see [Versioning](#versioning) |
| thing | object | **REQUIRED**. `id` (the Thing UUID), `device_id`, `board` (the slug used in template paths), `mobility` (`fixed` or `moving`), and optional `deployment_id` |
| firmware | object | **REQUIRED**. `version`, `schema` and `boot_id` (32 hex characters) |
| dictionary | object | **REQUIRED**. `sha256` equals `firmware.dict` in the template, plus optional `version` and `uri` |
| template | object | **REQUIRED**. `href`, an immutable URL, and `sha256`, the SHA-256 of the exact template bytes, equal to the template link `file:checksum` without `1220` |
| acquisition | object | **REQUIRED**. `sample_interval_ms` and `time_semantics`, plus optional `config_id`, `config` and `calibration_id` |
| clock | object | **REQUIRED**. `anchor_utc_us` and `anchor_mono_us`, the clock anchor of the last row, see below |
| sensors | array | **REQUIRED**. One entry per particle, gas or climate sensor that answered since boot. The main one, if it is there, goes first. `model`, `prefix`, plus optional `firmware` and `serial` |
| health | object | **REQUIRED**. Board values at file close. `heap_min_free_bytes`, `psram_free_bytes`, `rows_dropped`, `sample_deadlines_missed`, `storage_errors`, `queue_high_water`, plus optional `sensor_checksum_errors`, `sensor_length_errors` and `sensor_error` |
| file | object | **REQUIRED**. `rotation_interval_s`, always 900, `counter`, the number of the file within its boot from 0, `row_groups`, `row_group_rows_max`, `compression` and `purpose` |

Three version strings sit in a footer and each means something different.

| Field | Changes when |
| --- | --- |
| `firmware.version` | Any firmware release, such as `idf-cores3-parquet-v6.23` |
| `firmware.schema` | The column layout changes. It equals the template `id`, such as `cores3-telemetry-v7` |
| `dictionary.version` | The dictionary text changes. Only a label, the digest `dictionary.sha256` identifies it |

`clock` holds one moment in two clocks, UTC and microseconds since boot. The time since boot of any row is
`event_time_utc_us - anchor_utc_us + anchor_mono_us`. Compare it with `opensensor:settle_s`, see [Reading](#reading).
When a clock was wrong, the anchor of a later good file of the same boot gives the true time of the earlier rows.
The result is exact for the rows after the last clock correction in the file. For an earlier row it is off by the sum of the
corrections that came after it. A correction above 2 seconds starts a new file, so each of them is small, but there is no fixed
limit for the sum. In 2,470 files the largest error was 1.08 seconds, small next to a settling time of minutes.
The sensor status covers only the warm up, 30 seconds for a Plantower, and not the 180 seconds it needs to settle.

`sensors` tells which columns a model wrote. `prefix` is the start of their names and empty for the main sensor.
A Waveshare V2 with only a SEN63C has one entry, with the prefix `sen6x_`, and no main sensor.
Each template column also names its sensor in `opensensor:procedure`, which is the exact answer for a name such as `co2_ppm`.
A SEN63C reports its model. A Plantower does not, so there `model` is the one the firmware was built for,
and a swap for another Plantower shows at most in `firmware`.
`serial` is one the owner entered. A board MUST NOT publish a serial it read from a sensor, because that would name
the hardware for ever, also after a factory reset gave the Thing a new id.
A new `serial` starts a new file, as a new `deployment_id` does, so one footer never covers two units.

A counter in `health` runs since boot. A file that lost its footer in a power cut has none of these three members.

`purpose` is `telemetry` for a normal file. `codec-comparison-duplicate-rows` marks a benchmark copy that repeats rows and is never published.
`time_semantics` is free text from the firmware. It says which instant `event_time_utc_us` estimates
and names no column the file lacks. Readers show it and never parse it.
`compression` is the upper case Parquet codec, `LZ4_RAW` or `UNCOMPRESSED` on today's boards.
`acquisition.config` is the acquisition settings as compact JSON text. `deployment_id` and `calibration_id` are `unknown` until the owner sets them.
Every footer object stays open. Readers ignore members they do not know.

Numbers are JSON numbers. The footer `sample_interval_ms` is the truth for that file, and the template value is only the default.
The Item takes its interval from the footer and the Collection from the template, so an owner who changes the interval sees both.
`npm run check-profile` warns when they differ, and never fails.
Code meanings, such as clock quality codes, belong in the template, not in the footer.
DuckDB reads it with `SELECT value::JSON FROM parquet_kv_metadata('file.parquet') WHERE key = 'opensensor'`.
Examples [footers/m5stack-cores3.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/m5stack-cores3.json),
[footers/waveshare-esp32-s3-sim7670g.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/waveshare-esp32-s3-sim7670g.json) and
[footers/elecrow-crowpanel-epaper-42.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/elecrow-crowpanel-epaper-42.json).
Firmware and app docs cite this profile by its full 40 character commit.

## Board template

| Field | Type | Description |
| --- | --- | --- |
| type | `"OpenSensorTemplate"` | **REQUIRED** |
| template_version | string | **REQUIRED**. `0.2.` then the patch, such as `"0.2.0"` |
| id | string | **REQUIRED**. Firmware schema name, such as `cores3-telemetry-v7` |
| title | string | Board and sensor names |
| keywords | \[string] | Search terms, copied to the Collection |
| instruments | \[string] | **REQUIRED**. Procedures, copied to the Collection |
| opensensor:sample_interval_s | number | **REQUIRED**. Seconds between samples |
| opensensor:primary | string | The main metric column, see [Display hints](#display-hints) |
| opensensor:scales | Map\<string, Scale> | Scales the template's columns point at |
| item_assets | object | **REQUIRED**. `data` with columns as in a Collection, display hints included |
| links | \[Link] | **REQUIRED**. `describedby` to the firmware dictionary with `file:checksum` |
| firmware | object | **REQUIRED**. See below |

| Firmware field | Type | Description |
| --- | --- | --- |
| schema | string | **REQUIRED**. Firmware schema name |
| proto_min | integer | **REQUIRED**. Lowest sync protocol the board speaks |
| dict | string | **REQUIRED**. SHA-256 of `telemetry_fields.inc`, as the device sends it |
| live_keys | Map\<string, string> | **REQUIRED**. Column name to LIVE JSON key |
| unit_labels | Map\<string, string> | Column name to firmware unit label, where it differs from `unit` |
| setup | \[Step] | Ordered setup wizard steps, 31 at most, see [Setup manifest](#setup-manifest) |
| settings | \[Section] | Ordered Device settings sections |
| config_keys | Map\<string, Key> | The `SET_CONFIG` keys a step or section shows |

### Setup manifest

The board declares its own setup wizard and Device settings, as in firmware
[decision 0003](https://github.com/walkthru-earth/opensensor-space-firmware/blob/85a0e77c9b3a70ec407e872346af867cd7d66f2e/docs/shared/decisions/0003-metadata-driven-apps.md).
The firmware generator, `tools/plugin_contract.py`, copies `setup`, `settings` and `config_keys` from the board `board.json`
into the `firmware` block, each one the board declares, as added in
[opensensor-space-firmware#187](https://github.com/walkthru-earth/opensensor-space-firmware/pull/187).
The templates in this repository predate it and carry none of the three.
They are hashed with the template, so a change moves `desc` and never moves `dict`.
Setup is local. It lives in the template and on the device, never in a Collection or an Item.

| Step field | Type | Description |
| --- | --- | --- |
| id | string | **REQUIRED**. Lower case letters, digits and `_`. An app catalog step or the board's own id |
| req | boolean | True when setup cannot finish without the step. Default false |
| label | string | **REQUIRED** on a board's own id. Plain title in the default language, the wizard page or Device settings card title |
| label_i18n | Map\<string, string> | Language code to title, the same shape as `opensensor:title_i18n` |
| keys | \[string] | The `config_keys` a board's own step shows, each declared in `config_keys`. Never on a catalog id |

A Section is a Step without `req`. Ids are unique within `setup` and within `settings`.
The app catalog differs by place.
Setup step ids are `name`, `location`, `mobility`, `site`, `wifi`, `pairing` and `lan`.
Settings section ids are `location`, `site`, `wifi`, `pairing`, `lan`, `bonds` and `sensor`, the sensor identity card in Device settings.
`name` and `mobility` are setup only, and a settings section MUST NOT use them.
`bonds` and `sensor` are settings only, and a setup step MUST NOT use them.
A catalog step or section reuses the app's own screen. It MAY omit `label` and MUST NOT list `keys`.
A board's own step or section MUST carry `label`, and SHOULD carry `label_i18n` for each language it supports.
`find`, `pair`, `permission` and `done` stay app owned and never appear.
An id outside its catalog is a generic form drawn from its `keys`. Without keys the app skips it,
so a required one MUST list at least one key, or setup would stay pending.
The device stores which steps are done in `GET_CONFIG` page 1 `thing.setup_ack`, one bit per `setup` entry in order.
Beside it `thing.setup_v` names the step list those bits refer to, and a `setup_v` the app does not expect reads as no step done.
`setup_v` is the first four bytes of SHA-256 over the ordered `setup` ids joined by `\n` in UTF-8, read big-endian,
with the top bit cleared. A result of 0 becomes 1, so 0 and an absent value both name no list.
Only the ids count, so a step that changes only `req` or `keys` keeps its bit.
The empty list gives `0x63b0c442`, and the example below, `location`, `wifi` and `panel`, gives `0x36eb6253`.

| Key field | Type | Description |
| --- | --- | --- |
| type | string | **REQUIRED**. `boolean`, `integer`, `enum` or `text` |
| values | \[string \| number] or Range | `enum` needs the list of choices. `integer` needs a Range. `text` MAY have a Range of byte lengths, at most 64. `boolean` has none |
| applies | string | **REQUIRED**. `immediately`, `next sample`, `next boot` or `action`. Only a `boolean` is an `action` |
| page | integer | **REQUIRED**. The `GET_CONFIG` page that reads the key back |
| label | string | **REQUIRED**. Plain label in the default language |
| label_i18n | Map\<string, string> | Language code to label, the same shape as `opensensor:title_i18n` |

A Range is `{"min", "max"}`, two integers with `min` at most `max`.
A key name has two or more dot separated parts of lower case letters, digits and `_`, at most 48 characters, such as `panel.theme`.
Keys under `ble.`, `wifi.`, `lan.`, `ntp.`, `location.`, `thing.`, `owner.` and `sensor.` belong to the app and are refused.
So a template can never declare the PIN, the Wi-Fi password or the LAN token.
A key holds a name and a type, never a current or default value.
The app keeps its own safety floors, such as confirming every `action` and requiring a location for a fixed Thing, whatever the manifest says.

```json
"firmware": {
  "setup": [
    {"id": "location", "req": true},
    {"id": "wifi"},
    {"id": "panel", "label": "Display", "label_i18n": {"ar": "الشاشة"}, "keys": ["panel.theme"]}
  ],
  "settings": [{"id": "panel", "label": "Display", "keys": ["panel.theme", "panel.refresh_s"]}],
  "config_keys": {
    "panel.theme": {"type": "enum", "values": ["light", "dark"], "applies": "immediately", "page": 7, "label": "Theme"},
    "panel.refresh_s": {"type": "integer", "values": {"min": 60, "max": 3600}, "applies": "next sample", "page": 7, "label": "Refresh"}
  }
}
```

The key names above are a sketch. The firmware fixes the real names and the board settings page.
`npm run check-profile` checks a template with a full manifest and refuses a secret key, an undeclared step key, a value and a decimal type.
It also refuses a catalog id that lists keys, a board's own id with no `label` and a required one with no keys.

## Full example

The examples describe three real boards with the templates their firmware generates, copied byte for byte.
A fixed M5Stack CoreS3 in Accra, a moving Waveshare ESP32-S3 SIM7670G in Cairo,
and a fixed ELECROW CrowPanel e-paper with a Sensirion SEN63C in Accra, whose owner config sets display hints.
Each Thing uploads to another kind of store, Source Cooperative, Amazon S3 and Azure Blob Storage.
They share one root Catalog here to keep the example small. In a real store the host writes one root per bucket.

| File | Layer |
| --- | --- |
| [templates/m5stack-cores3/66a8ddb5….json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/templates/m5stack-cores3/66a8ddb5c75809db24018273705fbe1a53899818fcebce878d7846e235c80fa6.json) | CoreS3 template, `cores3-telemetry-v7`, 38 columns |
| [templates/waveshare-esp32-s3-sim7670g/af5cb12e….json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/templates/waveshare-esp32-s3-sim7670g/af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c.json) | Waveshare template, `waveshare-sim7670g-telemetry-v8`, 50 columns, three particle sensors |
| [templates/elecrow-crowpanel-epaper-42/4d346d34….json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/templates/elecrow-crowpanel-epaper-42/4d346d345f8035bdf6e51f88e28e182223ef916e125bb33f7febc8e03907ed12.json) | CrowPanel template, `crowpanel-epaper-telemetry-v2`, 16 columns |
| [templates/waveshare-esp32-s3-epaper-397/158c62c6….json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/templates/waveshare-esp32-s3-epaper-397/158c62c61074d1d1cd48622792f693b94f24255b8c3ae8d52e5ac0f9ad923c63.json) | Waveshare ePaper-3.97 template, `waveshare-epaper-397-telemetry-v2`, 16 columns, with no example Thing |
| [examples/catalog.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/catalog.json), [README.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/README.md), [AGENTS.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/AGENTS.md) | Root Catalog of the catalog host with its README and agent guide |
| [examples/thing=3f2b9c1e…/README.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/README.md) | README of the fixed Thing on Source Cooperative, a mirror hosted by Source Cooperative |
| [examples/thing=3f2b9c1e…/AGENTS.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/AGENTS.md) | Its guide for AI agents |
| [examples/thing=3f2b9c1e…/year=2026/month=10/catalog.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/year=2026/month=10/catalog.json) | Month Catalog that links its File Items |
| [examples/thing=7c1e4b9a…/README.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46/README.md) | README of the moving Thing in the owner's own Amazon S3 bucket, official |
| [examples/thing=b4d9e2a7…/README.md](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=b4d9e2a7-5c31-4f08-9e6a-1a7c3f2d8e54/README.md) | README of the CrowPanel Thing in Azure Blob Storage, a mirror hosted by a community network |
| [examples/thing=3f2b9c1e…/collection.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/collection.json) | Fixed Thing Collection |
| [examples/thing=3f2b9c1e…/…/data_1300.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/year=2026/month=10/day=24/data_1300.json) | Fixed File Item, one 900 s window |
| [examples/thing=7c1e4b9a…/collection.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46/collection.json) | Moving Thing Collection |
| [examples/thing=7c1e4b9a…/…/data_0815.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46/year=2026/month=10/day=24/data_0815.json) | Moving File Item, three cells, earliest row 08:17:20 in the 08:15 window |
| [examples/thing=b4d9e2a7…/collection.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=b4d9e2a7-5c31-4f08-9e6a-1a7c3f2d8e54/collection.json) | Fixed CrowPanel Collection with display hints and a main metric |
| [examples/thing=b4d9e2a7…/…/data_0900.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/examples/thing=b4d9e2a7-5c31-4f08-9e6a-1a7c3f2d8e54/year=2026/month=11/day=14/data_0900.json) | CrowPanel File Item, the first rows still warming up |
| [footers/m5stack-cores3.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/m5stack-cores3.json) | CoreS3 footer of the fixed Item's file |
| [footers/waveshare-esp32-s3-sim7670g.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/waveshare-esp32-s3-sim7670g.json) | Waveshare footer of the moving Item's file |
| [footers/elecrow-crowpanel-epaper-42.json](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers/elecrow-crowpanel-epaper-42.json) | CrowPanel footer of its Item's file |
| [footers/](https://github.com/walkthru-earth/stac-opensensor/tree/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/footers) `*.geo.json` | GeoParquet `geo` keys of the same files |
| [registry/](https://github.com/walkthru-earth/stac-opensensor/tree/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/registry) | Property and scale registries every template is checked against |
| [fixtures/](https://github.com/walkthru-earth/stac-opensensor/tree/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/fixtures) | The rows of each example file, each Thing's owner config with its upload target and the host config, the input of the rebuild |

`npm run check-profile` validates all of them.
It rebuilds each Item and Collection with [scripts/canonical.mjs](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/scripts/canonical.mjs) and compares them with the examples.
It checks the file name, HHMM and partition against the rotation window, the cells and the location columns of the rows,
the Catalog child links, each footer and `geo` key against its template, Collection and rows,
every template column against the property registry,
that every Portolan file is what the board or the host writes, as in [Validation](#validation),
and that broken documents fail, such as a resolution 7 cell, an absolute `href`, a closed temporal interval or a footer of another template.
