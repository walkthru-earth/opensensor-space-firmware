# Optional STAC File Item and Thing Collection builders

`src/os_stac_item.*` builds the STAC File Item a board writes as `<file>.json`
next to each finalized dated Parquet file (#142). It follows the canonical form
of stac-opensensor commit `dbcc4a41050c13460b0f7c129f6e66f6e74c52be`
(`PROFILE.md` "Canonical File Item" and `scripts/canonical.mjs` `buildItem`).
The extension and profile URLs stay `/v0.1.0/` (stac-opensensor OD-2026-12-17-2).
That `buildItem` adds two no Item rules. The rotation interval must be 600,
900, 1800 or 3600 seconds, and the HHMM of the file name must be the start of
the window that holds the earliest row.

- The `parent` link is `../catalog.json`, the month Catalog a catalog host
  writes in the bucket. The data asset has a `title` and a `description`.
  The card and the phone archive hold no month Catalog, so there `parent`
  dangles. The app must never resolve `parent` locally and reads sidecars by
  path. Sidecars written before this change keep `parent`
  `../../../collection.json` and no data `title` or `description`, and the
  firmware never rewrites them. The `parent` href is how the app tells the
  two Item shapes apart (PROFILE.md "File Item forms").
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
- The same gate pins the device only sidecar lines of `os_logger.cpp` with
  source checks and listed mutants. These are the SHA-256 feed from the CRC
  read, the digest finish after the Parquet rename, the `O_EXCL` partial and
  the check that never replaces a `.json`. Editing those lines means editing
  the patterns in `tools/test_stac_item.py` in the same change.

## Thing Collection builder (#145)

`src/os_stac_collection.*` builds the Thing Collection of one Thing, the
canonical form of `scripts/canonical.mjs` `buildCollection`, `latestFile` and
`compareFiles` at the same stac-opensensor commit. Nothing calls it yet.
Wiring it into the storage worker and the upload ledger waits on #144.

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
  earliest start. Columns keep template order. An owner hint replaces the
  template member in place, and a hint the template lacks goes after the
  template members in owner order. Scales are those of the template with the
  owner value preferred, then the owner only ones, kept only when a column
  names one.
- The builder is stricter than `buildCollection` where the profile would fail
  later. It refuses a hint key outside the seven check-profile hints, a hint
  for no column, a column scale nobody defines, a primary that is not a
  column, a provider list without a producer or a host, an unknown provider
  role and a prefix that is empty, over 384 bytes, not printable ASCII or has
  a slash at either end.
- `Owner.glob_scheme` sets the `partition:glob` scheme from the upload
  target, s3, gs or az, with empty as s3, the only form `buildCollection`
  writes. Anything else is `BadPrefix`. The upload component computes the
  scheme and the prefix with `glob_location` (#261). Every other Collection
  field stays as the pinned script writes it until stac-opensensor moves.
- Input JSON (the template, contacts, hint and scale values) is read by a
  bounded scanner, at most 24 levels deep and with no escaped key, and copied
  token by token, so the output is compact whatever the input spacing. An
  object that names one key twice is refused, so no key is copied twice.
- Two firmware rules differ from `buildCollection` on purpose. Owner config
  keeps an unset text as an empty one (an absent NVS key reads back empty),
  so the builder cannot tell an empty owner title or primary from an absent
  one. An empty title is left out, where the script writes `""`, so the
  template title fallback of PROFILE "Thing name" stays visible. An empty
  primary falls back to the template primary, where the script omits it.
- A provider with no roles is written without `roles`, as the script passes
  providers through.
- The builder does not check that a scale with a registry id equals the
  registry entry (PROFILE line 257). It has no registry. The wiring PR must
  ship the registry or refuse registry ids from owner config.
- Names compare as UTF-8 bytes (PROFILE line 177), while `compareFiles` uses
  JS `<` on UTF-16 code units. The two orders differ only for names that mix
  characters in U+E000 to U+FFFF with characters past U+FFFF. Item names are
  ASCII, so they never do.
- `pixi run stac-collection-test` proves the output equal to the pinned
  script on `tools/fixtures/stac/collection_cases.json`, valid against the
  pinned schemas and clean under the check-profile `hintErrors`,
  `columnErrors` and public column rules, and checks listed source mutants.
  New cases come from `generate_collection_cases.mjs` run with the pinned
  `canonical.mjs`, never by editing the expected output.
