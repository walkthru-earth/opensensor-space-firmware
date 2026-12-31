# Optional STAC File Item, Thing Collection and Collection Markdown builders

`src/os_stac_item.*` builds the STAC File Item a board writes as `<file>.json`
next to each finalized dated Parquet file (#142). It follows the canonical form
of stac-opensensor commit `770f0886eb8c72a7b3a3abd609f17c245ea10ec0`
(`PROFILE.md` "Canonical File Item" and `scripts/canonical.mjs` `buildItem`).
The extension and profile URLs name `/v0.2.0/` (stac-opensensor OD-2026-12-28-4).
The HHMM of the file name must be the start of the 15 minute window that holds
the earliest row. The Item id is `YYYY-MM-DD_data_HHMM[_NN]`, and the name holds
only the time, so the Item carries `opensensor:boot_id`,
`opensensor:sequence_range` and `opensensor:file_counter`. A file without a boot
id or with a row that has no sequence gets no Item.

- The `parent` link is `../catalog.json`, the month Catalog a catalog host
  writes in the bucket. The data asset has a `title` and a `description`.
  The card and the phone archive hold no month Catalog, so there `parent`
  dangles. The app must never resolve `parent` locally and reads sidecars by
  path.
- Board neutral. It touches no storage, NVS, radio or board pins. A board opts
  in through `oslogger::Config::stac_columns`, a table built at compile time by
  `stat_columns()` from its FIELD and SEM tables. No board name appears here.
- The logger owns every file operation. It feeds rows through `Accumulator`,
  calls `ItemBuilder::prepare()` and then streams `ItemBuilder::write()` into a
  `json::Sink`. Never open, rename or delete a file from this component.
- Item geometry is the union of the resolution 8 cells of the file, traced by
  `location::cells_to_multipolygon()`. It allocates in PSRAM only, so call
  `prepare()` only at finalize in the storage worker.
- Cells in the Item come from the rows, which already hold `published_cell()`
  output (#139). Never index or coarsen a cell here.
- Numbers print through `json::format_real()` in `firmware/common/src/json_writer.h`.
  It places the shortest round trip digits of `std::to_chars` the way ECMAScript
  `Number::toString` does, so the text matches `JSON.stringify`. `round2()` and the
  sums must round each step as JavaScript does, so CMake builds this component
  with `-ffp-contract=off`.
- `pixi run stac-item-test` proves the output equal to the pinned script on the
  copied fixtures in `tools/fixtures/stac/`, and valid against the pinned
  `profile.json` and extension `schema.json`. A new profile commit means copying
  the fixtures again and regenerating `cases.json`, never editing them here.
  The copies come from stac-opensensor commit
  `770f0886eb8c72a7b3a3abd609f17c245ea10ec0`. Move them with
  `contract-copies-update`, see `tools/AGENTS.md`. The values of the 88
  column Waveshare fixture are synthetic, not measurements (#292). When a
  board gains a statistics column, the gate fails until the fixture rows hold it. stac-opensensor
  copies its templates from this repository, so the firmware change goes
  first. Until stac-opensensor has the column, add synthetic rows in a
  temporary file of ours, as `waveshare_added_rows.json` did at `e98a247b`,
  and remove that file when the published fixture arrives.
- The same gate pins the device only sidecar lines of `os_logger.cpp` with
  source checks and listed mutants. These are the SHA-256 feed from the CRC
  read, the digest finish after the Parquet rename, the `O_EXCL` partial and
  the check that never replaces a `.json`. Editing those lines means editing
  the patterns in `tools/test_stac_item.py` in the same change.

## Thing Collection builder (#145)

`src/os_stac_collection.*` builds the Thing Collection of one Thing, the
canonical form of `scripts/canonical.mjs` `buildCollection`, `latestFile` and
`compareFiles` at the same stac-opensensor commit. The storage worker calls
it for the uploader (#144) in `logger/src/os_logger_upload_render.cpp`, with
the NVS extent record `osup/ext` as one `FileSummary`, so the start, the end
and the box are the union of every uploaded File Item and of the Items of `taken`
files, which were only read. Its mobility is that of the latest uploaded file,
`Planner::latest_mobility()`, and the present setting only when that is not known.

- Pure and board neutral, like the Item builder. `write_collection()` takes a
  `CollectionInputs` of views (the board template JSON, the template href and
  SHA-256 of the latest file footer, one `FileSummary` per uploaded file and
  the owner fields) and streams the document into a `json::Sink`. It opens,
  renames and deletes nothing.
- `check_collection()` runs every check `write_collection()` runs, so no byte
  reaches the sink for a refused input. Errors are the `CollectionError` enum,
  one value per reason, with `collection_error_name()` for logs.
- `latest_file()` picks the later window start, then the later end, then the
  greater name in unsigned byte order. Instants are int64 microseconds and
  compare as integers. An equal later entry never replaces an earlier one.
- The extent is the union box of every file and the open interval from the
  earliest start. `updated` is the latest file end (portolan.mjs
  `latestEnd`), and a file that ends before it starts is `BadFile`. One
  `child` link per UTC year, from the start year through the `updated` year,
  points at `./year=YYYY/catalog.json`, the year Catalog the host writes.
  Columns keep template order. An owner hint replaces the
  template member in place, and a hint the template lacks goes after the
  template members in owner order. Scales are those of the template with the
  owner value preferred, then the owner only ones, kept only when a column
  names one.
- Providers are written with the one host last (`providersOf`). The host
  needs an http or https `url` or an `email`. The Collection is a mirror
  when no producer has the host name, compared after a JavaScript `trim()`
  and an ASCII case fold. A mirror gets a `via` link to `Owner.source_url`,
  which must be `https://` with a host, or the input is `NoSourceUrl`. A
  Collection that is no mirror never gets a `via` link. Names past ASCII
  compare as bytes, where `toLowerCase()` would fold them, so such a pair is
  a mirror here and asks for a `source_url` the script would not need.
  The trim and the name rule are `firmware/common/src/os_js_text.h`
  (`js::same_provider_name`), which the upload gate and `up.commit` call
  too, so page 11 and the `via` link never disagree (#287). Keep the rule
  there and never copy it.
- A blank owner title or description, empty or only the spaces JavaScript
  `trim()` drops, falls back to the template title and to the sentence of
  `descriptionOf`. An owner title or description with a control byte is
  `BadOwner`, as profile.json refuses one. The template title must be plain
  text of at most 256 bytes and the sample interval a number JavaScript
  prints the same way, so the fallback quotes them as the script does.
- The builder is stricter than `buildCollection` where the profile would fail
  later. It refuses a hint key outside the seven check-profile hints, a hint
  for no column, a column scale nobody defines, a primary that is not a
  column, a provider list without a producer or with no host or two, an
  unknown provider role, a storage scheme that breaks the checks.mjs
  `portolanErrors` rules (`BadStorage`) and a prefix that is empty, over 384
  bytes, not printable ASCII or has a slash at either end.
- The prefix (since dbcc4a41, the same at 770f0886). The script reads `owner.target`, builds the glob
  and the storage scheme with `targetOf`, and ignores the old `owner.prefix`.
  The builder never reads a target. The upload component gives its results,
  `Owner.glob_scheme` (s3, gs or az, empty means s3), `Owner.prefix` (the
  bucket or container and key prefix before `/thing=<id>/`, from
  `glob_location`, #261) and `Owner.storage` (the `storage:schemes` `upload`
  entry, empty type for none, as for gs). A source.coop target puts the
  account as the bucket and the product before the owner prefix. The Storage
  extension is listed exactly when `Owner.storage` has a type, and the
  Portolan extension is always listed. `upload::storage_fields()` fills
  `Owner.storage`, and `tools/test_upload.cpp` checks it and
  `glob_location` against the `targetOf` values of the 770f0886 cases for
  aws, generic with and without region, sourcecoop, azure_sas and gcs.
- Input JSON (the template, contacts, hint and scale values) is read by a
  bounded scanner, at most 24 levels deep and with no escaped key, and copied
  token by token, so the output is compact whatever the input spacing. An
  object that names one key twice is refused, so no key is copied twice.
- One firmware rule differs from `buildCollection` on purpose. Owner config
  keeps an unset text as an empty one (an absent NVS key reads back empty),
  so the builder cannot tell an empty owner primary from an absent one. An
  empty primary falls back to the template primary, where the script omits
  it.
- A provider with no roles is written without `roles`, as the script passes
  providers through.
- The builder does not check that a scale with a registry id equals the
  registry entry (PROFILE line 257). It has no registry. The device passes
  no owner scales, so no registry id reaches it.
- Names compare as UTF-8 bytes (PROFILE line 177), while `compareFiles` uses
  JS `<` on UTF-16 code units. The two orders differ only for names that mix
  characters in U+E000 to U+FFFF with characters past U+FFFF. Item names are
  ASCII, so they never do.
- `pixi run stac-collection-test` proves the output equal to the pinned
  script on `tools/fixtures/stac/collection_cases.json`, valid against the
  pinned schemas and clean under the checks.mjs `hintErrors`, `columnErrors`
  and `portolanErrors` and the public column rules, and checks listed source
  mutants. The cases cover every upload target kind (s3 aws, s3 generic with
  and without a region and with a `{bucket}` endpoint, s3 gcs, sourcecoop and
  azure_sas), an owner that hosts, mirrors with a `source_url`, the owner
  configs the script refuses, and files over three UTC years.
  New cases come from `generate_collection_cases.mjs` run with the pinned
  `canonical.mjs`, never by editing the expected output.

## Collection README.md and AGENTS.md (#144)

`src/os_stac_markdown.*` renders the README.md and AGENTS.md a host puts next
to a Thing Collection, the text of `scripts/portolan.mjs`
`renderCollectionReadme` and `renderCollectionAgents` at commit `770f0886`,
byte for byte. The storage worker renders both from the Collection bytes
for the uploader (#144).

- `render_markdown(kind, collection, line, staging, sink, limit)` reads the
  Collection JSON text `write_collection()` made, so hints, fallbacks and
  provider order are already applied. It allocates nothing. A dry pass runs
  first, so an error sends no byte.
- `line` holds one paragraph before the 120 column wrap. Pass
  `kMarkdownLineBytes` (4096), which fits a description of about 2000 bytes
  that all escape. The fixture cases render up to 10,525 bytes of README and
  4,719 bytes of AGENTS.
- The wrap counts UTF-16 code units, as JavaScript `String.length` does, and
  never breaks inside a code span or a link, as `wrapLine` does.
- The renderer reads `src/os_stac_json_read.h`, the JSON reader it shares
  with the Collection builder. It refuses what portolan.mjs would print as
  `undefined` or another JS form. That covers a missing or mistyped member, a
  key named twice, an escaped string where it slices or compares text, and a
  number JavaScript would print another way.
- Every value and column name in a DuckDB query goes through `sql_text` or
  `sql_name`, as `sqlText` and `sqlName` do. A control character there is
  `BadCollection`, where the script throws. No board writes a value that needs
  more than the plain quotes.
- `NoAccess` is `accessOf` giving no store. The glob is not of the profile
  form, or no `storage:schemes` entry fits its bucket.
- One divergence. `accessOf` walks `storage:schemes` in `Object.values`
  order, which puts integer like keys first. The renderer walks them in text
  order. `write_collection()` writes one entry under `upload`, so the two
  agree for every Collection a board builds.
- `pixi run stac-markdown-test` proves the bytes equal to the pinned script
  on `tools/fixtures/stac/markdown_cases.json` for several staging sizes,
  checks the text against a port of `markdownErrors`, checks the error paths,
  and checks listed source mutants. New cases come from
  `generate_markdown_cases.mjs` run with the pinned `portolan.mjs`, never by
  editing the expected output.
