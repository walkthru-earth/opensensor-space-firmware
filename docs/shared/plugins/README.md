# Sensor plugins

| Item | Value |
| --- | --- |
| Title | OpenSensor plugin contract |
| Identifier | `https://walkthru-earth.github.io/opensensor-space-firmware/plugins/v0.1.0/module.json` |
| Follows | [stac-opensensor](https://github.com/walkthru-earth/stac-opensensor) v0.1.0, vendored in [`tools/stac_opensensor/v0.1.0/`](../../../tools/stac_opensensor/v0.1.0/) |
| Maturity | Pilot. Steps 1 to 5 and 7 of section 11 landed and both boards pass the byte gate |
| Tracking | [#17](https://github.com/walkthru-earth/opensensor-space-firmware/issues/17), [#111](https://github.com/walkthru-earth/opensensor-space-firmware/issues/111) |

The firmware can already log any numeric reading. The logger, writer, sync
and location code know nothing about air quality. What ties a Thing to air
today is that each board writes its sensors by hand into its own contract
files. This proposal puts one declarative, versioned contract in front of
those files, in the layout stac-opensensor uses. Small manifests declare each
sensor module and each board. Versioned JSON Schemas validate them. A host
gate then generates or byte-checks the files the firmware compiles.

Nothing here changes a wire or file format. The hashed `telemetry_fields.inc`
bytes, `dict`, `desc`, append-only `field_id` and the NVS rules stay exactly
as they are. Names use the neutral `os_` spelling from Phase 2 of #111.

## What landed

Steps 1 to 7 of section 11 are in. Steps 5 and 6 move the Waveshare and
CoreS3 collects into sensor modules. Their image code changes, and `dict`,
`desc` and every row stay the same. Step 7 is host only. It writes the
files of a new board once and never touches an existing one.

| Part | Path |
| --- | --- |
| Schemas, v0.1.0 | [`v0.1.0/module.json`](v0.1.0/module.json), [`v0.1.0/board.json`](v0.1.0/board.json), [`v0.1.0/lock.json`](v0.1.0/lock.json) |
| Examples | [`examples/bme280.module.json`](examples/bme280.module.json), [`examples/weather.board.json`](examples/weather.board.json) |
| Logger segments | [`firmware/common/logger/system.module.json`](../../../firmware/common/logger/system.module.json) |
| Shared sensor modules | `firmware/common/sensors/modules/<id>/module.json` for `pmsa003`, `pms5003t`, `ltr553`, `sht20`, `max17048`, `battery_health`, `sen63c` and `sps30`. `sen63c` has a `numbers` segment after `core`. `sps30` has its driver in embedded-sensor-codecs (`sps30.h`, 1.2.0 and later) and is on the Waveshare V2, with both `sen63c` segments (#292) |
| Segment overrides, 0.1.11 | A board renames or relabels a module column for itself, see [Segment overrides](#segment-overrides) (#292) |
| Board local modules | CoreS3 `bringup/modules/` (`m5_imu`, `axp2101`, `bm8563`, `ft6336`), Waveshare `logger/modules/waveshare` |
| Board manifests and locks | `board.json` and `shipped.lock` beside each board `telemetry_fields.inc` |
| Gate | [`tools/plugin_contract.py`](../../../tools/plugin_contract.py), `pixi run plugin-contract`, proved by mutation in `pixi run plugin-contract-test`, part of `pixi run gate` |
| Generated module headers, step 4 | `<id>_module.h` beside each module manifest but `system`, checked in, gated byte for byte, rewritten by `pixi run plugin-headers` |
| Module glue, step 4 | [`firmware/common/logger/src/os_sensor_module.h`](../../../firmware/common/logger/src/os_sensor_module.h), `ossensor::Module`, `init_error` and `consteval` `resolve` |
| Board write mode, step 7 | `pixi run plugin-new-board <board.json>`, which is `plugin_contract.py --write-board`. It writes the three `telemetry_*.inc` files and a first `shipped.lock` beside a new `board.json`, and refuses when any of them exists |
| Host test, step 4 | [`tools/test_sensor_module.py`](../../../tools/test_sensor_module.py), `pixi run sensor-module-test`, part of `pixi run gate` |
| Waveshare modules, step 5 | [`logger/sensor_modules.h`](../../../firmware/esp-idf-waveshare-sim7670g/logger/sensor_modules.h), the module table `main.cpp` loops over |
| Write helpers, step 5 | `ossensor::Writer`, the runtime `integer`, `counter` and `number` and `init_module` in `os_sensor_module.h`, section 10 |
| Row equality fixture, step 5 | [`tools/waveshare_collect_reference.h`](../../../tools/waveshare_collect_reference.h), the old collect, checked against the table in `pixi run waveshare-contract-test` |
| Changes | [CHANGELOG](CHANGELOG.md) |

Four details differ from the proposal text below, and the schemas win.

- `status` names the status column only. Its codes are that column's
  `classification:classes`, so the CLASS rows and the template have one
  source.
- A board may set `class_subsets`, a map from column to the class names it
  ships. Waveshare has no RTC, so its `clock_status` lists `none`, `host` and
  `network` from the logger's four.
- `battery_health` is a shared module under `firmware/common/sensors/modules/`,
  because the derivation lives in common code.
- Section 11 plans one PR per step. Steps 1 to 3 landed together in #121,
  since step 1 alone would gate examples only and step 2 alone could not
  prove its locks against manifests.

## 1. Where the firmware stands

| Already neutral | Where |
| --- | --- |
| FIELD X-macro dictionary, one row of name, type, procedure, unit, validity, LIVE key and decimals | Board `telemetry_fields.inc`, expanded in [CoreS3 `telemetry_contract.h`](../../../firmware/esp-idf-cores3/bringup/telemetry_contract.h) lines 68 to 73 and 122 to 134 |
| `oslogger::Config` and `Hooks`, with one `collect(Row&, now, scheduled, context)` callback | [`os_logger.h`](../../../firmware/common/logger/src/os_logger.h) lines 35 to 119 |
| `ossync::ServiceConfig`, board sdkconfig defaults, bus agnostic drivers | `Config::sync`, each board app, [`firmware/common/sensors/`](../../../firmware/common/sensors/) |
| A non air table already writes valid files | Soil fixture in [`test_footer.cpp`](../../../firmware/common/logger/tests/test_footer.cpp) lines 410 to 530 |

| Still leaks | Where and effect |
| --- | --- |
| No circular mean, no counter delta | `enum class Aggregate` in [`column_semantics.h`](../../../firmware/common/src/column_semantics.h) lines 34 to 41 mirrors the stac-opensensor enum. Both `telemetry_semantics.inc` files say at lines 78 to 80 that counters use `point` for this reason (#83, bridge open question 17) |
| Hand written collect | None left. Waveshare moved to modules in step 5 and CoreS3 in step 6. The CrowPanel and ePaper-3.97 boards started on module tables |
| Rows copied by hand | The FIELD system head (10 rows), runtime (12), clock close (2), clock anchor (2) and location (4) segments are byte identical on both boards. Of 52 shared SEM names, 30 rows are identical and the other 22 differ only in what the sensor owns (vendor, model, range, `valid_when`) |
| Same name, different sensor | `ambient_temperature_c` is `sht20_unresolved` with 2 decimals on CoreS3 and `pms5003t` with 1 decimal on Waveshare, so a module must own its whole row |
| One sensor identity slot | `sensor_vendor`, `sensor_model`, `sensor_serial` in [`device_config.h`](../../../firmware/common/runtime/src/device_config.h) lines 53 to 56. NVS keys must not change, so per module identity means new keys beside them |
| Retired `aq_` names | No tracked path keeps one. The CMake helpers are `os_` since #115, the build variables and manifests since #118, the board components since #122, the logger sources since #123 and the location, power, console and sensor files since #124 |

## 2. One contract, laid out like stac-opensensor

| Piece | Proposed path | Role |
| --- | --- | --- |
| Spec README with field tables | `docs/shared/plugins/README.md` | What each manifest field means |
| Module schema | `docs/shared/plugins/v0.1.0/module.json` | Validates one Sensor Module Manifest |
| Board schema | `docs/shared/plugins/v0.1.0/board.json` | Validates one Board Manifest |
| Examples | `docs/shared/plugins/examples/` | One module and one board, checked by the gate |
| Changelog | `docs/shared/plugins/CHANGELOG.md` | Keep a Changelog, semver |
| Module manifests | `firmware/common/sensors/modules/<id>/module.json`, board local ones under the board app | One per sensor model |
| Board manifests | `firmware/esp-idf-<board>/<variant>/board.json` | One per board variant |
| Gate | `tools/plugin_contract.py`, `pixi run plugin-contract-test`, added to `pixi run gate` | Validate, then generate or byte-check |

The schemas resolve offline. Like `board_template.validator()`, the gate loads
the vendored stac-opensensor schemas into a `referencing` registry, so a
`$ref` to a stac-opensensor `$id` never touches the network.

## 3. Sensor Module Manifest

| Field | Type | Description |
| --- | --- | --- |
| type | `"OpenSensorModule"` | **REQUIRED** |
| module_version | `"0.1.0"` | **REQUIRED**. Plugin schema version |
| stac_opensensor | `"0.1.0"` | **REQUIRED**. stac-opensensor version whose vocabulary the columns use |
| id | string | **REQUIRED**. Module id, `^[a-z][a-z0-9_]{0,31}$` |
| procedure | string | **REQUIRED**. `$ref` to stac-opensensor `opensensor:procedure`. Default FIELD procedure for every column of the module |
| vendor, model | string | Default SEM `sensor_vendor` and `sensor_model`, copied to every SEM row of the module. Absent means `""`, as on the system rows |
| buses | \[string] | **REQUIRED**. `i2c`, `spi`, `uart`, `adc`, `pcnt`, `gpio` or `onewire` |
| requires | object | Capabilities the board must grant, such as `i2c_address`, `pcnt_units`, `adc_channels`, `uart_baud` |
| settle_s | number | `$ref` to `opensensor:settle_s`. Warm-up for the whole sensor |
| init_errors | \[string] | Ordered names of the module's `InitError` values |
| status | object | `{"column": <name>}`. The status column of the module. Its codes are that column's `classification:classes` |
| segments | Map\<string, \[Column]> | **REQUIRED**. Named, ordered column lists, such as `core` and `received` |

A Column object is a stac-opensensor column plus a `firmware` member.

| Column field | Source | Maps to |
| --- | --- | --- |
| name, unit (UCUM, plain ASCII such as `ug/m3` or `m3/m3`, never a superscript), roles, `cf:standard_name`, `classification:classes` | Table and classification vocabularies | Template column, SEM `ucum`, `role` and `cf_standard_name`, CLASS rows |
| `opensensor:property`, `opensensor:aggregate`, `opensensor:plausible_range`, `opensensor:valid_when`, `opensensor:settle_s` | `$ref` to stac-opensensor `schema.json#/definitions/column` | SEM `property`, `aggregate`, `plausible_min`, `plausible_max`, `valid_when`, `settle_s` |
| `opensensor:procedure`, optional | Same `$ref` | FIELD `procedure` when it differs from the module default |
| `opensensor:derived`, optional | Same `$ref` | The board `kDerived` entry for a `modelResult` column, such as Waveshare `pm25_batch_candidate_ug_m3` in `telemetry_contract.h` line 437 |
| `firmware.type`, `firmware.unit`, `firmware.validity`, `firmware.live_key`, `firmware.decimals` | Plugin schema. `live_key` uses the stac-opensensor template `live_keys` pattern | FIELD `physical_type`, `unit`, `validity`, `live_key`, `decimals` |
| `firmware.vendor`, `firmware.model`, optional | Plugin schema | SEM `sensor_vendor` and `sensor_model` when they differ from the module default. `""` clears them |

The module procedure is a default. A column overrides it with its own
`opensensor:procedure`, because today's segments mix procedures. Examples are
`system.head` (`logger`, `identity`, `clock`), `system.location` (`h3_grid`,
`h3_grid_center`) and CoreS3 rows 37 to 39 (`m5_imu_aux` inside `m5_imu`).
The template already carries a procedure per column, and
`tools/board_template.py` line 151 checks it per column against FIELD, so the
mapping stays one to one.

`opensensor:field_id` is forbidden in a manifest column, because the board
position sets the id. So a manifest column maps one to one onto a template
`table:columns` entry, and the board template stays the place where the
profile role rules are checked.

Display hints live in the template ([decision 0003](../decisions/0003-metadata-driven-apps.md),
owner decision 2026-11-17, built in plugin contract 0.1.7). A manifest column
may author `title` with `opensensor:title_i18n`, `description` with
`opensensor:description_i18n`, `opensensor:decimals`, `opensensor:group`, a
default `opensensor:scale` and `classification:bitfields`, names as in
stac-opensensor [#16](https://github.com/walkthru-earth/stac-opensensor/pull/16)
and [#18](https://github.com/walkthru-earth/stac-opensensor/pull/18). A class
may author `title`, `description` and `color_hint`. `title` and `description`
stay plain strings in the default language, and the i18n maps are keyed by
BCP 47 tag. `opensensor:group` is one of `particulate`, `gas`, `climate`,
`light`, `motion`, `location`, `power`, `time` or `device`. A bitfield is
allowed only on a `bitmask` column, its bits never overlap and stay inside
the column width. A shipped board labels every column with `title` and an
Arabic `opensensor:title_i18n`, and names a `primary` column. The plugin
contract test fails a board without them. The example board and module carry
them too.

The generator copies the hints into the template column after `name`
(`title`, `opensensor:title_i18n`, `description`,
`opensensor:description_i18n`) and at its end (`opensensor:decimals`,
`opensensor:group`, `opensensor:scale`, `classification:bitfields`). Every
column carries `opensensor:decimals`. It is the authored value, else
`firmware.decimals` from the module, so the template never leaves it to the
registry. Each named scale is copied from the vendored registry
`tools/stac_opensensor/registry/scales.json` into the template
`opensensor:scales`, and its unit must equal the column unit. Today the
seeded hints are the registry labels as titles, the registry groups, the WHO
scales on the PM2.5 and PM10 columns, class titles on `pms_status` and
`sen6x_status` and the bitfields of `sen6x_device_status`, `imu_fresh_mask`
and `gauge_status_flags`.

The app resolves a label from the column i18n for its language, then the
column `title` (owner config over template), then the registry label, then
the column name with `_` read as spaces. Decimals come from the column, then
the registry, then 0 for an integer column and 2 otherwise. A scale comes
from the column, then the registry, then none. The primary metric comes from
the Collection, then the template, then the first `physicalMeasurement`
column with a scale, then the first `physicalMeasurement` column. The
decision record has the same order. Adding a hint moves `desc` on every
board using that segment and never moves `dict`.

The schema reuses rather than redefines.

```json
{
  "$schema": "http://json-schema.org/draft-07/schema#",
  "$id": "https://walkthru-earth.github.io/opensensor-space-firmware/plugins/v0.1.0/module.json#",
  "title": "OpenSensor Sensor Module Manifest",
  "type": "object",
  "required": ["type", "module_version", "stac_opensensor", "id", "procedure", "buses", "segments"],
  "properties": {
    "type": {"const": "OpenSensorModule"},
    "module_version": {"const": "0.1.0"},
    "stac_opensensor": {"const": "0.1.0"},
    "procedure": {"$ref": "https://walkthru-earth.github.io/stac-opensensor/v0.1.0/schema.json#/definitions/column/properties/opensensor:procedure"},
    "settle_s": {"$ref": "https://walkthru-earth.github.io/stac-opensensor/v0.1.0/schema.json#/definitions/column/properties/opensensor:settle_s"},
    "segments": {
      "type": "object",
      "additionalProperties": {"type": "array", "minItems": 1, "items": {"$ref": "#/definitions/column"}}
    }
  },
  "definitions": {
    "column": {
      "allOf": [
        {"$ref": "https://walkthru-earth.github.io/stac-opensensor/v0.1.0/schema.json#/definitions/column"},
        {"required": ["name", "roles", "opensensor:property", "opensensor:aggregate", "firmware"],
         "not": {"anyOf": [{"required": ["opensensor:field_id"]}, {"required": ["type"]}]},
         "properties": {"firmware": {"$ref": "#/definitions/firmware"}}}
      ]
    },
    "firmware": {
      "type": "object",
      "required": ["type", "unit", "validity", "live_key", "decimals"],
      "properties": {
        "type": {"enum": ["Int32", "Int64", "Float", "ByteArray"]},
        "unit": {"type": "string", "minLength": 1},
        "validity": {"type": "string", "pattern": "^[a-z_][a-z0-9_]*$"},
        "vendor": {"type": "string"},
        "model": {"type": "string"},
        "live_key": {"anyOf": [
          {"const": ""},
          {"$ref": "https://walkthru-earth.github.io/stac-opensensor/v0.1.0/template.json#/properties/firmware/properties/live_keys/additionalProperties"}
        ]},
        "decimals": {"type": "integer", "minimum": 0, "maximum": 9}
      },
      "additionalProperties": false
    }
  }
}
```

The excerpt leaves out `id`, `buses`, `requires`, `status` and the
`name` pattern. Those follow the tables above.

## 4. Board Manifest

| Field | Type | Description |
| --- | --- | --- |
| type | `"OpenSensorBoard"` | **REQUIRED** |
| board_version | `"0.1.0"` | **REQUIRED**. Plugin schema version |
| board | string | **REQUIRED**. Board slug, as in `docs/shared/templates/<board>/` |
| schema | string | **REQUIRED**. Firmware schema name, the template `id` |
| sample_interval_s | number | **REQUIRED**. Written to the template `opensensor:sample_interval_s`, must equal the `oslogger::Config` value |
| title, keywords | string, \[string] | Template title and keywords. CoreS3 and Waveshare keep "air quality" |
| local_modules | \[path] | Manifests that live in the board app, such as the CoreS3 M5 IMU, AXP2101, BM8563 and FT6336 and the Waveshare `pms_identity` segment |
| segments | \[\{module, segment, overrides\}] | **REQUIRED**. Ordered segment list. `module` is a module id or `system`. Each segment appears at most once. `overrides` is optional, see [Segment overrides](#segment-overrides) |
| class_subsets | Map\<string, \[string]> | Class names a board ships for a column, in the module's value order. Absent means all |
| tooling | object | Host tool facts read by `tools/boards.py` (#141). `alias`, `variants` with the `board.json` folder first, `backup_prefixes`, `flash_bytes`, `psram_mode`, `sdkconfig`, `components_required` and `components_forbidden`. Optional in the schema, required by the registry on every board app. Not hashed into `dict`, `desc` or `shipped.lock` |

Segments, not one block per module, because field ids are append only. A
module that grows later adds a new segment at the end. Both boards already
decompose this way.

| CoreS3 | Segment | Waveshare | Segment |
| --- | --- | --- | --- |
| 1 to 10 | `system.head` | 1 to 10 | `system.head` |
| 11 to 29 | `pmsa003.core` | 11 to 22 | `pms5003t.core` |
| 30 to 58 | `m5_imu`, `ltr553`, `axp2101`, `bm8563`, `ft6336` `.core` | 23 to 25 | `waveshare.pms_identity`, board local |
| 59 to 70 | `system.runtime` | 26 to 32 | `pms5003t.tail` |
| 71 to 72 | `sht20.core` | 33 to 35 | `max17048.core` |
| 73 to 74 | `system.clock_close` | 36 to 49 | `system.runtime`, `system.clock_close` |
| 75 | `pmsa003.received` | 50 | `pms5003t.received` |
| 76 to 77 | `system.clock_anchor` | 51 to 56 | `system.clock_anchor`, `system.location` |
| 78 to 81 | `system.location` | 57 to 62 | `max17048.v5`, `battery_health.core` |
| | | 63 to 76 | `sen63c.core` with two renames, `sen63c.numbers` |
| | | 77 to 88 | `sps30.core` |

The `system` segments belong to the logger, which fills those columns by name,
so their manifest lives at `firmware/common/logger/system.module.json`.
`waveshare.pms_identity` is not a sensor. It is a board local segment with
three procedures (`owner_provisioned_identity`,
`airgradient_20260408_count_candidate_v1`, `batch_candidate_gate`), declared
in the Waveshare app with per column procedures.

### Segment overrides

Built in plugin contract 0.1.11 for a co-location Thing (#292). Two
modules may define the same column name, such as `ambient_temperature_c`
in the PMS5003T `tail` and the SEN63C `core`. A board holds one column per
name, and shipped segments are append only, so neither module can rename
its column. The board renames it instead, for itself only.

`overrides` is an object on a segment entry, keyed by a module column name
of that segment. Each value may set only these four members.

| Member | Type | Effect |
| --- | --- | --- |
| name | string | The board column name, same pattern as a module column name, and a C++ identifier that is not reserved, see the rules below |
| live_key | string | The FIELD LIVE key, same pattern as `firmware.live_key`, `""` allowed |
| title | string | The template column title |
| opensensor:title_i18n | object | The template column titles by BCP 47 tag, it replaces the module map |

Unit, type, validity, decimals, procedure and semantics stay the module's.
A `system` segment takes no overrides. The logger finds system columns by
name, so a renamed one would stay null or stop logging. The schema and the
gate both refuse it.
The FIELD, SEM and CLASS rows, the lock and the template all use the board
values. Beyond that, the gate enforces seven rules, each proved by mutation in
`pixi run plugin-contract-test`.

- An override names a column of its own segment.
- A renamed column takes `live_key` `""` unless the override gives one, so
  a LIVE key never follows a rename on its own.
- A new name is unique on the board and is no column name of its own module,
  so two columns never swap names. A rename to the same name is refused.
- Every board column name, renamed or not, is an enumerator of the unscoped
  `enum Field` in `telemetry::contract`. The CrowPanel, ePaper-3.97 and
  SIM7670G `main.cpp` and the host contract tests pull that namespace in
  with a using-directive, and the CoreS3 `telemetry_logger.cpp` with
  `using namespace contract`. The schema pattern lets through names that
  break the build, so the gate refuses a C++ keyword such as `for`, a name
  with `__` and a reserved name. It also refuses a name of 64 letters, which
  the schema takes, because the firmware reader takes 63 (`kMaxNameLength`
  with its NUL). The message says where to shorten it, in the module or in the
  segment `overrides` of `board.json`. Reserved are
  - `field_count` and the functions every `telemetry_contract.h` declares
    or calls (`live_or_null`, `decimals_fit`, `logical_type`,
    `logical_for`, `prepare_columns`, `apply_clock`),
  - every lower case macro a board build defines, listed per board in
    `tools/fixtures/reserved_macros/<board>.txt`, such as `errno`,
    `math_errhandling`, `st_mtime` and `quad`,
  - every lower case name that the board's own C and C++ files beside
    `board.json`, or the host C++ in `tools/` that opens the namespace,
    declare as a function or call unqualified.

  The macro files come from the board builds. `pixi run
  plugin-reserved-macros write <app> <build>` runs each translation unit of
  the app folder again with its own compiler and flags plus `-dM -E`, so the
  list is what the board really sees (picolibc, libstdc++, ESP-IDF and the
  board's own defines), not a hand list. Every shipped board build runs the
  `check` mode and fails when its file is stale, and the gate fails when a
  board has no file. The union of all files applies
  to every board, a new one and the examples included. The code scan is by
  token, not a C++ parser. It fails closed when a `telemetry_contract.h`
  itself no longer names the listed functions or `field_count`. It does not
  find lower case variables, and host libc macros are not listed, so the
  board and host builds stay the last check for those.
- Every `opensensor:valid_when` and `opensensor:derived` reference to a
  renamed column from its own module, in any segment, is rewritten to the
  board name. A reference left on the module name fails.
- The LIVE fixture rule still holds, one key to one column across boards.
- A shipped board still carries `title` and an Arabic
  `opensensor:title_i18n` on every column, overridden or not.

```json
{"module": "pms5003t", "segment": "tail", "overrides": {
  "ambient_temperature_c": {"name": "pms5003t_temperature_c", "title": "PMS5003T air temperature",
                            "opensensor:title_i18n": {"ar": "درجة حرارة PMS5003T"}},
  "relative_humidity_percent": {"name": "pms5003t_humidity_percent"}}}
```

The generated module header keeps the module names, so module code still
writes by its own `Column`. `ossensor::resolve` without a rename list looks a
module name up in the board table by name only. A renamed column that
clashes, such as the SEN63C `ambient_temperature_c` next to the PMS5003T
one, would then silently resolve to the PMS5003T slot. So a board that
renames passes the codecs `Rename` list (`embedded_sensor_codecs/module.h`)
to the resolve overload that takes it, in its `sensor_modules.h`, and
asserts `slots_disjoint` over all its modules. The Waveshare V2 is the first
board to do so (#292). It renames the SEN63C climate to `sen6x_temperature_c`
and `sen6x_humidity_percent`, because the PMS5003T columns had shipped.
`pixi run sensor-module-test` resolves every board with the renames of its
`board.json`, refuses two modules on one slot and checks that the Waveshare
list equals `board.json`. A `name` or `live_key` override changes FIELD rows,
so on a segment a board already shipped the lock refuses it unless an owner
approved `baseline` lists that segment. Give the override when the board
first adds the segment. A `title` override moves only `desc`.

### Setup, settings and config keys

Built in plugin contract 0.1.7 for [decision 0003](../decisions/0003-metadata-driven-apps.md).
The generator copies `primary` to the template top level
`opensensor:primary` and `setup`, `settings` and `config_keys` into the
template `firmware` block, so they are hashed with the template. A change to
any of them moves `desc` and never moves `dict`. The device side, the
`thing.setup_v` and `thing.setup_ack` record and `GET_CONFIG` page 7, is in
the [sync protocol](../ble-sync-protocol.md#setup-record). The CrowPanel
declares the `panel` and `sen6x` keys, the other boards declare none.

| Field | Type | Description |
| --- | --- | --- |
| primary | string | The column the app shows first. It must be a `physicalMeasurement` column of the board |
| setup | \[Step] | Ordered setup wizard steps, 1 to 31. Find, Pair, Permission and Done stay app owned and are never listed |
| settings | \[Step] | Ordered Device settings sections |
| config_keys | Map\<string, Key> | The `SET_CONFIG` keys a board step or section shows |

A Step is `{"id", "req", "label", "label_i18n", "keys"}`, and a settings section has no `req`.
`id` names a component from the app's fixed catalog, or a board id the app
does not know. The setup catalog is `name`, `location`, `mobility`, `site`,
`wifi`, `pairing` and `lan`. The settings catalog is `location`, `site`,
`wifi`, `pairing`, `lan`, `bonds` and `sensor` (the sensor identity and
sticker card). So `name` and `mobility` appear only in `setup`, and `bonds`
and `sensor` only in `settings`. A catalog step never lists `keys`. A
board step must list `keys` and carry `label`, the wizard page or card title,
with the optional `label_i18n` in the shape of a key's. A catalog step may
omit both, since the app has its own title. A board lists every section that
applies to it, because the app shows no other. `req` is
true when setup cannot finish without the step. Ids are unique in each list,
every listed key is declared and every declared key is listed. The app
renders an unknown id as a generic form from its typed keys and keeps setup
pending when such a step is required.

`setup_v` is the first four bytes of SHA-256 over the ordered setup step
ids joined by `\n`, read big endian with the top bit cleared. A result of 0
reads as 1. The empty list gives `0x63b0c442`. The device keeps `thing.setup_v` and
`thing.setup_ack`, a bitmask over the setup steps in order, and the phone
writes both in one `SET_CONFIG`. A stale `setup_v` reads as nothing done.

A Key is `{"type", "values", "applies", "page", "label", "label_i18n"}`.
The name matches `[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+`, is at most 48 bytes
and has at most 4 dotted parts, does not start with a reserved prefix (`ble.`, `wifi.`, `lan.`, `ntp.`,
`location.`, `thing.`, `owner.` or `sensor.`) and has no `pin`, `psk`, `token`,
`password` or `secret` part. No key is a dotted prefix of another, such as
`panel.display` next to `panel.display.x`, because page 7 nests keys by
prefix. `type` is `boolean`, `integer`, `enum` or
`text`. An integer needs `values` as a range `{"min", "max"}` of whole
numbers, so a decimal is a scaled integer such as `temp_offset_dc` in tenths
of a degree. An enum needs `values` as a list of strings of at most 64 bytes.
Text may take a byte range in `values` up to 64, and is 0 to 64 bytes
without one. A boolean has no `values`. An action is a boolean with `applies` `action`. `applies` is
`immediately`, `next sample`, `next boot` or `action`, as in the
[sync protocol](../ble-sync-protocol.md#device-configuration-v2) table.
`page` is 7, the board page of `GET_CONFIG`. `label` is a plain string in the
default language, and the optional `label_i18n` is a map keyed by BCP 47 tag.
A Key never holds a current or default value. `ble.pin`, `wifi.psk` and the
LAN token are never declared, and no manifest can lower the app safety
floors listed in the decision record.

The CrowPanel manifest, trimmed to three keys. Its `board.json` has the full
list, and `crowpanel-contract-test` checks it against the keys
`display/settings.cpp` parses.

```json
{
  "primary": "pm25_mass_ug_m3",
  "setup": [
    {"id": "name", "req": false},
    {"id": "location", "req": true},
    {"id": "wifi", "req": false},
    {"id": "sen6x", "req": false, "label": "Air sensor", "label_i18n": {"ar": "مستشعر الهواء"}, "keys": ["sen6x.altitude_m"]}
  ],
  "settings": [
    {"id": "location"},
    {"id": "sen6x", "label": "Air sensor", "label_i18n": {"ar": "مستشعر الهواء"}, "keys": ["sen6x.altitude_m", "sen6x.fan_clean"]},
    {"id": "panel", "label": "Display", "label_i18n": {"ar": "الشاشة"}, "keys": ["panel.theme"]},
    {"id": "wifi"}
  ],
  "config_keys": {
    "panel.theme": {"type": "enum", "values": ["light", "dark"], "applies": "immediately", "page": 7, "label": "Theme", "label_i18n": {"ar": "المظهر"}},
    "sen6x.altitude_m": {"type": "integer", "values": {"min": 0, "max": 3000}, "applies": "immediately", "page": 7, "label": "Altitude, metres", "label_i18n": {"ar": "الارتفاع بالأمتار"}},
    "sen6x.fan_clean": {"type": "boolean", "applies": "action", "page": 7, "label": "Clean the fan", "label_i18n": {"ar": "تنظيف المروحة"}}
  }
}
```

## 5. Generated or gated artifacts

`tools/plugin_contract.py` runs four steps.

1. Validate every module and board manifest against its schema.
2. Check cross rules a schema cannot express. Column names are unique on a
   board after any [segment override](#segment-overrides), an
   `opensensor:property` repeats only across procedures (one column per
   sensor, as SensorThings maps a column to a Datastream), LIVE keys keep
   one key to one column across boards (`tools/live_key_fixture.py`), a
   reference never names a renamed column by its module name, the board
   stays within the 128 columns the writer accepts
   (`kColumnCeiling`) and calls `os_set_column_limit()`, and the board file matches its
   `shipped.lock` (below). The 480 byte LIVE cap stays with the LIVE fixture
   tests.
3. Expand each board's segment list into FIELD, SEM and CLASS rows, the
   template columns, instruments, LIVE keys and unit labels. It also
   expands each module manifest into its C++ header (section 10).
4. Byte-check, as below.

| Option | What the firmware compiles | Gate |
| --- | --- | --- |
| A. Gate | The checked-in board `telemetry_fields.inc`, `telemetry_semantics.inc` and `telemetry_classes.inc`, unchanged | The generated rows equal the board file rows in order, and the whole `telemetry_fields.inc` is hashed against the lock. A new board gets its files written once, then they are frozen like any other |
| B. Generate | Rows generated from manifests at build time | The generated table equals a frozen `.inc` copy byte for byte |

### Writing a new board, once

Write the `board.json` with its `tooling` object first, as in the
[weather example](#9-worked-example-a-weather-board). The board registry
refuses a board app without one, and the other boards' aliases, slugs and
backup prefixes must stay distinct.
`pixi run plugin-new-board firmware/esp-idf-<board>/<variant>/board.json`
writes `telemetry_fields.inc`, `telemetry_semantics.inc`,
`telemetry_classes.inc` and a first `shipped.lock` beside that `board.json`.
Each row is the row step 3 compares, and the lock has one release whose
`dict` is the SHA-256 of the new `telemetry_fields.inc`. It refuses before
writing anything when any of the four files exists, when the board slug is
taken, or when a cross rule fails, a LIVE key clash with another board
included. It takes only a board manifest at
`firmware/esp-idf-*/*/board.json`, and refuses a `board.json`, a local
module manifest it lists or one of the four files reached through a
symlink at any part of its path below the repo root, so a planted link cannot send the files outside the board
folder. A link above the root is allowed. Each file opens for exclusive create, so
a file that appears during the run is never overwritten, and on any failure
the run removes the files it created, so no partial board is left. Boolean
columns print their classes as `false` and `true`, as the shipped files do. From then on the files are frozen like
any other board file under Option A, and no command rewrites them. The
command prints the new `dict` and the steps left, which are the board
`telemetry_contract.h`, the digest headers, the published template, a mobile
migration entry naming the dict, the LIVE fixture and the pinned URIs, as
[Contract and publish](../board-porting.md#contract-and-publish) in board-porting.md lists. `pixi run plugin-contract`
then fails until each one is in.

**Decided 2026-10-27, Option A.** The pinned `kDictionaryUri` exists so that the
bytes behind the link are the bytes the image compiled and hashed. Option A
keeps that, needs no build change and lets every migration step land as a
host only PR. Option B makes the hashed file a copy of what the image really
compiles, and the board comment prose, which is hashed into `dict`, cannot
come from manifests without a special case.

### The append only baseline, `shipped.lock`

Rows equal to manifests prove nothing about history. Someone could edit a
shipped segment in both the manifest and the `.inc`. So each board variant
keeps a checked-in `shipped.lock` next to its `telemetry_fields.inc`, with
one entry per released `dict`.

```json
{
  "board": "m5stack-cores3",
  "releases": [
    {"dict": "<SHA-256 of the raw telemetry_fields.inc, equal to dict>",
     "rows": 81,
     "segments": [
       {"module": "system", "segment": "head", "first": 1, "rows": 10, "sha256": "<SHA-256 of these FIELD rows as written>"},
       {"module": "pmsa003", "segment": "core", "first": 11, "rows": 19, "sha256": "..."}
     ]}
  ]
}
```

The gate enforces five rules.

- The SHA-256 of the current `telemetry_fields.inc` equals the newest
  release `dict`. Any byte change fails, a comment only edit included,
  because the file hash moves.
- A new release keeps every segment of the previous one at the same `first`,
  `rows` and `sha256`, and adds segments only after the last row. A reorder,
  a removal or an edit inside a shipped segment fails.
- An owner approved break is the one exception, and it is per segment. A
  release that carries `"baseline": {"reason": "...", "migration":
  "<heading>", "segments": [{"module": "...", "segment": "..."}]}` may edit
  only the shipped segments it lists, and it must edit each one it lists.
  Every other shipped segment keeps its `rows` and `sha256`. All shipped
  segments stay in order ahead of any new one, and the release may not drop
  rows. `migration` is the exact text of a `## ` heading that starts a line
  in the [mobile migration notes](../mobile-migration.md), so a `### `
  subheading never matches, and that entry must name the release `dict`. A
  missing entry or a dict the entry never names fails.
  The first release cannot be a baseline. Earlier releases stay in the lock
  unchanged, so the file is still append only. A baseline is a contract
  break, so it needs a matched app build and a reflash (owner decision 14).
- A new release lands with a newest first entry in
  [mobile migration notes](../mobile-migration.md) that names the new `dict`.
- Releases are append only. The gate also reads the base branch lock
  (`git show origin/main:<path>/shipped.lock`, or the PR base in CI) and
  requires every earlier entry to be byte identical, so only new entries may
  be appended. A lock path absent at the base is treated as new, and the gate
  prints a notice naming it, so a moved board directory shows in the log. On
  a push to main the base is main itself, so this check is vacuous there by
  design. It bites on pull requests.

Two existing checks already catch an inconsistent `dict` move today.
`tools/build-idf-board.sh` lines 20 to 23 fails when the digest header and the
file disagree, and `pixi run pinned-uris-test` fails when the pinned commit
does not hold bytes that hash to `dict`. Neither knows what shipped, so an
edit with a regenerated header and a fresh pin passes both. The lock is the
missing baseline. `pixi run plugin-contract-test` without it would not guard
`dict` at all.

What stays fixed under either option.

- `dict` stays the SHA-256 of the raw board `.inc` bytes, checked by
  `tools/build-idf-board.sh` lines 20 to 23, the contract test and now the
  lock.
- `desc` stays the SHA-256 of the template bytes `tools/board_template.h`
  builds from those same files.
- `field_id` stays the 1-based position, append only from the Thing baseline.
  [Record 0008](../decisions/0008-lean-columns.md), accepted and not built,
  replaces it with one id list for all boards and needs a new lock baseline.
- NVS namespaces, keys, types and partition offsets do not move.
- Moving an existing board to manifests must reproduce today's bytes. If a
  value cannot round trip, such as a plausible range spelled `0.5` against
  `.5`, the gate fails and the generator gets fixed, never the board file.

## 6. Extension points

Every kind follows one pattern. A versioned schema under
`docs/shared/plugins/vX.Y.Z/`, an example, a gate step in
`plugin_contract.py` and a CHANGELOG line. A new kind is a new schema plus a
gate, never ad hoc code.

| Kind | Manifest | Contract it feeds |
| --- | --- | --- |
| Sensor module | `module.json` | FIELD, SEM and CLASS rows, module C++ tables |
| Board | `board.json` | Segment order, template title, keywords, sample interval, primary column, setup, settings and config keys |
| Transport, later | `transport.json` | For example a LoRa uplink, as an `ossync` option set |
| Uploader, later | `uploader.json` | For example source.coop, its prefix and credential source, never the secret |

## 7. Spec flow and versioning

New semantics land upstream first. Circular mean and counter delta are a
stac-opensensor change, raised through the bridge "Open questions" process
(question 17 already asks it). Then the vendored copy in
`tools/stac_opensensor/` is refreshed, with its commit and hashes in
`tools/contract_copies.json`, then the plugin schema moves its
`stac_opensensor` const and `$ref` URLs to the new version, then
`column_semantics.h` and `aggregate_name()` in `tools/board_template.h` gain
the enumerators. Mobile already reads an unknown aggregate as `point`.

The plugin schemas use semver. Before 1.0.0 a breaking change bumps the minor
and anything else the patch. Maturity follows the STAC extension labels.
Pilot now that both boards pass the byte gate, Candidate once a third board
ships with a dated bench record, Stable by owner decision.

| Change | `dict` | `desc` | Plugin schema |
| --- | --- | --- | --- |
| A FIELD value in a shipped segment (name, type, unit label, validity, LIVE key, decimals) | Forbidden by the lock. Add a new segment instead, or an owner approved `baseline` release | | |
| A new segment appended to a board | New on that board, plus a lock release | New, the template carries `dict` | No change |
| Board `.inc` comment prose | New, comments are hashed, plus a lock release | New | No change |
| SEM or class values (property, aggregate, range, `valid_when`, settle, roles, vendor) | Same | New on every board using that segment, the gate lists them | No change |
| A new optional manifest field or extension kind | Same | Same | Patch |
| A new stac-opensensor version adopted | Same until a board uses a new value | Same until then | Minor, following upstream |
| A manifest field renamed, removed or made required | Same if output bytes match | Same | Minor before 1.0.0, major after |

Any `dict` change also follows the two pin procedure in the
[templates README](../templates/README.md), a new LIVE fixture digest, the LIVE
table in [the sync protocol](../ble-sync-protocol.md) and a newest first entry in
[mobile migration notes](../mobile-migration.md). A new board is always a new
dictionary.

## 8. Where the contract lives

In this repo, under `docs/shared/plugins/`, next to the board templates it
feeds and gated by the same `pixi run gate`. The owner decided on 2026-10-27
that it stays here.

## 9. Worked example, a weather board

A hypothetical ESP32-S3 weather Thing with a BME280, a cup anemometer with a
wind vane and a tipping bucket rain gauge, plus the existing MAX17048 module.
It lives at `firmware/esp-idf-example-weather-s3/app/board.json`. The
`tooling` object is what `tools/boards.py` reads, so the board resolves as
`weather` and its backups are named `example-weather-s3-flash-*.bin`.

```json
{
  "type": "OpenSensorBoard",
  "board_version": "0.1.0",
  "board": "example-weather-s3",
  "schema": "example-weather-s3-telemetry-v1",
  "sample_interval_s": 10,
  "title": "Example weather Thing, BME280, cup anemometer, rain gauge",
  "keywords": ["weather", "wind", "rainfall", "air pressure"],
  "segments": [
    {"module": "system", "segment": "head"},
    {"module": "bme280", "segment": "core"},
    {"module": "cup_anemometer", "segment": "core"},
    {"module": "tipping_bucket", "segment": "core"},
    {"module": "max17048", "segment": "core"},
    {"module": "system", "segment": "runtime"},
    {"module": "system", "segment": "clock_close"},
    {"module": "system", "segment": "clock_anchor"},
    {"module": "system", "segment": "location"}
  ],
  "tooling": {
    "alias": "weather",
    "variants": ["app"],
    "backup_prefixes": ["example-weather-s3"],
    "flash_bytes": 16777216,
    "psram_mode": "QUAD",
    "sdkconfig": ["CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y"],
    "components_required": [],
    "components_forbidden": ["m5"]
  }
}
```

The board manifest stays at plugin schema `0.1.0`. Only the anemometer
module needs the two new aggregates, so it validates only against a module
schema that follows a stac-opensensor release with them. `0.2.0` below marks
that future version.

```json
{
  "type": "OpenSensorModule",
  "module_version": "0.2.0",
  "stac_opensensor": "0.2.0",
  "id": "cup_anemometer",
  "procedure": "cup_anemometer",
  "vendor": "Generic",
  "model": "reed cup anemometer and vane",
  "buses": ["pcnt", "adc"],
  "requires": {"pcnt_units": 1, "adc_channels": 1},
  "init_errors": ["pcnt_unavailable", "adc_unavailable"],
  "status": {"column": "anemometer_status"},
  "segments": {"core": [
    {"name": "anemometer_status", "unit": "{code}", "roles": ["qualityInformation"],
     "opensensor:property": "urn:walkthru-earth:property:anemometer_status",
     "opensensor:aggregate": "mode",
     "classification:classes": [
       {"value": 0, "name": "ok"},
       {"value": 1, "name": "vane_out_of_range"},
       {"value": 2, "name": "missing", "nodata": true}
     ],
     "firmware": {"type": "Int32", "unit": "code", "validity": "always", "live_key": "", "decimals": 0}},
    {"name": "wind_speed_m_s", "unit": "m/s", "roles": ["physicalMeasurement"],
     "cf:standard_name": "wind_speed",
     "opensensor:property": "http://vocab.nerc.ac.uk/standard_name/wind_speed/",
     "opensensor:aggregate": "mean", "opensensor:plausible_range": [0, 75],
     "opensensor:valid_when": {"column": "anemometer_status", "equals": 0},
     "firmware": {"type": "Float", "unit": "m/s", "validity": "anemometer_ok", "live_key": "ws", "decimals": 1}},
    {"name": "wind_gust_m_s", "unit": "m/s", "roles": ["physicalMeasurement"],
     "cf:standard_name": "wind_speed_of_gust",
     "opensensor:property": "http://vocab.nerc.ac.uk/standard_name/wind_speed_of_gust/",
     "opensensor:aggregate": "maximum", "opensensor:plausible_range": [0, 100],
     "opensensor:valid_when": {"column": "anemometer_status", "equals": 0},
     "firmware": {"type": "Float", "unit": "m/s", "validity": "anemometer_ok", "live_key": "wg", "decimals": 1}},
    {"name": "wind_direction_deg", "unit": "deg", "roles": ["physicalMeasurement"],
     "cf:standard_name": "wind_from_direction",
     "opensensor:property": "http://vocab.nerc.ac.uk/standard_name/wind_from_direction/",
     "opensensor:aggregate": "circular_mean", "opensensor:plausible_range": [0, 360],
     "opensensor:valid_when": {"column": "anemometer_status", "equals": 0},
     "firmware": {"type": "Float", "unit": "deg", "validity": "anemometer_ok", "live_key": "wd", "decimals": 0}},
    {"name": "wind_pulses_total", "unit": "{count}", "roles": ["qualityInformation"],
     "opensensor:property": "urn:walkthru-earth:property:anemometer_pulse_count",
     "opensensor:aggregate": "delta",
     "firmware": {"type": "Int64", "unit": "count", "validity": "always", "live_key": "", "decimals": 0}}
  ]}
}
```

The gate expands that segment into these rows of the new board's files. The
module `vendor` and `model` are copied to every SEM row.

```text
FIELD(anemometer_status, Int32, cup_anemometer, "code", always, "", 0)
FIELD(wind_speed_m_s, Float, cup_anemometer, "m/s", anemometer_ok, "ws", 1)
FIELD(wind_gust_m_s, Float, cup_anemometer, "m/s", anemometer_ok, "wg", 1)
FIELD(wind_direction_deg, Float, cup_anemometer, "deg", anemometer_ok, "wd", 0)
FIELD(wind_pulses_total, Int64, cup_anemometer, "count", always, "", 0)

SEM(anemometer_status, "{code}", qualityInformation, "", mode, , , 0, "", "urn:walkthru-earth:property:anemometer_status", "Generic", "reed cup anemometer and vane")
SEM(wind_speed_m_s, "m/s", physicalMeasurement, "wind_speed", mean, 0, 75, 0, "anemometer_status == 0", "http://vocab.nerc.ac.uk/standard_name/wind_speed/", "Generic", "reed cup anemometer and vane")
SEM(wind_gust_m_s, "m/s", physicalMeasurement, "wind_speed_of_gust", maximum, 0, 100, 0, "anemometer_status == 0", "http://vocab.nerc.ac.uk/standard_name/wind_speed_of_gust/", "Generic", "reed cup anemometer and vane")
SEM(wind_direction_deg, "deg", physicalMeasurement, "wind_from_direction", circular_mean, 0, 360, 0, "anemometer_status == 0", "http://vocab.nerc.ac.uk/standard_name/wind_from_direction/", "Generic", "reed cup anemometer and vane")
SEM(wind_pulses_total, "{count}", qualityInformation, "", delta, , , 0, "", "urn:walkthru-earth:property:anemometer_pulse_count", "Generic", "reed cup anemometer and vane")
```

The BME280 and rain gauge manifests follow the same shape and are not shown.
The checked-in [`examples/`](examples/) keep to schema `0.1.0`, so they carry
the BME280 and MAX17048 only and the gate validates and expands them.
The board gets its own `dict`, `desc`, `shipped.lock`, template, pinned URIs,
LIVE fixture, sync protocol LIVE rows (`ws`, `wg`, `wd` and whatever keys
the other modules declare), mobile migration entry and bench record. The gate
checks the column count and LIVE size against the caps. CoreS3 and Waveshare
files and digests do not change.

## 10. What the generator emits in C++

This part is secondary. Step 3 of the gate generates it as
`<id>_module.h` next to each module manifest. The headers are checked in, and
the gate fails when one is missing, stale or has no manifest.
`pixi run plugin-headers` rewrites them. `system` has no header, because the
logger fills its columns by name. The gate scans `firmware/common/sensors/modules/`
and each board `modules/` folder at any depth, so a header directly under
`modules/` or in a folder whose manifest is gone is an orphan. The write
path removes an orphan only when it starts with the generated preamble,
`// clang-format off` then `// GENERATED from`. Any other file with the
`_module.h` suffix fails the gate and stays, and so does a hand written
file where a generated header goes. The write path also refuses, before
it writes or removes anything, a `board.json`, a common or local module
manifest or a header reached through a symlink at any part of its path
below the repo root. It opens each header without following a link and
refuses one with a second hard link. The check alone reads through links as before. A module id may not be a name that
`os_sensor_module.h` declares in `ossensor`, such as `detail`, `resolve` or
`init_error` (the last two through `using` declarations), nor `ossensor`,
`std`, `telemetry` or `oslogger`, because
`ossensor::<id>` would collide with it. The gate reads that list from the
header, so a name added there is reserved at once. It follows the root
[AGENTS.md](../../../AGENTS.md) rules. Columns resolve at build time, tables are
`static constexpr`, errors are an error only enum and nothing allocates.

```cpp
// GENERATED from firmware/common/sensors/modules/cup_anemometer/module.json by tools/plugin_contract.py.
namespace ossensor::cup_anemometer {
inline constexpr std::string_view kProcedure = "cup_anemometer";
enum class [[nodiscard]] InitError : std::uint8_t { pcnt_unavailable, adc_unavailable };
enum class Column : std::uint8_t {
  anemometer_status,
  wind_speed_m_s,
  wind_gust_m_s,
  wind_direction_deg,
  wind_pulses_total,
};
inline constexpr std::array<std::string_view, 5> kColumns{
    "anemometer_status", "wind_speed_m_s", "wind_gust_m_s", "wind_direction_deg", "wind_pulses_total"};
enum class Segment : std::uint8_t { core };
inline constexpr std::array<Segment, 5> kColumnSegments{
    Segment::core, Segment::core, Segment::core, Segment::core, Segment::core};
inline constexpr Column kStatusColumn = Column::anemometer_status;
inline constexpr std::int32_t kStatusOk = 0;
inline constexpr std::int32_t kStatusVaneOutOfRange = 1;
inline constexpr std::int32_t kStatusMissing = 2;
} // namespace ossensor::cup_anemometer
```

Four details came out of step 4.

- `Column` uses the column names verbatim. A short name such as `status`
  would need a new manifest field, and the long name cannot collide inside
  a module.
- `kProcedure` and `kStatusColumn` are added, so `Module.procedure` and the
  status write need no hand typed string or index.
- `Segment` and `kColumnSegments` are added. A board can select only some
  segments of a module, as the weather example does with `max17048.core`, so
  `resolve` needs to know which segment each column belongs to.
- `os_sensor_module.h` lives in `firmware/common/logger/src/`, not in the
  sensors component, because `Module::collect` takes `oslogger::Row`. The
  sensor drivers stay free of the logger, and no component gains a
  dependency. Since #17 the board-neutral half, `Slot`, `Slots`, `kNoSlot`,
  `InitErrorCode`, `init_error` and both `resolve` forms, lives in
  `embedded_sensor_codecs/module.h` of
  [embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs),
  and `os_sensor_module.h` re-exports it into `ossensor` with `using`
  declarations. The logger component requires the sensors component for it.

The hand written module code uses that header. `ossensor::resolve` is a
`consteval` lookup that maps `kColumns` to board column indices and stops the
build when a name is missing. It returns `ossensor::Slots<N>`, one byte per
column. The two argument form needs every column on the board. The form that
also takes `kColumnSegments` and the selected segments needs every column of a
selected segment, and maps the rest to `ossensor::kNoSlot`, which collect
skips. `ossensor::init_error` turns a module's `InitError` into the shared
`InitErrorCode`. The board hook loops over a `static constexpr` module
table, so the logger and `Hooks::collect` keep their signatures.

```cpp
struct Module {
  std::string_view procedure;
  std::expected<void, InitErrorCode> (*init)(void *context);
  void (*collect)(oslogger::Row &row, std::int64_t now_us, void *context);
  void *context;
};

constinit cup_anemometer::Context wind{
    .io = &kWindIo,
    .slots = ossensor::resolve(cup_anemometer::kColumns, std::span{telemetry::contract::kFields}),
};

static constexpr std::array kModules{
    Module{.procedure = cup_anemometer::kProcedure, .init = cup_anemometer::init,
           .collect = cup_anemometer::collect, .context = &wind},
};

void collect(oslogger::Row &row, std::int64_t now, std::int64_t, void *) {
  for (const auto &module : kModules)
    module.collect(row, now, module.context);
}
```

`collect` stays on the main loop. Pulses are counted in PCNT hardware and read
there. A failed `init` leaves the module columns null and sets its status, so
sampling never stops.

### Write helpers, step 5

Module code writes a column through these, never through `Row::set` or a
raw index. `NumericSample::set` has no bounds check, and slot 255 is
`kNoSlot`.

| Helper | Does |
| --- | --- |
| `ossensor::Writer<Column, kFields, kSlots>` | Typed writes of one module by its generated `Column`. `integer<C>` writes Int32, `counter<C>` Int64 and `number<C>` Float. The build stops with `module_column_type_differs_from_board_field` when the board field has another type, and with "the Column belongs to another module than this Writer" when `C` is of another module. A `kNoSlot` column compiles to no write |
| `ossensor::integer`, `counter`, `number` | Runtime writes by `Slot`. They skip `kNoSlot` and any slot past the row |
| `ossensor::init_module` | Runs `Module::init` and returns its result as `[[nodiscard]]`, so a dropped init result warns. A module with no init succeeds |
| `ossensor::init_all` | Runs `init_module` for each table entry in table order, once at boot. Each init logs its own failure, so it drops the results |

The generated headers carry no column type. `Writer` checks the board
field type instead, and the gate already holds the manifest type equal to
the board field.

```cpp
static constexpr auto kSlots =
    ossensor::resolve(max17048::kColumns, std::span{telemetry::contract::kFields});

void write_gauge(oslogger::Row &row, const BatteryHealth &health) {
  using enum max17048::Column;
  const ossensor::Writer<max17048::Column, telemetry::contract::kFields, kSlots>
      out{row};
  out.integer<gauge_status>(max17048::kStatusValid);
  out.integer<battery_mv>(health.reading.millivolts);
}
```

The Waveshare board shows the whole pattern in `sensor_modules.h`. Hardware
reads come in through a `Sources` context of callbacks, so the same table
runs on the host with fakes. Modules that share one read keep it in that
context, and the table order runs the reader first, max17048 before
battery_health.

### Module init

A board only lists modules. The board still owns every bus and controller
(one owner per peripheral), so it starts the bus and hands it to the module,
and the module init brings up its sensor on it. The board sets a ready flag
in `Sources` once the bus is up, then calls `ossensor::init_all` on the
table. Each `init_*` entry in `sensor_modules.h` returns the manifest
`InitError` for a bus the board could not start, and else calls one
`Sources` callback that does the bring-up and logs it as before. The
manifests list those errors in `init_errors`. The order of the table is the
order of bring-up, and every board keeps its pins, timings and log lines.

| Board | Init entries | The board keeps |
| --- | --- | --- |
| Waveshare V2 | max17048 reads and clears the reset indicator, battery_health checks the thresholds, sen63c and sps30 each probe their sensor once | The gauge I2C bus and its `OS GAUGE` line, the PMS UART after the inits |
| CoreS3 | pmsa003 waits up to 5 s for the first frame and fails with `no_valid_frame` when none arrives or `sensor_error` when that frame reports a sensor error, ltr553 starts the light sensor | `M5.begin`, which starts the internal I2C bus with the IMU, PMIC, RTC and touch on it, and the PMS UART install |
| CrowPanel, ePaper-3.97 | sen63c probes the sensor and starts its measurement | The sensor I2C bus and its `OS SEN6X bus` line |

pms5003t on Waveshare V2 has no init. It is a passive stream on the board
UART, and the owner provisioned identity reads NVS through `config::get`.
The Waveshare status constants `kPms*`, `kGauge*` and `kBatch*` in
`telemetry_contract.h` take their values from the generated module headers,
so `pixi run plugin-contract` catches a drift. The waveshare board module
manifest names `pm25_batch_candidate_status` as its `status` for that.

CoreS3 follows the same pattern in its own `sensor_modules.h`, with the
table pmsa003, m5_imu, ltr553, axp2101, bm8563 and ft6336 in `board.json`
segment order. The M5Unified reads sit apart in `m5_sources.h`, each making
the calls of the old collect in the same order, so the buses see no new
traffic. sht20 has no entry, so its two columns stay null as before.

The table call `module.collect` and each `Sources` callback are pointer calls
that `pixi run stack-budget` cannot follow alone. Each board image names them
as `exact` indirect rules of its board task in `tools/stack_budget.json`, the
table entry from `board_modules::collect` and each `Sources` read from the
module entry that calls it (#254). A new module entry, or a new `Sources`
callback in any entry, needs its rule, and `stack-budget-test` fails until it
has one. Every `.collect` and `.init` value must name a function defined in
`sensor_modules.h`, not a lambda. `Module::init` is a pointer call too, so
each board names an exact rule from `ossensor::init_module` to its `init_*`
entries on the task that runs `init_all`, and one from each init entry to the
`Sources` callback it calls. The test fails until those rules exist.

## 11. Migration plan

One PR per step, after the Phase 2 renames. No step through 7 changes a wire
or file format, `dict` or `desc`.

| Step | PR | Proof |
| --- | --- | --- |
| 1 | `docs/shared/plugins/` README, CHANGELOG, v0.1.0 schemas, examples, `plugin_contract.py` and its pixi task | Validates examples only, no firmware file touched |
| 2 | `system.module.json`, and a `shipped.lock` for each board at today's `dict` | Both boards contain its FIELD and SEM rows verbatim, both locks match the current files |
| 3 | Sensor and board local manifests, `board.json` for both boards | Full FIELD, SEM and CLASS reproduction including per column procedures, status constants match |
| 4 | Generated module headers and `os_sensor_module.h`, with a host test | No board source changes |
| 5 | Waveshare `collect` moves to modules | Row equality fixture for the same inputs, both boards build |
| 6 | CoreS3 `collect` moves to modules | Same |
| 7 | Generator write mode, new boards only | Refuses to write an existing board file. The section 9 weather board, written into a temp copy, passes the FIELD, SEM, CLASS and lock checks |
| 8 | Aggregates, upstream first (section 7) | Existing templates byte identical |
| 9 | The weather board, if wanted | New dictionary, existing boards unchanged |

Steps 5 and 6 touch firmware, so both boards build and get proportional
readback before any hardware claim. Step 5 proves row equality on 792 input
sets, every PMS status including warming and model mismatch, the gauge read
failures and six sensor identities, against the old collect in
`tools/waveshare_collect_reference.h`. Step 6 proves row equality and the
same M5Unified read order on 1041 input sets against the old collect in
`tools/cores3_collect_reference.h`, compiled with the fake in
`tools/host_fakes/cores3_m5/`. They cover every PMS status, the warm-up and
stale edges and the re-wake after a silence (#39), every IMU freshness mask,
the light sensor flags, failed power registers with every charge state, RTC
and touch. Both collects must also give two golden rows written out by hand,
a stale PMS frame with a touch point and a row with every module valid. The
test pins the SHA-256 of the reference, so an edit made the same way in the
reference and a module cannot pass unseen.

## 12. Flow

```mermaid
flowchart LR
  MM["Module manifests"] --> V
  BM["Board manifest"] --> V
  S["Plugin schemas v0.1.0, refs to vendored stac-opensensor"] --> V
  V{{"plugin_contract.py validates"}} --> X["Expand ordered segments"]
  X -- "rows equal, Option A" --> INC["Board telemetry_fields.inc, semantics and classes .inc"]
  X -- "generate" --> HDR["Module C++ column tables"]
  LOCK["shipped.lock, append only"] -- "whole file and segment hashes" --> INC
  INC --> DICT["dict SHA-256"]
  INC --> KF["kFields and kSemantics, constexpr"]
  HDR --> MOD["Module collect"]
  KF -- "resolve at build time" --> MOD
  KF --> TPL["Board template"]
  DICT --> TPL
  TPL --> DESC["desc SHA-256"]
  MOD --> LOG["OSLogger, Hooks collect"]
  LOG --> W["Storage worker and Parquet writer"]
  DICT --> W
  DESC --> W
  W --> PQ["Immutable Parquet, footer names dict and template"]
```

## Decisions and defaults, 2026-10-27

Items 1, 4, 7 and 8 are owner decisions dated 2026-10-27. Items 2, 3, 5 and 6
are the proposal defaults, adopted pending owner review.

1. Owner decision. Option A. Board files stay frozen and gated, never
   generated at build time.
2. (proposal default) Raise `circular_mean` and `delta` in stac-opensensor
   upstream, under bridge question 17, with those names.
3. (proposal default) Running counters stay on `point` for now. Moving them
   is a later, separate decision, since it moves `desc` on both boards.
4. Owner decision. The plugin contract stays in this repo.
5. (proposal default) The schema `$id` uses GitHub Pages for this repo. The
   gate never fetches it.
6. (default pending owner review) Two identical sensors on one Thing are
   deferred. Until the owner decides, each segment appears at most once per
   board, and the gate enforces it.
7. Owner decision. No NVS identity changes. The single sensor slot stays as
   it is.
8. Owner decision. A board lists every module it may carry, with absent ones
   null.
