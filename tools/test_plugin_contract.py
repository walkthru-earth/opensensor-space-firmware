#!/usr/bin/env python3
"""Gate and mutation tests of the plugin contract (#17).

The checked-in manifests, locks and board files must pass
tools/plugin_contract.py check(), including the base branch lock. Each rule
is then proved on a scratch copy of the files the gate reads, with the base
lock injected. The gate must reject each mutation with its own message, and
must accept a clean lock history.
"""

from __future__ import annotations

import contextlib
import copy
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from host_cxx import CXX_STD
import plugin_contract as gate

ROOT = gate.ROOT
CORES3 = Path("firmware/esp-idf-cores3/bringup")
WAVESHARE = Path("firmware/esp-idf-waveshare-sim7670g/logger")
PMSA003 = gate.COMMON_MODULES / "pmsa003/module.json"
IMU = CORES3 / "modules/m5_imu/module.json"
SEN63C = gate.COMMON_MODULES / "sen63c/module.json"
SPS30 = gate.COMMON_MODULES / "sps30/module.json"
RECORD = gate.DECISIONS / "0008-lean-columns.md"
BOARD_FILES = ("board.json", gate.LOCK, "telemetry_fields.inc", "telemetry_semantics.inc", "telemetry_classes.inc")
# An older CoreS3 dict the migration notes name. The history tests use it as an earlier release.
OLDER_DICT = "1180e7273bf1dd4cce94ba02b84af61bdddeeb11dc7ddcef61967aca7031c472"


def no_base(_: Path) -> None:
    return None


def rejects(action, expected: str, mutation: str) -> None:
    try:
        action()
    except AssertionError as error:
        if expected not in str(error):
            raise AssertionError(f"{mutation} failed for another reason, {error}") from error
        return
    raise AssertionError(f"{mutation} passed the gate")


def scratch_copy(scratch: Path) -> Path:
    out = scratch / "repo"
    for directory in (gate.PLUGINS, gate.STAC, gate.SCALES.parent, gate.TEMPLATES, gate.COMMON_MODULES,
                      gate.RESERVED_MACROS):
        shutil.copytree(ROOT / directory, out / directory)
    for path in (gate.MIGRATION, gate.WRITER, gate.READER, gate.COLUMN_LIMIT, gate.SYSTEM_MODULE, gate.SENSOR_GLUE,
                 gate.COLUMNS, gate.COLUMN_IDS, RECORD):
        (out / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(ROOT / path, out / path)
    for board in (CORES3, WAVESHARE):
        (out / board).mkdir(parents=True, exist_ok=True)
        for name in BOARD_FILES:
            shutil.copy(ROOT / board / name, out / board / name)
        shutil.copy(ROOT / board.parent / "CMakeLists.txt", out / board.parent / "CMakeLists.txt")
        if (ROOT / board / "modules").is_dir():
            shutil.copytree(ROOT / board / "modules", out / board / "modules")
    return out


def read(path: Path) -> dict:
    return json.loads(path.read_text())


def edit_json(relative: Path, change):
    def apply(root: Path) -> None:
        document = read(root / relative)
        change(document)
        (root / relative).write_text(json.dumps(document, indent=2, ensure_ascii=False) + "\n")
    return apply


def replace_text(relative: Path, old: str, new: str):
    def apply(root: Path) -> None:
        text = (root / relative).read_text()
        gate.require(old in text, f"mutation anchor {old!r} missing in {relative}")
        (root / relative).write_text(text.replace(old, new, 1))
    return apply


def mutate(scratch: Path, edit, expected: str, mutation: str, base=no_base) -> None:
    root = scratch_copy(scratch)
    try:
        edit(root)
        rejects(lambda: gate.check(root, base), expected, mutation)
    finally:
        shutil.rmtree(root)
    print(f"PASS rejects {mutation}", flush=True)


def column(document: dict, segment: str, name: str) -> dict:
    return next(c for c in document["segments"][segment] if c["name"] == name)


def older_release(lock: dict) -> dict:
    """A shipped release that is a strict prefix of today's CoreS3 release."""
    newest = lock["releases"][-1]
    segments = copy.deepcopy(newest["segments"][:-1])
    return {"dict": OLDER_DICT, "rows": sum(s["rows"] for s in segments), "segments": segments}


def with_history(change=None):
    """Today's CoreS3 release alone, as an ordinary release, after a made up older one."""
    def apply(root: Path) -> None:
        def edit(lock: dict) -> None:
            newest = {k: v for k, v in lock["releases"][-1].items() if k not in ("baseline", "restart")}
            lock["releases"] = [older_release(lock), newest]
            if change:
                change(lock)
        edit_json(CORES3 / gate.LOCK, edit)(root)
    return apply


def cores3_base(document: dict):
    return lambda path: document if path.parent.name == "bringup" else None


def columns_base(root: Path = ROOT):
    """The column list of the base branch, no lock."""
    document = read(root / gate.COLUMNS)
    return lambda path: document if path.name == gate.COLUMNS.name else None


def list_columns(root: Path, board_json: Path) -> None:
    """Adds the columns of a test board to the scratch column list, as an
    entry in registry/columns.json does for a real one."""
    try:
        _, columns = gate.board_for_app(root.resolve(), board_json.parent.resolve())
        entries = {c.name: {"type": gate.column_kind(c), "unit": c.spec.get("unit"),
                            "property": c.spec["opensensor:property"]} for c in columns}
    except AssertionError:
        return  # a bad manifest, which the caller expects to fail
    document = read(root / gate.COLUMNS)
    for name, entry in entries.items():
        if name not in document["columns"]:
            document["columns"][name] = {"field_id": 900 + sum(1 for c in document["columns"].values()
                                                               if c["field_id"] >= 900), **entry}
    (root / gate.COLUMNS).write_text(json.dumps(document, indent=2) + "\n")
    (root / gate.COLUMN_IDS).write_text(gate.column_ids_header(document))


# Board segment overrides (plugin contract 0.1.11, #292). A co-location
# board carries SEN63C, PMS5003T and SPS30 side by side. The SEN63C is its main
# sensor and has the plain names, so the board renames the same columns of the
# PMS5003T. A board local module proves the rewrite of valid_when and derived
# references.
COLOCATION = Path("firmware/esp-idf-example-colocation/app")
AR = {"ar": "\u0642\u064a\u0645\u0629"}
CMP_MODULE = {
    "type": "OpenSensorModule", "module_version": "0.1.0", "stac_opensensor": "0.1.0", "id": "cmp",
    "procedure": "cmp", "vendor": "Example", "model": "CMP1", "buses": ["i2c"], "status": {"column": "cmp_status"},
    "segments": {"core": [
        {"name": "cmp_status", "title": "Status", "opensensor:title_i18n": AR, "unit": "{code}",
         "roles": ["qualityInformation"], "opensensor:property": "urn:walkthru-earth:property:cmp_status",
         "opensensor:aggregate": "mode",
         "classification:classes": [{"value": 0, "name": "ok"}, {"value": 1, "name": "missing", "nodata": True}],
         "firmware": {"type": "Int32", "unit": "code", "validity": "always", "live_key": "", "decimals": 0}},
        {"name": "cmp_value", "title": "Value", "opensensor:title_i18n": AR, "unit": "ug/m3",
         "roles": ["physicalMeasurement"], "opensensor:property": "urn:walkthru-earth:property:cmp_value",
         "opensensor:valid_when": {"column": "cmp_status", "equals": 0}, "opensensor:aggregate": "mean",
         "firmware": {"type": "Float", "unit": "ug/m3", "validity": "cmp_ok", "live_key": "", "decimals": 1}},
        {"name": "cmp_corrected", "title": "Corrected", "opensensor:title_i18n": AR, "unit": "ug/m3",
         "roles": ["modelResult"], "opensensor:property": "urn:walkthru-earth:property:cmp_corrected",
         "opensensor:valid_when": {"column": "cmp_status", "equals": 0}, "opensensor:aggregate": "mean",
         "opensensor:derived": {"from": ["cmp_value"], "method": "urn:walkthru-earth:method:example_linear_v1"},
         "firmware": {"type": "Float", "unit": "ug/m3", "validity": "cmp_ok", "live_key": "", "decimals": 1}},
        {"name": "cmp_ready", "title": "Ready", "opensensor:title_i18n": AR, "unit": "{boolean}",
         "roles": ["qualityInformation"], "opensensor:property": "urn:walkthru-earth:property:cmp_ready",
         "opensensor:aggregate": "mode", "classification:classes": [{"value": 0, "name": "no"}, {"value": 1, "name": "yes"}],
         "firmware": {"type": "Int32", "unit": "boolean", "validity": "always", "live_key": "", "decimals": 0}},
    ]},
}
PMS_RENAMES = {
    "sensor_status": {"name": "pms_status"},
    "pm1_ug_m3": {"name": "pms5003t_pm1_ug_m3"},
    "pm25_ug_m3": {"name": "pms5003t_pm25_ug_m3"},
    "pm10_ug_m3": {"name": "pms5003t_pm10_ug_m3"},
    "ambient_temperature_c": {"name": "pms5003t_temperature_c", "title": "PMS5003T air temperature",
                              "opensensor:title_i18n": {"ar": "\u062f\u0631\u062c\u0629 \u062d\u0631\u0627\u0631\u0629 PMS5003T"}},
    "relative_humidity_percent": {"name": "pms5003t_humidity_percent"},
}


def colocation_board() -> dict:
    return {
        "type": "OpenSensorBoard", "board_version": "0.1.0", "board": "example-colocation",
        "schema": "example-colocation-telemetry-v1", "sample_interval_s": 10, "primary": "pm25_ug_m3",
        "title": "Example co-location Thing", "keywords": ["air quality"],
        "local_modules": ["modules/cmp/module.json"],
        "segments": [
            {"module": "system", "segment": "head"},
            {"module": "sen63c", "segment": "core"},
            {"module": "sen63c", "segment": "numbers"},
            {"module": "pms5003t", "segment": "core", "overrides": json.loads(json.dumps(PMS_RENAMES))},
            # live_key only overrides, no rename. "" drops a LIVE key, a new
            # key replaces it, and the column keeps its module name.
            {"module": "sps30", "segment": "core", "overrides": {
                "sps30_status": {"live_key": ""}, "sps30_pm25_ug_m3": {"live_key": "x25"}}},
            {"module": "cmp", "segment": "core", "overrides": {
                "cmp_status": {"name": "cmp_state"}, "cmp_value": {"name": "cmp_raw_value"}}},
            {"module": "system", "segment": "location"},
        ],
        "tooling": {"alias": "colocation", "variants": ["app"], "backup_prefixes": ["example-colocation"],
                    "flash_bytes": 16777216, "psram_mode": "OCT", "sdkconfig": [], "components_required": [],
                    "components_forbidden": []},
    }


def colocation(root: Path, change=None, listed: bool = True) -> Path:
    directory = root / COLOCATION
    (directory / "modules/cmp").mkdir(parents=True, exist_ok=True)
    (directory / "modules/cmp/module.json").write_text(json.dumps(CMP_MODULE, indent=2) + "\n")
    document = colocation_board()
    if change:
        change(document)
    (directory / "board.json").write_text(json.dumps(document, indent=2, ensure_ascii=False) + "\n")
    if listed:
        list_columns(root, directory / "board.json")
    return directory / "board.json"


def segment(document: dict, module: str, name: str) -> dict:
    return next(e for e in document["segments"] if (e["module"], e["segment"]) == (module, name))


def renames_of(document: dict) -> dict:
    return segment(document, "pms5003t", "core")["overrides"]


def overrides_test(scratch: Path) -> None:
    root = scratch_copy(scratch)
    board_json = colocation(root)
    gate.write_board(root, board_json)
    files = {n: (root / COLOCATION / n).read_text() for n in gate.NEW_BOARD_FILES[:3]}
    fields = files["telemetry_fields.inc"].splitlines()
    # The SEN63C pair keeps its names and LIVE keys, the renamed PMS5003T pair
    # takes "" because its overrides give no live_key.
    gate.require('FIELD(ambient_temperature_c, Float, sen63c, "degC", sen6x_present, "t", 1)' in fields,
                 "the SEN63C temperature keeps its name and LIVE key")
    gate.require('FIELD(pms5003t_temperature_c, Float, pms5003t, "degC", pms_valid, "", 1)' in fields,
                 f"a renamed column takes live_key \"\", {[f for f in fields if 'pms5003t_t' in f]}")
    gate.require(any(f.startswith('FIELD(pms5003t_humidity_percent, Float, pms5003t, "%", ') and f.endswith(', "", 1)')
                     for f in fields), "the renamed PMS5003T humidity takes live_key \"\"")
    gate.require(not any("relative_humidity_percent, Float, pms5003t" in f for f in fields),
                 "the PMS5003T humidity no longer uses the module name")
    gate.require('FIELD(sps30_status, Int32, sps30, "uint8_code", always, "", 0)' in fields,
                 f"a live_key \"\" override drops the LIVE key and keeps the name, "
                 f"{[f for f in fields if 'sps30_status' in f]}")
    gate.require('FIELD(sps30_pm25_ug_m3, Float, sps30, "ug/m3", sps30_valid, "x25", 1)' in fields,
                 f"a live_key override replaces the LIVE key and keeps the name, "
                 f"{[f for f in fields if 'sps30_pm25_ug' in f]}")
    sem = files["telemetry_semantics.inc"]
    gate.require(any(r.startswith("SEM(pms5003t_temperature_c, ") and ', "finite", ' in r for r in sem.splitlines()),
                 "a finite gate on a renamed column follows it to the board name")
    gate.require('SEM(cmp_raw_value, "ug/m3", physicalMeasurement, "", mean, , , 0, "cmp_state == 0"' in sem,
                 "a valid_when on a renamed column of the module follows the rename")
    gate.require('SEM(pm25_cf1_ug_m3, "ug/m3", physicalMeasurement, "", mean, 0, 1000, 180, "pms_status == 4"' in sem,
                 "a valid_when on a renamed status follows the rename")
    gate.require('CLASS(cmp_ready, false, "no", false)' in files["telemetry_classes.inc"] and
                 'CLASS(cmp_ready, true, "yes", false)' in files["telemetry_classes.inc"],
                 "a boolean column prints false and true")
    gate.require('CLASS(cmp_state, 0, "ok", false)' in files["telemetry_classes.inc"],
                 "the classes of a renamed column use the board name")
    board, expanded = gate.board_for_app(root.resolve(), (root / COLOCATION).resolve())
    columns = {c.name: c for c in expanded}
    gate.require(columns["cmp_corrected"].spec["opensensor:derived"]["from"] == ["cmp_raw_value"],
                 "a derived reference to a renamed column follows the rename")
    gate.require(columns["pms5003t_temperature_c"].module_name == "ambient_temperature_c",
                 "a renamed column keeps its module column name for resolve")
    template = gate.template_column(columns["pms5003t_temperature_c"], 1, {})
    gate.require(template["name"] == "pms5003t_temperature_c" and template["title"] == "PMS5003T air temperature"
                 and template["opensensor:title_i18n"] == PMS_RENAMES["ambient_temperature_c"]["opensensor:title_i18n"],
                 f"the template column uses the overridden name and titles, {template}")
    gate.require(template["unit"] == "Cel" and template["opensensor:procedure"] == "pms5003t",
                 "an override keeps the module unit and procedure")
    humidity = gate.template_column(columns["pms5003t_humidity_percent"], 1, {})
    gate.require(humidity["title"] == "Relative humidity", "a rename without a title keeps the module title")
    # One observed property, three procedures, on one board.
    owners = sorted(c.procedure for c in columns.values()
                    if c.spec["opensensor:property"] == "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/")
    gate.require(owners == ["pms5003t", "sen63c", "sps30"], f"PM2.5 is shared by three procedures, {owners}")
    # The gate accepts every written row, the titles and the lock, and stops
    # only at the template the board has not published.
    digest = gate.hashlib.sha256((root / COLOCATION / "telemetry_fields.inc").read_bytes()).hexdigest()
    notes = root / gate.MIGRATION
    notes.write_text(notes.read_text() + f"\n## Example co-location board\n\nNew dict `{digest}`.\n")
    rejects(lambda: gate.check(root, no_base), f"example-colocation: no published template for dict {digest}",
            "a co-location board with overrides, which passes FIELD, SEM, CLASS, titles and the lock")
    # A shipped board keeps an Arabic title on a column an override relabels.
    edit_json(COLOCATION / "board.json", lambda d: renames_of(d)[
        "ambient_temperature_c"].update({"opensensor:title_i18n": {"fr": "Temp\u00e9rature"}}))(root)
    rejects(lambda: gate.check(root, no_base), "pms5003t_temperature_c: no Arabic title",
            "an override that drops the Arabic title")
    shutil.rmtree(root)
    print("PASS overrides rename columns, rewrite references, clear the LIVE key and relabel the template", flush=True)

    # A rename that skipped the reference rewrite fails at the gate. The
    # expansion always rewrites, so the test turns the rewrite off.
    root = scratch_copy(scratch)
    board_json = colocation(root)
    rewrite = gate.rewrite_references
    gate.rewrite_references = lambda spec, renamed: dict(spec)
    try:
        rejects(lambda: gate.write_board(root, board_json), "a reference still names renamed column sensor_status",
                "a renamed column whose references were not rewritten")
    finally:
        gate.rewrite_references = rewrite
    shutil.rmtree(root)
    print("PASS rejects a reference left on the module name of a renamed column", flush=True)

    def refused(change, expected: str, mutation: str) -> None:
        root = scratch_copy(scratch)
        board_json = colocation(root, change)
        rejects(lambda: gate.write_board(root, board_json), expected, mutation)
        gate.require(not any((root / COLOCATION / n).exists() for n in gate.NEW_BOARD_FILES),
                     f"{mutation} wrote no file")
        shutil.rmtree(root)
        print(f"PASS rejects {mutation}", flush=True)

    refused(lambda d: segment(d, "sen63c", "core").update(overrides={"sen6x_nc05_per_cm3": {"title": "Counts"}}),
            "sen6x_nc05_per_cm3, which is not a column of the segment",
            "an override of a column of another segment")
    refused(lambda d: renames_of(d).update(nope={"title": "x"}), "nope, which is not a column of the segment",
            "an override of an unknown column")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(live_key="t"), "LIVE key repeats",
            "a renamed column that keeps the LIVE key of the column it clashes with")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(live_key="als"), "LIVE key als",
            "a renamed column taking a LIVE key another board gives another column")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="sps30_pm1_ug_m3"), "column name repeats",
            "a rename to a name another module uses on the board")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="pm1_cf1_ug_m3"), "a column name of module pms5003t",
            "a rename to a column name of its own module")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="ambient_temperature_c"), "to its own name",
            "a rename to its own name")
    refused(lambda d: renames_of(d).pop("relative_humidity_percent"), "column name repeats",
            "two modules giving one column name without an override")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(unit="K"), "schema", "an override of the unit")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(firmware={"decimals": 2}), "schema",
            "an override of a firmware member")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="Temp-C"), "schema", "a renamed column with a bad name")
    # The schema pattern lets these through, and each is an enumerator of
    # enum Field that breaks the board build.
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="for"), "renames ambient_temperature_c: 'for' is not a C++ identifier",
            "a rename to a C++ keyword")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="field_count"), "renames ambient_temperature_c: 'field_count' is reserved",
            "a rename to field_count, the last enumerator of enum Field")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="apply_clock"), "renames ambient_temperature_c: 'apply_clock' is reserved",
            "a rename to a function telemetry_contract.h declares")
    # Macros come from tools/fixtures/reserved_macros, which the board builds
    # write and check. With the board flags (picolibc) math_errhandling and
    # st_mtime break the enum, and quad silently becomes quad_t.
    for macro in ("stdout", "math_errhandling", "st_mtime", "quad"):
        refused(lambda d, macro=macro: renames_of(d)["ambient_temperature_c"].update(name=macro),
                f"example-colocation column: '{macro}' is reserved", f"a rename to the toolchain macro {macro}")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="pms5003t__temperature_c"),
            "renames ambient_temperature_c: 'pms5003t__temperature_c' is not a C++ identifier", "a rename with a double underscore")
    # The schema takes 64 letters, the firmware reader 63 (#292).
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(name="t" * 64),
            "example-colocation column: '" + "t" * 64 + "' has 64 letters, the firmware reader takes 63 "
            "(firmware/common/src/parquet_reader.h), shorten it in the overrides of segment pms5003t.core in board.json",
            "a rename to 64 letters")
    refused(lambda d: renames_of(d)["ambient_temperature_c"].update(live_key="T!"), "schema", "an override with a bad LIVE key")
    refused(lambda d: renames_of(d).update(pm1_cf1_ug_m3={}), "schema", "an empty override")
    refused(lambda d: segment(d, "sps30", "core").update(overrides={}), "schema", "an empty overrides object")
    refused(lambda d: segment(d, "sps30", "core").update(overrides={"sps30_status": {"title": ""}}), "schema",
            "an override with an empty title")
    refused(lambda d: segment(d, "system", "head").update(overrides={"boot_id": {"title": "Boot"}}), "schema",
            "an override on a system segment at the schema")

    # A new column goes to the shared list first (decision 0008).
    root = scratch_copy(scratch)
    board_json = colocation(root, listed=False)
    rejects(lambda: gate.write_board(root, board_json), "no field_id in tools/stac_opensensor/registry/columns.json. "
            "Add the column to registry/columns.json", "a new board with a column outside the shared list")
    gate.require(not any((root / COLOCATION / n).exists() for n in gate.NEW_BOARD_FILES), "a refused board wrote no file")
    shutil.rmtree(root)
    print("PASS rejects a new board with a column outside the shared list", flush=True)

    # The gate refuses a system override on its own too, past the schema.
    root = scratch_copy(scratch)
    colocation(root)
    board, _ = gate.board_for_app(root.resolve(), (root / COLOCATION).resolve())
    common = gate.common_modules(root.resolve(), gate.validators(root.resolve()))
    segment(board.manifest, "system", "head")["overrides"] = {"boot_id": {"name": "board_boot_id"}}
    rejects(lambda: gate.expand(board, common), "system.head: a system segment takes no overrides",
            "an override on a system segment at the gate")
    shutil.rmtree(root)
    print("PASS rejects an override on a system segment at the gate", flush=True)

    # The example boards go through the same names rule (the weather example
    # relabels its BME280 temperature, here it also renames it).
    mutate(scratch, edit_json(gate.EXAMPLES / "weather.board.json", lambda d: segment(d, "bme280", "core")[
        "overrides"]["air_temperature_c"].update(name="field_count")), "renames air_temperature_c: 'field_count' is reserved",
           "an example board renaming a column to field_count")

    # A function the board code declares or calls unqualified is reserved for
    # every column of that board, renamed or not. A member call is not.
    def board_code(text: str, name: str = "main.cpp"):
        def change(root: Path) -> None:
            (root / COLOCATION).mkdir(parents=True, exist_ok=True)
            (root / COLOCATION / name).write_text(text)
        return change

    for text, mutation in (("static int pms5003t_humidity_percent(int x) { return x; }\n",
                            "a rename to a function the board code declares"),
                           ("void collect() { cmp_corrected(1); }\n",
                            "a module column named like a function the board code calls")):
        root = scratch_copy(scratch)
        board_code(text)(root)
        board_json = colocation(root)
        expected = "pms5003t_humidity_percent' is reserved" if "pms5003t" in text else "cmp_corrected' is reserved"
        rejects(lambda: gate.write_board(root, board_json), expected, mutation)
        shutil.rmtree(root)
        print(f"PASS rejects {mutation}", flush=True)
    root = scratch_copy(scratch)
    board_code('void collect(Row &row) {\n  row.cmp_corrected(1); // cmp_state()\n  puts("pms5003t_humidity_percent()");\n}\n')(root)
    board_json = colocation(root)
    gate.write_board(root, board_json)
    shutil.rmtree(root)
    print("PASS accepts a column named like a member call, a comment or a string", flush=True)
    # The scan fails closed when a contract header no longer names the
    # functions CONTRACT_NAMES lists, even when another board file calls them.
    root = scratch_copy(scratch)
    board_code("void collect() { " + " ".join(f"{n}();" for n in sorted(gate.CONTRACT_FUNCTIONS)) + " }\n")(root)
    board_code("enum Field { field_count };\ninline void prepare_columns() {}\n", gate.CONTRACT_HEADER)(root)
    board_json = colocation(root)
    rejects(lambda: gate.write_board(root, board_json), "update CONTRACT_NAMES",
            "a contract header the reserved names scan does not match")
    shutil.rmtree(root)
    print("PASS rejects a contract header the reserved names scan does not match", flush=True)

    # Host C++ that opens namespace telemetry::contract, such as the host
    # contract tests, reserves its own functions. Host code without the
    # using-directive does not.
    def host_code(text: str, name: str):
        def change(root: Path) -> None:
            (root / gate.HOST_CODE).mkdir(parents=True, exist_ok=True)
            (root / gate.HOST_CODE / name).write_text(text)
        return change

    root = scratch_copy(scratch)
    host_code("using namespace telemetry::contract;\nbool sink(int x) { return x != 0; }\n",
              "test_example_contract.cpp")(root)
    host_code("bool cmp_corrected(int x) { return x != 0; }\n", "test_other.cpp")(root)
    board_json = colocation(root, lambda d: renames_of(d)["ambient_temperature_c"].update(name="sink"))
    rejects(lambda: gate.write_board(root, board_json), "'sink' is reserved",
            "a rename to a function a host contract test declares")
    shutil.rmtree(root)
    print("PASS rejects a rename to a function a host contract test declares", flush=True)

    # Each shipped board with a telemetry_contract.h needs its macro file,
    # and a macro file is a sorted list of names.
    root = scratch_copy(scratch)
    shutil.copy(ROOT / CORES3 / gate.CONTRACT_HEADER, root / CORES3 / gate.CONTRACT_HEADER)
    (root / gate.RESERVED_MACROS / "m5stack-cores3.txt").unlink()
    rejects(lambda: gate.reserved_macros(root), "m5stack-cores3.txt is missing", "a board without its macro file")
    (root / gate.RESERVED_MACROS / "m5stack-cores3.txt").write_text("stdout\nerrno\n")
    rejects(lambda: gate.reserved_macros(root), "not a sorted list", "an unsorted macro file")
    shutil.rmtree(root)
    print("PASS rejects a missing or unsorted macro file", flush=True)

    # The writer runs each app translation unit with its own compiler and
    # flags plus -dM -E, keeps lower case names without __, and check fails
    # once the file differs. A fake compiler stands in for xtensa g++ and
    # refuses -o and -c, so the flags must be stripped.
    root = scratch_copy(scratch)
    colocation(root)
    app = root / COLOCATION
    (app / "main.cpp").write_text("int main() { return 0; }\n")
    build = root / "build"
    build.mkdir()
    compiler = build / "fakecc"
    compiler.write_text("#!/bin/sh\n"
                        "for a in \"$@\"; do case \"$a\" in -o|-c) exit 3;; esac; done\n"
                        "case \"$*\" in *--version*) echo 'fakecc (test) 1.0'; exit 0;; esac\n"
                        "case \"$*\" in *'-DBOARD=1'*'-dM -E'*) printf '%s\\n' '#define signgam (*__signgam())' "
                        "'#define quad quad_t' '#define max(a, b) a' '#define __hidden 1' '#define _Upper 1' "
                        "'#define kUpper 1' '#define a__b 1'; exit 0;; esac\n"
                        "exit 4\n")
    compiler.chmod(0o755)
    (build / "compile_commands.json").write_text(json.dumps([
        {"directory": str(build), "file": str(app / "main.cpp"), "output": "main.o",
         "command": f"{compiler} -DBOARD=1 -o main.o -c {app / 'main.cpp'}"},
        {"directory": str(build), "file": str(root / "elsewhere.cpp"), "output": "x.o",
         "command": "/nonexistent/cc -c elsewhere.cpp"}]))
    print(gate.reserved_macros_mode(root, "write", app, build), flush=True)
    written = (root / gate.RESERVED_MACROS / "example-colocation.txt").read_text()
    gate.require(gate.macro_lines(root / gate.RESERVED_MACROS / "example-colocation.txt") == ["max", "quad", "signgam"],
                 f"the writer keeps lower case names without __, {written}")
    gate.require("# Compiler fakecc (test) 1.0" in written and str(root) not in written,
                 "the file names the compiler and no checkout path")
    print(gate.reserved_macros_mode(root, "check", app, build), flush=True)
    rejects(lambda: gate.write_board(root, colocation(root, lambda d: renames_of(d)["ambient_temperature_c"].update(
        name="signgam"))), "'signgam' is reserved", "a rename to a macro of a generated file")
    (root / gate.RESERVED_MACROS / "example-colocation.txt").write_text(written.replace("signgam\n", ""))
    rejects(lambda: gate.reserved_macros_mode(root, "check", app, build), "is stale", "a stale macro file")
    (app / "main.cpp").rename(app / "main.txt")
    (build / "compile_commands.json").write_text("[]")
    rejects(lambda: gate.board_macros(root, app, build), "no translation unit", "a build without the app")
    shutil.rmtree(root)
    print("PASS writes and checks the reserved macro file from a build", flush=True)


def main() -> None:
    results, examples, headers = gate.check()
    for r in results:
        print(f"PASS {r.board} {r.columns} columns in {r.segments} segments, dict {r.dict}", flush=True)
    gate.require(len(headers) > 0, "the gate checks generated module headers")
    print(f"PASS {len(headers)} generated module headers", flush=True)
    for line in examples:
        print(f"PASS example {line}", flush=True)

    # setup_v, as the phone computes it. SHA-256 of the empty string starts
    # e3 b0 c4 42, so the empty list proves the top bit is cleared.
    gate.require(gate.setup_v([]) == 0x63B0C442, f"setup_v of no step is {gate.setup_v([]):#x}")
    for path in sorted(ROOT.glob(gate.BOARD_GLOB)):
        steps = [s["id"] for s in read(path).get("setup", [])]
        value = gate.setup_v(steps)
        gate.require(1 <= value <= 0x7FFFFFFF, f"{path.parent.name} setup_v {value} out of range")
        print(f"PASS {path.parent.parent.name} setup_v {value} ({value:#010x}) over {steps}", flush=True)

    board = CORES3 / "board.json"
    lock = CORES3 / gate.LOCK
    today = read(ROOT / lock)

    with tempfile.TemporaryDirectory(prefix="plugin-contract-") as temporary:
        scratch = Path(temporary)
        root = scratch_copy(scratch)
        gate.check(root, no_base)
        gate.check(root, cores3_base(today))
        shutil.rmtree(root)
        print("PASS the scratch copy passes, so each rejection below comes from its mutation", flush=True)

        # The manifests reproduce the board files byte for byte.
        mutate(scratch, edit_json(IMU, lambda d: column(d, "core", "accel_x_g")["firmware"].update(decimals=4)),
               "FIELD row", "a decimals change in a manifest")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3")["firmware"].update(
            live_key="x1")), "FIELD row", "a LIVE key change in a manifest")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l")["firmware"].update(
            validity="always")), "FIELD row", "a validity change in a manifest")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(
            {"opensensor:plausible_range": [0, 999]})), "SEM row", "a plausible range change")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(
            {"opensensor:aggregate": "maximum"})), "SEM row", "an aggregate change")
        mutate(scratch, edit_json(PMSA003, lambda d: d.update(model="PMS5003")), "SEM row",
               "a module model change")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "sensor_status")["classification:classes"][1]
                                  .update(name="warm")), "sensor_status", "a class name change")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "sensor_status")["classification:classes"][0]
                                  .update(value=99)), "class values ascending", "a class value out of order")
        mutate(scratch, edit_json(PMSA003, lambda d: d.update(vendor='Plan"tower')), "needs escaping",
               "a string the .inc cannot spell")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(
            {"opensensor:valid_when": {"column": "sensor_status", "finite": True}})), "finite gate must name",
               "a finite gate on another column")
        mutate(scratch, edit_json(board, lambda d: d["segments"].insert(2, d["segments"].pop(3))),
               "FIELD row", "a segment reorder")
        mutate(scratch, edit_json(board, lambda d: d["segments"].pop()), "columns differ from its rows",
               "a removed last segment")
        mutate(scratch, edit_json(board, lambda d: d.update(title="Other")), "title differs", "a title change")
        mutate(scratch, edit_json(board, lambda d: d.update(sample_interval_s=5)), "sample_interval_s differs", "a sample interval change")
        mutate(scratch, edit_json(WAVESHARE / "board.json", lambda d: d.pop("class_subsets")),
               "time_source", "a dropped class subset")
        mutate(scratch, edit_json(WAVESHARE / "board.json", lambda d: d.update(
            class_subsets={"time_source": ["none", "gps"]})), "class_subsets names a class",
               "a class subset naming an unknown class")

        # Schema rules.
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(
            {"opensensor:field_id": 12})), "schema", "a field_id in a manifest")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(type="int64")),
               "schema", "a template type in a manifest")
        mutate(scratch, edit_json(PMSA003, lambda d: d.update(id="PMS-A003")), "schema", "a bad module id")
        mutate(scratch, edit_json(IMU, lambda d: column(d, "core", "accel_x_g")["firmware"].update(decimals=10)),
               "schema", "decimals over 9")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(colour="red")),
               "schema", "an unknown column member")
        mutate(scratch, edit_json(PMSA003, lambda d: d.pop("procedure")), "schema", "a module without procedure")
        mutate(scratch, edit_json(board, lambda d: d.update(board="M5 CoreS3")), "schema", "a bad board slug")
        mutate(scratch, edit_json(lock, lambda d: d["releases"][0].update(dict="nope")), "schema",
               "a lock dict that is not a digest")

        # Cross rules.
        mutate(scratch, edit_json(board, lambda d: d["segments"].append({"module": "nope", "segment": "core"})),
               "unknown module", "an unknown module")
        mutate(scratch, edit_json(board, lambda d: d["segments"].append({"module": "pmsa003", "segment": "nope"})),
               "unknown segment", "an unknown segment")
        mutate(scratch, edit_json(board, lambda d: d["segments"].append({"module": "system", "segment": "head"})),
               "segment system.head repeats", "a repeated segment")
        mutate(scratch, edit_json(board, lambda d: d["local_modules"].append("../../../common/x/module.json")),
               "does not match", "a local module outside the board app")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(name="particles_gt05_per_01l")),
               "column name repeats", "a duplicate column in a module")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt05_per_01l")["firmware"].update(
            live_key="bat")), "LIVE key repeats", "a LIVE key repeat on one board")
        mutate(scratch, edit_json(SPS30, lambda d: column(d, "core", "sps30_pm1_ug_m3")["firmware"]
                                  .update(live_key="imu_t")), "LIVE key imu_t", "a LIVE key naming two columns")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(
            {"opensensor:property": column(d, "core", "pm25_cf1_ug_m3")["opensensor:property"]})),
               "repeats on the board for one procedure", "two columns of one procedure sharing a property")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l")["firmware"].update(
            decimals=2)), "decimals on a non Float", "decimals on an integer column")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(
            {"opensensor:valid_when": {"column": "nope", "equals": 2}})), "valid_when names an unknown",
               "a valid_when on an unknown column")
        # The longest name of a board has 33 letters. The limit comes from the
        # checked root, 33 passes and 32 does not.
        root = scratch_copy(scratch)
        replace_text(gate.READER, "kMaxNameLength = 64;", "kMaxNameLength = 34;")(root)
        gate.check(root, no_base)
        shutil.rmtree(root)
        mutate(scratch, replace_text(gate.READER, "kMaxNameLength = 64;", "kMaxNameLength = 33;"),
               "'battery_charge_rate_percent_per_h' has 33 letters, the firmware reader takes 32 "
               "(firmware/common/src/parquet_reader.h), shorten it in module max17048, or give it a shorter name in "
               "the overrides of segment max17048.core in board.json",
               "a column name longer than the reader of the checked root takes")

        # A system segment takes no overrides, so the message ends at the module.
        root = scratch_copy(scratch)
        replace_text(gate.READER, "kMaxNameLength = 64;", "kMaxNameLength = 14;")(root)
        try:
            gate.check(root, no_base)
        except AssertionError as error:
            gate.require(str(error).endswith("'event_time_utc_us' has 17 letters, the firmware reader takes 13 "
                                             "(firmware/common/src/parquet_reader.h), shorten it in module system"),
                         f"the advice for a long system column, {error}")
        else:
            raise AssertionError("a system column name that is too long must fail")
        shutil.rmtree(root)
        print("PASS rejects a long system column name and names only the module", flush=True)
        mutate(scratch, replace_text(gate.WRITER, "kColumnCeiling = 128;", "kColumnCeiling = 40;"),
               "OS_COLUMN_CEILING differs", "a column ceiling CMake does not know")

        def lower_ceiling(r: Path) -> None:
            replace_text(gate.WRITER, "kColumnCeiling = 128;", "kColumnCeiling = 40;")(r)
            replace_text(gate.COLUMN_LIMIT, "OS_COLUMN_CEILING 128)", "OS_COLUMN_CEILING 40)")(r)

        mutate(scratch, lower_ceiling, "over the 40 the writer accepts", "the column cap")
        mutate(scratch, replace_text(board.parent.parent / "CMakeLists.txt", "os_set_column_limit(", "# ("),
               "os_set_column_limit", "a board project without its column limit")
        mutate(scratch, lambda r: (r / board).unlink(), "has a board.json", "a board app without board.json")

        # Display hints and the setup manifest (#184).
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "sensor_status").update(title="Other")),
               "template column", "a column title change")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "sensor_status")["classification:classes"][4]
                                  .update(title="Good")), "template column", "a class title change")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(
            {"opensensor:decimals": 1})), "template column", "authored decimals the template lacks")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(
            {"opensensor:decimals": 10})), "schema", "authored decimals over 9")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(
            {"opensensor:group": "weather"})), "schema", "a group outside the vocabulary")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "particles_gt03_per_01l").update(
            {"classification:bitfields": [{"offset": 0, "length": 1, "classes": [{"value": 1, "name": "set"}]}]})),
               "bit fields on a non", "bit fields on a column that is not a bitmask")
        mutate(scratch, edit_json(SEN63C, lambda d: column(d, "core", "sensor_flags")["classification:bitfields"]
                                  [1].update(offset=4)), "bit fields overlap", "overlapping bit fields")
        mutate(scratch, edit_json(SEN63C, lambda d: column(d, "core", "sensor_flags")["classification:bitfields"]
                                  [2].update(offset=40)), "outside Int32", "a bit field outside the column type")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm25_ug_m3").update(
            {"opensensor:scale": "who-2021-pm10x"})), "is not in", "a scale the registry does not hold")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_ug_m3").update(
            {"opensensor:scale": "who-2021-pm25"})), "template column", "a new scale on a column")
        mutate(scratch, edit_json(board, lambda d: d.update(primary="sensor_status")), "not a physicalMeasurement",
               "a primary that is not a measurement")
        mutate(scratch, edit_json(board, lambda d: d.update(primary="pm10_ug_m3")), "primary differs",
               "a primary change")
        mutate(scratch, edit_json(board, lambda d: d.pop("primary")), "no primary metric", "a board without a primary")
        mutate(scratch, edit_json(IMU, lambda d: column(d, "core", "accel_x_g").pop("opensensor:title_i18n")),
               "no Arabic title", "a column without an Arabic title")
        mutate(scratch, edit_json(PMSA003, lambda d: column(d, "core", "pm1_cf1_ug_m3").update(unit="ug/m\u00b3")),
               "not a plain ASCII UCUM code", "a superscript in a unit")
        mutate(scratch, edit_json(board, lambda d: d["setup"].reverse()), "firmware setup differs",
               "a setup reorder")
        mutate(scratch, edit_json(board, lambda d: d["settings"].pop()), "firmware settings differs",
               "a removed settings section")
        mutate(scratch, edit_json(board, lambda d: d["setup"].append({"id": "find"})), "schema",
               "an app owned step")
        mutate(scratch, edit_json(board, lambda d: d["setup"].append({"id": "wifi"})), "setup id repeats",
               "a repeated step")
        mutate(scratch, edit_json(board, lambda d: d["settings"].append({"id": "name"})), "not a settings section",
               "a setup only step in settings")
        mutate(scratch, edit_json(board, lambda d: d["setup"].append({"id": "sensor"})), "not a setup step",
               "a settings only section in setup")
        mutate(scratch, edit_json(board, lambda d: d["setup"].append({"id": "panel"})), "lists no keys",
               "a board step without keys")
        panel = {"type": "enum", "values": ["light", "dark"], "applies": "immediately", "page": 7, "label": "Theme"}
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.theme": panel},
                                                            settings=[*d["settings"], {"id": "panel", "keys": ["panel.theme"]}])),
               "has no label", "a board section without a label")
        mutate(scratch, edit_json(board, lambda d: d["settings"][0].update(label="")), "schema", "an empty step label")
        mutate(scratch, edit_json(board, lambda d: d["setup"][0].update(label_i18n={"AR": "x"})), "schema",
               "a step label translation keyed by an upper case tag")
        mutate(scratch, edit_json(board, lambda d: d["settings"][0].update(label="Place")), "firmware settings differs",
               "a section label the template lacks")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.theme": panel},
                                                            settings=[{**s, "keys": ["panel.theme"]} for s in d["settings"]])),
               "lists keys", "an app step with keys")
        mutate(scratch, edit_json(board, lambda d: d["settings"].append({"id": "panel", "label": "Display", "keys": ["panel.theme"]})),
               "undeclared keys", "a step naming an undeclared key")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.theme": panel})), "in no setup step",
               "a key no step shows")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.pin": dict(panel)},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.pin"]}])),
               "looks like a secret", "a secret key name")
        mutate(scratch, edit_json(board, lambda d: d.update(
            config_keys={"panel.display": panel, "panel.display.x": panel},
            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.display", "panel.display.x"]}])),
               "dotted prefix", "a key that is a dotted prefix of another")
        deep = "panel.a.b.c.d"
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={deep: panel},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": [deep]}])),
               "more than 4 dotted parts", "a key of 5 dotted parts")
        long_key = "panel." + "a" * 43
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={long_key: panel},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": [long_key]}])),
               "schema", "a key of 49 bytes")
        for prefix in ("ble", "wifi", "lan", "ntp", "location", "thing", "owner", "sensor"):
            mutate(scratch, edit_json(board, lambda d, k=f"{prefix}.theme": d.update(
                config_keys={k: panel}, settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": [k]}])),
                   "schema", f"a key under the reserved prefix {prefix}.")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.theme": {**panel, "page": 6}},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.theme"]}])),
               "schema", "a key on another page")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.sleep": {**panel, "type": "integer"}},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.sleep"]}])),
               "schema", "an integer key without a range")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.clean": {**panel, "applies": "action"}},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.clean"]}])),
               "schema", "an action that is not a boolean")
        mutate(scratch, edit_json(board, lambda d: d.update(config_keys={"panel.theme": panel},
                                                            settings=[*d["settings"], {"id": "panel", "label": "Display", "keys": ["panel.theme"]}])),
               "firmware settings differs", "a new board key the template lacks")

        # The lock.
        mutate(scratch, replace_text(CORES3 / "telemetry_fields.inc", "// FIELD(", "//  FIELD("),
               "telemetry_fields.inc is", "a comment only edit of telemetry_fields.inc")
        mutate(scratch, lambda r: (r / lock).unlink(), "missing shipped.lock", "a missing lock")

        def edit_newest_hash(lock: dict) -> None:
            # The newest release starts a new table, so no rule compares it
            # with the one before and the manifest check is reached.
            lock["releases"][-1]["segments"][0].update(sha256="0" * 64)

        mutate(scratch, edit_json(lock, edit_newest_hash), "segments differ from the board manifest",
               "an edited segment hash")
        mutate(scratch, edit_json(lock, lambda d: d["releases"][-1]["segments"].pop()), "do not add up",
               "a removed lock segment")
        mutate(scratch, edit_json(lock, lambda d: d["releases"][-1]["segments"].insert(
            0, d["releases"][-1]["segments"].pop(1))), "not contiguous", "a reordered lock segment")
        mutate(scratch, with_history(lambda d: d["releases"][0].update(dict="1" * 64)), "never names dict",
               "a release the migration notes never name")

        root = scratch_copy(scratch)
        with_history()(root)
        results, _, _ = gate.check(root, cores3_base({"board": "m5stack-cores3", "releases": [older_release(today)]}))
        gate.require(results[0].dict == today["releases"][-1]["dict"], "the newest release is today's")
        shutil.rmtree(root)
        print("PASS accepts a release that appends to an older one", flush=True)

        def reorder_older(lock: dict) -> None:
            older = lock["releases"][0]["segments"]
            older[1], older[2] = older[2], older[1]
            older[1]["first"] = 1 + older[0]["rows"]
            older[2]["first"] = older[1]["first"] + older[1]["rows"]

        mutate(scratch, with_history(reorder_older), "reorders, removes or edits",
               "a newer release that reorders a shipped segment")
        mutate(scratch, with_history(lambda d: d["releases"][0]["segments"][2].update(sha256="2" * 64)),
               "reorders, removes or edits", "a newer release that edits a shipped segment")
        # A baseline release may edit a shipped segment only with its migration entry.
        heading = "Test baseline (plugin contract test)"

        def listed(lock: dict, index: int) -> dict:
            segment = lock["releases"][0]["segments"][index]
            return {"module": segment["module"], "segment": segment["segment"]}

        def baseline(lock: dict) -> None:
            lock["releases"][0]["segments"][2].update(sha256="2" * 64)
            lock["releases"][1]["baseline"] = {"reason": "an owner approved edit", "migration": heading,
                                               "segments": [listed(lock, 2)]}

        def also(change):
            def apply(lock: dict) -> None:
                baseline(lock)
                change(lock)
            return apply

        def note(body: str):
            def apply(root: Path) -> None:
                path = root / gate.MIGRATION
                text = path.read_text()
                first = text.index("\n## ") + 1
                path.write_text(text[:first] + f"## {heading}\n\n{body}\n\n" + text[first:])
            return apply

        def both(*edits):
            return lambda root: [edit(root) for edit in edits]

        mutate(scratch, with_history(baseline), "names no", "a baseline release with no migration entry")
        mutate(scratch, both(with_history(baseline), note("No dict named here.")), "never names its dict",
               "a baseline whose migration entry never names its dict")
        mutate(scratch, with_history(lambda d: d["releases"][0].update(
            baseline={"reason": "x", "migration": heading, "segments": [listed(d, 2)]})), "cannot be a baseline",
               "a first release baseline")
        named = note(f"New dict `{today['releases'][-1]['dict']}`.")
        root = scratch_copy(scratch)
        both(with_history(baseline), named)(root)
        gate.check(root, no_base)
        shutil.rmtree(root)
        print("PASS accepts a baseline release that edits a listed shipped segment", flush=True)

        # A baseline is per segment. Every shipped segment it does not list keeps the old rule.
        mutate(scratch, both(with_history(also(lambda d: d["releases"][0]["segments"][1].update(sha256="4" * 64))),
                             named), "which its baseline does not list",
               "a baseline that also edits a shipped segment it does not list")
        mutate(scratch, both(with_history(also(lambda d: d["releases"][1]["baseline"]["segments"].append(
            listed(d, 0)))), named), "which is not a shipped segment it edits",
               "a baseline that lists a shipped segment it leaves alone")
        mutate(scratch, both(with_history(also(lambda d: d["releases"][1]["baseline"]["segments"].append(
            {"module": "nope", "segment": "core"}))), named), "which is not a shipped segment it edits",
               "a baseline that lists a segment never shipped")
        mutate(scratch, both(with_history(also(lambda d: d["releases"][1]["baseline"].pop("segments"))), named),
               "segments", "a baseline with no segment list")

        def swap_shipped(lock: dict) -> None:
            newer = lock["releases"][1]["segments"]
            newer[0], newer[1] = newer[1], newer[0]
            newer[0]["first"], newer[1]["first"] = 1, 1 + newer[0]["rows"]
            lock["releases"][1]["baseline"]["segments"] = [listed(lock, 2), listed(lock, 0), listed(lock, 1)]

        mutate(scratch, both(with_history(also(swap_shipped)), named), "reorders or removes a shipped segment",
               "a baseline that reorders shipped segments")
        # The probe from the #126 review. The real Waveshare baseline lists the
        # two MAX17048 segments, so an edit to pms5003t core fails.
        mutate(scratch, edit_json(WAVESHARE / gate.LOCK, lambda d: next(
            s for s in d["releases"][0]["segments"] if (s["module"], s["segment"]) == ("pms5003t", "core")).update(
                sha256="5" * 64)), "edits shipped segment pms5003t/core",
               "a Waveshare baseline edit to pms5003t core, which it does not list")

        # The heading must start a line. A ### subheading of the same text is not the entry.
        def subheading(root: Path) -> None:
            path = root / gate.MIGRATION
            text = path.read_text()
            first = text.index("\n## ") + 1
            path.write_text(text[:first] + f"### {heading}\n\nNew dict `{today['releases'][-1]['dict']}`.\n\n"
                            + text[first:])

        mutate(scratch, both(with_history(baseline), subheading), "names no",
               "a baseline whose heading is only a ### subheading")

        # A restart starts a new table for an accepted record (decision 0008).
        # The real locks have one. Without it the same release is refused.
        def newest(change):
            return edit_json(lock, lambda d: change(d["releases"][-1]))

        mutate(scratch, newest(lambda n: n.pop("restart")), "reorders, removes or edits a shipped segment",
               "a new table with no restart")
        mutate(scratch, newest(lambda n: n["restart"].update(decision="0099-nothing.md")), "names no record",
               "a restart whose record does not exist")
        mutate(scratch, replace_text(RECORD, "Accepted", "Proposed"), "is not accepted",
               "a restart whose record is not accepted")
        # The record covers the four restarts it names, each once.
        mutate(scratch, edit_json(lock, lambda d: d["releases"].append({**d["releases"][-1], "dict": "7" * 64})),
               "again", "a second restart for the same record")
        mutate(scratch, replace_text(RECORD, today["releases"][-1]["dict"], "7" * 64), "never names the dict",
               "a restart whose record is about other dicts")
        mutate(scratch, newest(lambda n: n["restart"].update(migration="No such heading")), "names no",
               "a restart with no migration entry")
        mutate(scratch, newest(lambda n: n["restart"].pop("decision")), "schema", "a restart that names no record")
        mutate(scratch, newest(lambda n: n.update(baseline={"reason": "x", "migration": heading, "segments": [
            {"module": "pmsa003", "segment": "core"}]})), "schema", "a release that is a baseline and a restart")
        mutate(scratch, edit_json(lock, lambda d: d.update(releases=d["releases"][-1:])),
               "first release cannot be a restart", "a first release restart")

        # The shared column list (decision 0008). A file on a card keeps its
        # ids for ever, so the list only grows.
        column_ids = read(ROOT / gate.COLUMNS)["columns"]
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"].pop("light_ch0_raw")),
               "light_ch0_raw: no field_id in", "a board column with no id")
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"]["light_ch1_raw"].update(
            field_id=d["columns"]["light_ch0_raw"]["field_id"])), "repeats, light_ch0_raw and light_ch1_raw",
               "a repeated field id")
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"]["light_ch0_raw"].update(field_id=1000)),
               "not 1 to 999", "a field id in the range of the tools")
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"]["light_ch0_raw"].update(field_id=900)),
               "an old column never changes", "a changed field id", base=columns_base())
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"]["sequence"].update(type="int64")),
               "an old column never changes", "a changed column type", base=columns_base())
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"].pop("light_ch0_raw")),
               "a column is never removed", "a removed column", base=columns_base())
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["columns"]["sequence"].update(type="int64")),
               "sequence differs from", "a column of another type than the list")
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["boards"]["m5stack-cores3"].remove("vbus_mv")),
               "not in the list ['vbus_mv']", "a board column its rows in the list do not have")
        mutate(scratch, edit_json(gate.COLUMNS, lambda d: d["boards"]["m5stack-cores3"].append("co2_ppm")),
               "missing here ['co2_ppm']", "a row of the list the board does not have")
        mutate(scratch, replace_text(gate.COLUMN_IDS, '{"sequence", 3}', '{"sequence", 4}'),
               "column_ids.h: stale", "a hand edited column_ids.h")
        root = scratch_copy(scratch)
        edit_json(gate.COLUMNS, lambda d: d["columns"].update(new_thing={
            "field_id": 900, "type": "float", "unit": "1", "property": "urn:walkthru-earth:property:new_thing"}))(root)
        (root / gate.COLUMN_IDS).write_text(gate.column_ids_header(read(root / gate.COLUMNS)))
        gate.check(root, columns_base())
        shutil.rmtree(root)
        print("PASS accepts a new column at the end of the shared list", flush=True)

        # A FIELD whose name is not in the list does not compile, with the name
        # of the check in the error.
        unit = scratch / "field_id.cpp"
        compile_it = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                      "-I", str(ROOT / "firmware/common/src"), str(unit)]
        for name, good in (("boot_id", True), ("boot_id_hi", False), ("", False)):
            unit.write_text(f'#include <column_ids.h>\nconstexpr auto kId = opensensor::columns::field_id("{name}");\n'
                            f"static_assert(kId == {column_ids['boot_id']['field_id']});\n")
            result = subprocess.run(compile_it, capture_output=True, text=True)
            gate.require((result.returncode == 0) == good, f"field_id({name!r}) compiles is {not good}, {result.stderr}")
            gate.require(good or "column_is_not_in_registry_columns_json" in result.stderr, result.stderr)
        print("PASS a name outside the shared list does not compile", flush=True)

        # A baseline on release 2 does not cover an edit to release 1. The base
        # lock comparison catches it.
        mutate(scratch, both(with_history(baseline), named), "release 1 differs from the base branch",
               "an edit to release 1 under a release 2 baseline",
               base=cores3_base({"board": "m5stack-cores3", "releases": [older_release(today)]}))
        mutate(scratch, with_history(lambda d: d["releases"].append(copy.deepcopy(d["releases"][0]))),
               "a dict repeats", "a dict that repeats")
        mutate(scratch, lambda r: None, "lost a release present on the base branch", "a release dropped from the base",
               base=cores3_base({"board": "m5stack-cores3", "releases": [older_release(today)] + today["releases"]}))
        edited = copy.deepcopy(today)
        edited["releases"][0]["segments"][0]["sha256"] = "3" * 64
        mutate(scratch, lambda r: None, "differs from the base branch", "a lock entry edited against the base",
               base=cores3_base(edited))
        mutate(scratch, lambda r: None, "names another board", "a base lock of another board",
               base=cores3_base({**today, "board": "other"}))

        # The generated module headers equal their manifests byte for byte (#17 step 4).
        pmsa003_header = PMSA003.parent / "pmsa003_module.h"
        imu_header = IMU.parent / "m5_imu_module.h"
        mutate(scratch, replace_text(pmsa003_header, "kStatusValid = 4;", "kStatusValid = 5;"),
               "stale generated module header", "a hand edited common module header")
        mutate(scratch, replace_text(imu_header, "\n} // namespace", "\n// local note\n} // namespace"),
               "stale generated module header", "a hand edited board local module header")
        mutate(scratch, lambda r: (r / imu_header).unlink(), "missing generated module header",
               "a deleted module header")
        mutate(scratch, edit_json(PMSA003, lambda d: d.update(init_errors=["not_found"])),
               "pmsa003_module.h: stale generated module header", "a manifest edit without a regenerated header")

        def orphan(root: Path) -> None:
            stray = root / gate.COMMON_MODULES / "gone"
            stray.mkdir()
            shutil.copy(root / pmsa003_header, stray / "gone_module.h")

        mutate(scratch, orphan, "generated module header without a module manifest",
               "a module header whose manifest was removed")

        # The write path regenerates every header, removes the orphan, and the
        # check then passes on the same tree.
        root = scratch_copy(scratch)
        edit_json(PMSA003, lambda d: d.update(init_errors=["not_found"]))(root)
        (root / imu_header).unlink()
        orphan(root)
        with contextlib.redirect_stdout(io.StringIO()) as written:
            gate.check(root, no_base, write_headers=True)
        gate.require("WROTE firmware/common/sensors/modules/pmsa003/pmsa003_module.h" in written.getvalue(),
                     f"the write path rewrote the stale header, {written.getvalue()!r}")
        gate.require(not any((root / gate.COMMON_MODULES / "gone").glob("*_module.h")),
                     "the write path removed the orphan header")
        gate.check(root, no_base)
        text = (root / pmsa003_header).read_text()
        gate.require("enum class [[nodiscard]] InitError : std::uint8_t { not_found };" in text,
                     "the regenerated header carries the new InitError")
        gate.require((root / imu_header).is_file(), "the write path restored the deleted header")
        shutil.rmtree(root)
        print("PASS the write path regenerates, removes the orphan, then the check passes", flush=True)

        # Only a file that starts with the generated preamble is ever removed
        # or overwritten. A hand written *_module.h fails in both modes and stays.
        handmade = gate.COMMON_MODULES / "handmade/handmade_module.h"

        def hand_written(root: Path) -> None:
            (root / handmade).parent.mkdir()
            (root / handmade).write_text("#pragma once\n// hand written module code\n")

        mutate(scratch, hand_written, "hand written file with the generated _module.h suffix",
               "a hand written orphan module header")
        root = scratch_copy(scratch)
        hand_written(root)
        rejects(lambda: gate.check(root, no_base, write_headers=True), "nothing removes it",
                "a hand written orphan under the write path")
        gate.require((root / handmade).read_text() == "#pragma once\n// hand written module code\n",
                     "the write path left the hand written orphan alone")
        (root / handmade).unlink()
        (root / imu_header).write_text("#pragma once\n// hand written in place of the generated header\n")
        rejects(lambda: gate.check(root, no_base, write_headers=True), "nothing overwrites it",
                "a hand written file where a generated header goes, under the write path")
        gate.require((root / imu_header).read_text().endswith("in place of the generated header\n"),
                     "the write path did not overwrite the hand written file")
        shutil.rmtree(root)
        print("PASS the write path never removes or overwrites a hand written module header", flush=True)

        # The header write path refuses a header, a module folder or a board
        # folder reached through a symlink, before it writes or removes
        # anything. The check alone still reads through the link.
        root = scratch_copy(scratch)
        outside = scratch / "outside"
        outside.mkdir()
        header = root / imu_header
        shutil.move(header, outside / header.name)
        header.symlink_to(outside / header.name)
        gate.check(root, no_base)
        kept = (outside / header.name).read_bytes()
        edit_json(IMU, lambda d: d.update(init_errors=["not_found"]))(root)
        rejects(lambda: gate.check(root, no_base, write_headers=True),
                f"{imu_header.as_posix()}: a generated module header is reached through a symlink",
                "a symlinked module header under the write path")
        gate.require((outside / header.name).read_bytes() == kept, "a refused header write left the link target alone")
        gate.require(header.is_symlink(), "a refused header write kept the link")
        shutil.rmtree(root)
        root = scratch_copy(scratch)
        edit_json(PMSA003, lambda d: d.update(init_errors=["not_found"]))(root)
        shutil.move(root / WAVESHARE, outside / "logger")
        (root / WAVESHARE).symlink_to(outside / "logger", target_is_directory=True)
        before = {p: p.read_bytes() for p in (outside / "logger").rglob("*") if p.is_file()}
        stale = (root / pmsa003_header).read_bytes()
        rejects(lambda: gate.check(root, no_base, write_headers=True),
                f"{WAVESHARE.as_posix()}: a board.json is reached through a symlink",
                "a symlinked board folder under the header write path")
        gate.require({p: p.read_bytes() for p in (outside / "logger").rglob("*") if p.is_file()} == before,
                     "a refused header write changed nothing behind the link")
        gate.require((root / pmsa003_header).read_bytes() == stale, "a refused header write wrote no other header")
        shutil.rmtree(root)
        # A common module folder or manifest linked outside the repo is
        # refused by name before any manifest is read.
        ltr553 = gate.COMMON_MODULES / "ltr553"
        for linked, target in ((ltr553, outside / "ltr553"), (PMSA003, outside / "pmsa003.module.json")):
            root = scratch_copy(scratch)
            edit_json(PMSA003, lambda d: d.update(init_errors=["not_found"]))(root)
            shutil.move(root / linked, target)
            (root / linked).symlink_to(target, target_is_directory=target.is_dir())
            before = {p: p.read_bytes() for p in outside.rglob("*") if p.is_file()}
            stale = (root / pmsa003_header).read_bytes()
            rejects(lambda: gate.check(root, no_base, write_headers=True),
                    f"{linked.as_posix()}: a common module manifest is reached through a symlink",
                    f"a symlinked common {linked.name} under the header write path")
            gate.require({p: p.read_bytes() for p in outside.rglob("*") if p.is_file()} == before,
                         "a refused header write changed nothing behind the link")
            gate.require((root / pmsa003_header).read_bytes() == stale, "a refused header write wrote no header")
            shutil.rmtree(root)
        # A header with a second hard link is refused before it is truncated,
        # and a header that became a link after the check is never followed.
        root = scratch_copy(scratch)
        shared = outside / "shared_module.h"
        shared.write_bytes((root / imu_header).read_bytes() + b"// stale\n")
        kept = shared.read_bytes()
        (root / imu_header).unlink()
        os.link(shared, root / imu_header)
        rejects(lambda: gate.check(root, no_base, write_headers=True), "with 2 hard links, write mode refuses it",
                "a hard linked module header under the write path")
        gate.require(shared.read_bytes() == kept, "a refused header write left the other hard link alone")
        (root / imu_header).unlink()
        (root / imu_header).symlink_to(shared)
        rejects(lambda: gate.write_header(root, root / imu_header, b"written\n", imu_header.as_posix()),
                "became a symlink during the run", "a header that became a symlink after the check")
        gate.require(shared.read_bytes() == kept, "a header write never follows a late link")
        # #258. A folder on the way swapped for a link after the check is
        # refused too, for a write, a remove and a new board's files, and
        # nothing lands in or leaves the folder the link points at.
        (root / imu_header).unlink()
        (root / imu_header).write_bytes(kept)
        folder = (root / imu_header).parent
        moved = outside / "swapped"
        folder.rename(moved)
        folder.symlink_to(moved, target_is_directory=True)
        before = sorted(p.name for p in moved.iterdir())
        swapped = folder.relative_to(root).as_posix()
        rejects(lambda: gate.write_header(root, root / imu_header, b"written\n", imu_header.as_posix()),
                f"{swapped}: a folder became a symlink during the run", "a header folder swapped for a link")
        rejects(lambda: gate.unlink_beneath(root, root / imu_header),
                f"{swapped}: a folder became a symlink during the run", "a removal through a swapped folder")
        rejects(lambda: gate._walk_beneath(root, root / imu_header),
                f"{swapped}: a folder became a symlink during the run", "a board folder swapped for a link")
        gate.require(sorted(p.name for p in moved.iterdir()) == before and
                     (moved / imu_header.name).read_bytes() == kept,
                     "a refused write through a swapped folder left the link target alone")
        # The same walk with no link writes and removes as before.
        folder.unlink()
        moved.rename(folder)
        gate.write_header(root, root / imu_header, b"written\n", imu_header.as_posix())
        gate.require((root / imu_header).read_bytes() == b"written\n", "a header write through the walk")
        gate.unlink_beneath(root, root / imu_header)
        gate.require(not (root / imu_header).exists(), "a remove through the walk")
        shutil.rmtree(root)
        shutil.rmtree(outside)
        print("PASS the header write path refuses a symlinked header, board folder or common module, a hard "
              "linked header and a late link, and writes nothing", flush=True)

        # The orphan scan covers a header straight under modules/ and a board
        # modules/ folder whose last local module is gone.
        def loose(root: Path) -> None:
            shutil.copy(root / pmsa003_header, root / gate.COMMON_MODULES / "loose_module.h")

        mutate(scratch, loose, "generated module header without a module manifest",
               "a generated header straight under modules/")
        root = scratch_copy(scratch).resolve()
        checks = gate.validators(root)
        common = gate.common_modules(root, checks)
        boards = [gate.load_board(root, path, checks, common) for path in sorted(root.glob(gate.BOARD_GLOB))]
        for b in boards:
            if b.directory == root / CORES3:
                b.modules.clear()  # as if board.json dropped its last local module
        modules = gate.header_modules(common, boards)
        rejects(lambda: gate.check_headers(root, modules, boards), "_module.h: generated module header "
                "without a module manifest", "a header left behind by a board's last local module")
        with contextlib.redirect_stdout(io.StringIO()) as written:
            gate.check_headers(root, modules, boards, write=True)
        gate.require(not (root / imu_header).exists() and "REMOVED" in written.getvalue(),
                     "the write path removed the header the board no longer lists")
        shutil.rmtree(root)
        print("PASS rejects then removes a header whose board dropped its last local module", flush=True)

        # A module id that names something in namespace ossensor would collide
        # with ossensor::<id> (#127 review).
        reserved = gate.reserved_ids(ROOT)
        gate.require({"detail", "resolve", "init_error", "std", "telemetry", "oslogger"} <= reserved,
                     f"reserved ids come from os_sensor_module.h, {sorted(reserved)}")

        def module_id(new: str):
            def apply(root: Path) -> None:
                old = root / gate.COMMON_MODULES / "ltr553"
                edit_json(old.relative_to(root) / "module.json", lambda d: d.update(id=new))(root)
                shutil.move(old, old.parent / new)
                (old.parent / new / "ltr553_module.h").unlink()
                text = (root / CORES3 / "board.json").read_text().replace('"ltr553"', f'"{new}"')
                (root / CORES3 / "board.json").write_text(text)
            return apply

        for name in ("detail", "resolve", "std"):
            mutate(scratch, module_id(name), f"module id {name!r} is reserved", f"a module id {name}")
        # A name os_sensor_module.h adds later is reserved with no list to edit.
        mutate(scratch, both(module_id("write_row"), replace_text(
            gate.SENSOR_GLUE, "namespace detail {", "void write_row();\nnamespace detail {")),
               "module id 'write_row' is reserved", "a module id a new ossensor function takes")
        root = scratch_copy(scratch)
        module_id("write_row")(root)
        # The renamed module changes the lock segment names, so a free id
        # gets past every manifest rule and fails at the lock.
        rejects(lambda: gate.check(root, no_base), "segments differ from the board manifest",
                "a free module id passing the reserved rule")
        shutil.rmtree(root)
        print("PASS a free module id passes the reserved rule and fails only at the lock", flush=True)

        # Write mode for a new board (#17 step 7), the section 9 weather
        # example with the example BME280 as a board local module.
        new_board = Path("firmware/esp-idf-example-weather-s3/app")

        def weather(root: Path) -> None:
            directory = root / new_board
            (directory / "modules/bme280").mkdir(parents=True)
            shutil.copy(root / gate.EXAMPLES / "bme280.module.json", directory / "modules/bme280/module.json")
            document = read(root / gate.EXAMPLES / "weather.board.json")
            document["local_modules"] = ["modules/bme280/module.json"]
            (directory / "board.json").write_text(json.dumps(document, indent=2) + "\n")
            list_columns(root, directory / "board.json")

        root = scratch_copy(scratch)
        weather(root)
        board_json = root / new_board / "board.json"
        written = gate.write_board(root, board_json)
        gate.require(written == [(new_board / n).as_posix() for n in gate.NEW_BOARD_FILES],
                     f"write mode wrote the four board files, {written}")
        files = {n: (root / new_board / n).read_bytes() for n in gate.NEW_BOARD_FILES}
        weather_lock = json.loads(files[gate.LOCK])
        digest = gate.hashlib.sha256(files["telemetry_fields.inc"]).hexdigest()
        gate.require(weather_lock["board"] == "example-weather-s3" and len(weather_lock["releases"]) == 1
                     and weather_lock["releases"][0]["dict"] == digest and "baseline" not in weather_lock["releases"][0],
                     "the first lock has one release at the written dict")
        gate.require([(s["module"], s["segment"]) for s in weather_lock["releases"][0]["segments"]] ==
                     [(s["module"], s["segment"]) for s in read(root / gate.EXAMPLES / "weather.board.json")["segments"]],
                     "the first lock lists the board segments in order")
        rows = files["telemetry_fields.inc"].decode().splitlines()
        gate.require(rows.count("FIELD(bme280_status, Int32, bme280, \"code\", always, \"\", 0)") == 1,
                     "the BME280 status FIELD row is written")
        gate.require('CLASS(bme280_status, 0, "missing", true)' in files["telemetry_classes.inc"].decode(),
                     "the BME280 status classes are written")
        # The full gate accepts every written row and the lock. Without a
        # migration entry it stops at the lock, and with one it stops only at
        # the template the new board has not published yet.
        rejects(lambda: gate.check(root, no_base), f"example-weather-s3: {gate.MIGRATION} never names dict {digest}",
                "a written board with no migration entry")
        notes = root / gate.MIGRATION
        notes.write_text(notes.read_text() + f"\n## Example weather board\n\nNew dict `{digest}`.\n")
        rejects(lambda: gate.check(root, no_base), f"example-weather-s3: no published template for dict {digest}",
                "a written board, which passes FIELD, SEM, CLASS and the lock")
        print("PASS write mode writes the weather board, and the gate accepts its rows and first lock", flush=True)

        # Once written, the board files are frozen. A second run refuses and
        # changes nothing, and an existing lock alone blocks every write.
        rejects(lambda: gate.write_board(root, board_json), "refusing to write a board file that exists",
                "a second write of the same board")
        gate.require({n: (root / new_board / n).read_bytes() for n in gate.NEW_BOARD_FILES} == files,
                     "a refused write changed no board file")
        for name in gate.NEW_BOARD_FILES:
            for other in gate.NEW_BOARD_FILES:
                (root / new_board / other).unlink(missing_ok=True)
            (root / new_board / name).write_bytes(b"kept\n")
            rejects(lambda: gate.write_board(root, board_json), f"{(new_board / name).as_posix()}. Board files",
                    f"a write over an existing {name}")
            gate.require((root / new_board / name).read_bytes() == b"kept\n", f"a refused write kept {name}")
            gate.require([n for n in gate.NEW_BOARD_FILES if (root / new_board / n).exists()] == [name],
                         f"a write refused for {name} wrote no other file")
        print("PASS write mode refuses any existing board file, an existing lock included, and writes nothing",
              flush=True)
        for name in gate.NEW_BOARD_FILES:
            (root / new_board / name).unlink(missing_ok=True)

        # A lock that appears after the exists check is still never
        # overwritten, because each file opens for exclusive create.
        render = gate.board_texts

        def racing(*args, **kwargs):
            (root / new_board / gate.LOCK).write_bytes(b"raced\n")
            return render(*args, **kwargs)

        gate.board_texts = racing
        try:
            try:
                gate.write_board(root, board_json)
            except FileExistsError:
                pass
            else:
                raise AssertionError("a lock created during the write was overwritten")
        finally:
            gate.board_texts = render
        gate.require((root / new_board / gate.LOCK).read_bytes() == b"raced\n", "a racing lock is kept")
        gate.require([n for n in gate.NEW_BOARD_FILES if (root / new_board / n).exists()] == [gate.LOCK],
                     "a failed write removed the files it created and left no partial board")
        print("PASS write mode never overwrites a lock that appears during the write and leaves no partial board",
              flush=True)
        (root / new_board / gate.LOCK).unlink()

        # Write mode takes a board manifest at firmware/esp-idf-*/*/board.json
        # only. Any other board.json in the repo is refused, nothing written.
        for elsewhere in (Path("docs/not-a-board"), Path(".")):
            (root / elsewhere).mkdir(parents=True, exist_ok=True)
            stray = read(board_json)
            stray["board"] = "example-stray"
            (root / elsewhere / "board.json").write_text(json.dumps(stray, indent=2) + "\n")
            shutil.copytree(root / new_board / "modules", root / elsewhere / "modules")
            rejects(lambda: gate.write_board(root, root / elsewhere / "board.json"), "not a board manifest",
                    f"a board.json at {elsewhere.as_posix()}")
            gate.require(not any((root / elsewhere / n).exists() for n in gate.NEW_BOARD_FILES),
                         f"a refused write at {elsewhere.as_posix()} wrote nothing")
            (root / elsewhere / "board.json").unlink()
            shutil.rmtree(root / elsewhere / "modules")
        print("PASS write mode refuses a board.json outside firmware/esp-idf-*/*/", flush=True)

        # Write mode refuses a board.json, a board folder or a board file
        # reached through a symlink at any part below the root, so a planted
        # link cannot send the four files outside the repo (#17).
        outside = scratch / "outside"
        shutil.copytree(root / new_board, outside)
        real = (root / new_board / "board.json").read_bytes()

        def nothing_written(label: str) -> None:
            for directory in (root / new_board, outside):
                gate.require(not any((directory / n).exists() or (directory / n).is_symlink()
                                     for n in gate.NEW_BOARD_FILES), f"{label} wrote no board file")

        board_json.unlink()
        board_json.symlink_to(outside / "board.json")
        rejects(lambda: gate.write_board(root, board_json),
                f"{(new_board / 'board.json').as_posix()}: the board.json is reached through a symlink",
                "a symlinked board.json")
        nothing_written("a refused symlinked board.json")
        board_json.unlink()
        board_json.write_bytes(real)
        linked = Path("firmware/esp-idf-example-linked/app")
        (root / linked).parent.mkdir()
        (root / linked).symlink_to(outside, target_is_directory=True)
        linked_json = root / linked / "board.json"
        rejects(lambda: gate.write_board(root, linked_json),
                f"{linked.as_posix()}: the board.json is reached through a symlink", "a symlinked board folder")
        nothing_written("a refused symlinked board folder")
        (root / linked).unlink()
        (root / linked).parent.rmdir()
        for name in gate.NEW_BOARD_FILES:
            target = outside / f"planted-{name}"
            (root / new_board / name).symlink_to(target)
            rejects(lambda: gate.write_board(root, board_json),
                    f"{(new_board / name).as_posix()}: the board file {name} is reached through a symlink",
                    f"a symlinked {name}")
            gate.require(not target.exists(), f"a refused write created nothing behind the {name} link")
            (root / new_board / name).unlink()
            nothing_written(f"a refused symlinked {name}")
        # A linked local module folder is refused even when it points inside
        # the board app, which the module loader alone would accept.
        bme280 = new_board / "modules/bme280"
        shutil.move(root / bme280, root / new_board / "bme280-real")
        (root / bme280).symlink_to(root / new_board / "bme280-real", target_is_directory=True)
        rejects(lambda: gate.write_board(root, board_json),
                f"{bme280.as_posix()}: a local module manifest is reached through a symlink",
                "a symlinked local module folder")
        nothing_written("a refused symlinked local module folder")
        (root / bme280).unlink()
        shutil.move(root / new_board / "bme280-real", root / bme280)
        rejects(lambda: gate.write_board(root, outside / "board.json"), "is outside",
                "a board.json outside the root")
        nothing_written("a refused board.json outside the root")
        shutil.rmtree(outside)
        # A link above the root is fine, since the root is resolved first. The
        # real board, named through that link, is written as before.
        alias = scratch / "alias"
        alias.symlink_to(root, target_is_directory=True)
        with contextlib.chdir(scratch):
            written = gate.write_board(Path("alias"), Path("alias") / new_board / "board.json")
        gate.require(written == [(new_board / n).as_posix() for n in gate.NEW_BOARD_FILES],
                     f"write mode through a root link wrote the four board files, {written}")
        gate.require({n: (root / new_board / n).read_bytes() for n in gate.NEW_BOARD_FILES} == files,
                     "a write through a root link wrote the same bytes")
        alias.unlink()
        for name in gate.NEW_BOARD_FILES:
            (root / new_board / name).unlink()
        print("PASS write mode refuses a symlinked board.json, board folder, local module folder or board file and "
              "writes nothing, and writes a real board named through a link above the root", flush=True)

        # Refusals that need the manifests.
        for path in (CORES3, WAVESHARE):
            before = {n: (root / path / n).read_bytes() for n in BOARD_FILES}
            rejects(lambda: gate.write_board(root, root / path / "board.json"),
                    "refusing to write a board file that exists", f"a write over the shipped {path.parent.name}")
            gate.require({n: (root / path / n).read_bytes() for n in BOARD_FILES} == before,
                         f"a refused write left {path.parent.name} unchanged")
        edit_json(new_board / "board.json", lambda d: d.update(board="m5stack-cores3"))(root)
        rejects(lambda: gate.write_board(root, board_json), "the board slug already exists", "a new board reusing a slug")
        edit_json(new_board / "board.json", lambda d: d.update(board="example-weather-s3"))(root)
        edit_json(new_board / "modules/bme280/module.json", lambda d: column(d, "core", "air_temperature_c")[
            "firmware"].update(live_key="pm25"))(root)
        rejects(lambda: gate.write_board(root, board_json), "LIVE key pm25", "a new board taking another board's LIVE key")
        edit_json(new_board / "modules/bme280/module.json", lambda d: column(d, "core", "air_temperature_c")[
            "firmware"].update(live_key="ta"))(root)
        edit_json(new_board / "board.json", lambda d: d["segments"].append({"module": "system", "segment": "head"}))(root)
        rejects(lambda: gate.write_board(root, board_json), "segment system.head repeats",
                "a new board that repeats a segment")
        gate.require(not any((root / new_board / n).exists() for n in gate.NEW_BOARD_FILES),
                     "a refused new board wrote no file")
        shutil.rmtree(root)
        print("PASS write mode refuses shipped boards, a reused slug, a LIVE key clash and a bad manifest", flush=True)

        overrides_test(scratch)

        # The base loader fails closed when the ref is missing.
        os.environ["PLUGIN_CONTRACT_BASE"] = "refs/heads/plugin-contract-no-such-ref"
        try:
            rejects(lambda: gate.git_base_lock(ROOT)(ROOT / lock), "is missing", "a missing base ref")
        finally:
            del os.environ["PLUGIN_CONTRACT_BASE"]
        print("PASS rejects a missing base ref", flush=True)

        # A lock absent at the base, as after a board directory move, is new
        # and the loader names it in a notice rather than skipping silently.
        first = subprocess.run(["git", "rev-list", "--max-parents=0", "HEAD"], cwd=ROOT, capture_output=True,
                               text=True, check=True).stdout.split()[0]
        os.environ["PLUGIN_CONTRACT_BASE"] = first
        notice = io.StringIO()
        try:
            with contextlib.redirect_stderr(notice):
                found = gate.git_base_lock(ROOT)(ROOT / lock)
        finally:
            del os.environ["PLUGIN_CONTRACT_BASE"]
        gate.require(found is None, "a lock absent at the base reads as new")
        gate.require(f"NOTICE {lock.as_posix()} is not on {first}" in notice.getvalue(),
                     f"no notice for a lock absent at the base, {notice.getvalue()!r}")
        print("PASS notices a lock absent at the base", flush=True)


if __name__ == "__main__":
    main()
