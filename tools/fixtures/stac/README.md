# STAC File Item and Thing Collection fixtures

These files feed `pixi run stac-item-test` (#142) and
`pixi run stac-collection-test` (#145). The first test proves the board
STAC File Item builder in `firmware/common/stac` equal to the stac-opensensor
reference script, under that script's own `differences` rules. It also
validates every Item the board builds against the pinned `profile.json` and
extension `schema.json` in `tools/stac_opensensor/v0.1.0`. The second proves
the Thing Collection builder equal to `buildCollection` and `latestFile` of
the same script, valid against the same schemas, and clean under the
`hintErrors`, `columnErrors` and `portolanErrors` rules of `scripts/checks.mjs`.

## Source

Every file in `examples/`, `fixtures/`, `footers/`, `json-schema/`, `registry/` and `templates/` is a byte
copy from [walkthru-earth/stac-opensensor](https://github.com/walkthru-earth/stac-opensensor)
at commit `dbcc4a41050c13460b0f7c129f6e66f6e74c52be`, at the same path.
`json-schema/profile.json` is the profile schema of that commit, used only by the
STAC tests. The board template and footer gates keep `tools/stac_opensensor/v0.1.0`.
Those files are CC-BY-4.0, Copyright (c) 2025-2026 Walkthru.Earth, the license of
that repository. Never edit them here. Copy them again from a new pinned commit.

`generate_cases.mjs` and the `cases.json` it writes belong to this repository,
also CC-BY-4.0 with Walkthru.Earth attribution. `cases.json` holds extra cases
built from the fixture files with a few edits, each with the result that
`scripts/canonical.mjs` `buildItem` gives for it. It also holds round2, rfc3339
and Item id results from the same script. Node is not part of the pixi
environment, so the results are generated once and checked in.

`generate_collection_cases.mjs` and the `collection_cases.json` it writes
also belong to this repository under the same license. Each Collection case
is one vendored Thing (`fixtures/thing=<id>/owner.json` and its board
template) with a few edits to the owner config, the uploaded files or the
template, the `targetOf` result a board gets from its upload component, and
the Collection that `buildCollection` gives for it. The three unedited cases
also match `examples/thing=<id>/collection.json`. The `refused` list holds
owner configs `buildCollection` refuses, each with the firmware error. The
file also holds `latestFile` results for file lists alone.

## Regenerate

Use a stac-opensensor checkout at the pinned commit, with `npm ci` run so that
h3-js 4.5.0 sits next to the script. From the repository root run this.

```sh
node tools/fixtures/stac/generate_cases.mjs \
  <stac-opensensor>/scripts/canonical.mjs tools/fixtures/stac \
  > tools/fixtures/stac/cases.json
node tools/fixtures/stac/generate_collection_cases.mjs \
  <stac-opensensor>/scripts/canonical.mjs tools/fixtures/stac \
  > tools/fixtures/stac/collection_cases.json
```

Both scripts refuse any `canonical.mjs` other than the dbcc4a41 bytes. `generate_cases.mjs`
also refuses any h3-js other than 4.5.0. The output is the same bytes on every run.

## Manifest

`SHA256SUMS` lists the SHA-256 of every file here but this README and the
manifest itself. The test fails when a file changes, goes missing or is added
without a line. After a deliberate change, rewrite it from this folder.

```sh
find . -type f ! -name SHA256SUMS ! -name README.md | sed 's|^\./||' \
  | LC_ALL=C sort | xargs shasum -a 256 > SHA256SUMS
```
