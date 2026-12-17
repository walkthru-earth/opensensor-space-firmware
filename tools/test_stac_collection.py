"""Host gate for the STAC Thing Collection builder in firmware/common/stac (#145).

Builds tools/test_stac_collection.cpp and proves five things.

1. The vendored stac-opensensor fixtures are the bytes of commit 204365f9
   (tools/fixtures/stac/SHA256SUMS), and collection_cases.json came from
   canonical.mjs at that commit.
2. latest_file() picks the file canonical.mjs latestFile picks, for every list
   in collection_cases.json. The later window wins, then the later end, then
   the greater name in byte order, and an equal later file never replaces an
   earlier one.
3. The Collection of each case equals canonical.mjs buildCollection under its
   `differences` rules, with the same key order, for the template as stored
   and for the same template minified with every non-ASCII byte escaped, and
   for several staging chunk sizes. The three base cases also equal the
   published examples/thing=*/collection.json.
4. Every Collection validates against the pinned profile.json and extension
   schema.json, passes the check-profile hintErrors and columnErrors rules
   with the pinned registry/scales.json, and keeps every column member that is
   not a display hint equal to its template column.
5. Each bad input gives its own error before any byte reaches the sink, and an
   overflow or a refusing sink stops the document.

Then it applies known bugs to copies of the sources and requires the gate to
catch each one. Host builds prove nothing about SD or upload behavior, and no
board calls the builder yet (#144).
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

from host_cxx import CXX_STD
from h3_library import checkout, compile_library
from test_stac_item import (FIXTURES, SANITIZE, board_dir, differences, key_order, manifest,
                            schema_validators, schema_problems)

ROOT = Path(__file__).resolve().parent.parent
COMMON = ROOT / "firmware/common"
CANONICAL_SHA256 = "157821ff8dbc53331b4a035385594badb67ccbd3cb0cff294111049dca37c478"
# os_stac_item.h, which holds rfc3339() and Mobility, reads the generated
# field tables of a board. The Collection itself is board neutral, so any
# board's tables do.
BOARD = "cores3"
# check-profile.mjs HINTS, the column members a Collection may change.
HINTS = ["title", "description", "opensensor:title_i18n", "opensensor:description_i18n",
         "opensensor:decimals", "opensensor:group", "opensensor:scale"]
LIMIT = 1 << 20
CHUNKS = (1, 7, 64, 4096)
INCLUDE = ["src", "sensors/src", "sensors/modules", "logger/src", "connectivity/src",
           "runtime/src", "location/src", "power/src", "stac/src"]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"stac-collection-test: {message}")


def hx(text: str) -> str:
    return "x" + text.encode().hex()


# ---- inputs ----

def template_texts(case: dict) -> list[tuple[str, dict, str]]:
    """The template as stored and minified with ASCII escapes."""
    if isinstance(case["template"], str):
        stored = (FIXTURES / case["template"]).read_text()
    else:
        stored = json.dumps(case["template"], indent=2, ensure_ascii=False)
    template = json.loads(stored)
    minified = json.dumps(template, separators=(",", ":"), ensure_ascii=True)
    return [("stored", template, stored), ("minified", template, minified)]


def input_text(case: dict, template: str) -> str:
    owner = case["owner"]
    lines = [
        f"thing {hx(case['thing'])}",
        f"mobility {case['mobility']}",
        f"template {hx(template)}",
        f"href {hx(case['template_href'])}",
        f"sha256 {hx(case['template_sha256'])}",
    ]
    for key in ("title", "description", "prefix", "glob_scheme", "primary"):
        if key in owner:
            lines.append(f"{key} {hx(owner[key])}")
    if "contacts" in owner:
        lines.append(f"contacts {hx(json.dumps(owner['contacts'], ensure_ascii=False))}")
    for provider in owner["providers"]:
        lines.append(" ".join(["provider", hx(provider["name"]), hx(provider.get("description", "")),
                               hx(provider.get("url", "")), *map(hx, provider.get("roles", []))]))
    for column, hints in owner.get("columns", {}).items():
        for key, value in hints.items():
            lines.append(f"hint {hx(column)} {hx(key)} {hx(json.dumps(value, ensure_ascii=False))}")
    for ident, scale in owner.get("scales", {}).items():
        lines.append(f"scale {hx(ident)} {hx(json.dumps(scale, ensure_ascii=False))}")
    for file in case["files"]:
        box = " ".join(repr(float(v)) for v in file["bbox"])
        lines.append(f"file {hx(file['name'])} {file['window_us']} {file['start_us']} {file['end_us']} {box}")
    return "\n".join(lines) + "\n"


def run(executable: Path, directory: Path, text: str, limit: int = LIMIT, chunk: int = 64,
        fail_after: int = -1) -> str:
    path = directory / "input.txt"
    path.write_text(text)
    result = subprocess.run([str(executable), "collection", str(path), str(limit), str(chunk),
                             str(fail_after)], capture_output=True, text=True)
    if result.returncode != 0:
        return f"crash {result.returncode} {result.stderr.strip()[:200]}"
    return result.stdout.strip()


# ---- checks beyond the schemas ----

def columns_of(doc: dict) -> list[dict]:
    return doc.get("item_assets", {}).get("data", {}).get("table:columns", [])


def hint_errors(doc: dict, registry: dict) -> list[str]:
    """checks.mjs hintErrors and scaleErrors."""
    errors = []
    columns = columns_of(doc)
    scales = doc.get("opensensor:scales", {})
    primary = doc.get("opensensor:primary")
    if primary is not None and not any(c["name"] == primary for c in columns):
        errors.append(f"opensensor:primary {primary} is not a column")
    for column in columns:
        scale = column.get("opensensor:scale")
        if scale is not None and scale not in scales:
            errors.append(f"column {column['name']} points at missing scale {scale}")
        if "classification:bitfields" in column and column.get("unit") != "{bitmask}":
            errors.append(f"column {column['name']} has bitfields but its unit is not {{bitmask}}")
    for ident, scale in scales.items():
        if ident in registry["scales"] and differences(scale, registry["scales"][ident]):
            errors.append(f"scale {ident} differs from registry/scales.json")
    return errors


def column_errors(doc: dict) -> list[str]:
    """checks.mjs columnErrors."""
    errors = []
    columns = columns_of(doc)
    names = {c["name"] for c in columns}
    data = doc.get("item_assets", {}).get("data", {})
    for key in ("table:primary_datetime", "table:primary_geometry"):
        if key in data and data[key] not in names:
            errors.append(f"{key} {data[key]} is not a column")
    ids = set()
    for column in columns:
        ident = column.get("opensensor:field_id")
        if ident is not None:
            if not isinstance(ident, int) or ident < 1 or ident in ids:
                errors.append(f"column {column['name']} has a repeated or invalid field_id {ident}")
            ids.add(ident)
        gate = (column.get("opensensor:valid_when") or {}).get("column")
        if gate is not None and gate not in names:
            errors.append(f"column {column['name']} valid_when names missing column {gate}")
        for source in (column.get("opensensor:derived") or {}).get("from", []):
            if source not in names:
                errors.append(f"column {column['name']} derived.from names missing column {source}")
    return errors


def public_errors(doc: dict, template: dict) -> list[str]:
    """check-profile.mjs publicColumn, every member that is not a hint is the
    template's, in template column order."""
    def public(column: dict) -> dict:
        return {k: v for k, v in column.items() if k not in HINTS}
    ours = columns_of(doc)
    theirs = template["item_assets"]["data"]["table:columns"]
    if [c["name"] for c in ours] != [c["name"] for c in theirs]:
        return ["column names or order differ from the template"]
    return [f"column {a['name']} {d}" for a, b in zip(ours, theirs) for d in differences(public(a), public(b))]


def compact(text: str) -> bool:
    """No blank outside strings, so the template spacing never leaks."""
    inside = escaped = False
    for c in text:
        if inside:
            if escaped:
                escaped = False
            elif c == "\\":
                escaped = True
            elif c == '"':
                inside = False
        elif c == '"':
            inside = True
        elif c in " \t\r\n":
            return False
    return True


def collection_problems(output: str, expect: dict, template: dict, label: str, validators: dict,
                        registry: dict) -> list[str]:
    if not output.startswith("{"):
        return [f"{label} gave {output[:120]}"]
    try:
        doc = json.loads(output)
    except json.JSONDecodeError as error:
        return [f"{label} is not JSON, {error}"]
    problems = [f"{label} {d}" for d in differences(doc, expect)]
    problems += [f"{label} {d}" for d in key_order(doc, expect)]
    problems += schema_problems(validators, doc, label)
    problems += [f"{label} {e}" for e in hint_errors(doc, registry) + column_errors(doc)
                 + public_errors(doc, template)]
    if not compact(output):
        problems.append(f"{label} has blanks outside strings")
    return problems


EXAMPLES = {
    "cores3": "examples/thing=3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13/collection.json",
    "waveshare": "examples/thing=7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46/collection.json",
    "crowpanel": "examples/thing=b4d9e2a7-5c31-4f08-9e6a-1a7c3f2d8e54/collection.json",
}


def latest_line(files: list[dict]) -> str:
    return " ".join(f"{hx(f['name'])}:{f['window_us']}:{f['start_us']}:{f['end_us']}" for f in files)


def case_problems(executable: Path, directory: Path, cases: dict, validators: dict,
                  registry: dict, chunks: tuple[int, ...] = CHUNKS) -> tuple[list[str], int]:
    problems: list[str] = []
    count = 0
    for case in cases["collections"]:
        for variant, template, text in template_texts(case):
            for chunk in chunks:
                label = f"{case['name']} ({variant}, chunk {chunk})"
                output = run(executable, directory, input_text(case, text), chunk=chunk)
                problems += collection_problems(output, case["collection"], template, label,
                                                validators, registry)
                count += 1
                if case["name"] == case["base"] and output.startswith("{"):
                    example = json.loads((FIXTURES / EXAMPLES[case["base"]]).read_text())
                    problems += [f"{label} example {d}" for d in differences(json.loads(output), example)]
    latest_path = directory / "latest.txt"
    latest_path.write_text("".join(latest_line(entry["files"]) + "\n" for entry in cases["latest"]))
    got = subprocess.run([str(executable), "latest", str(latest_path)], capture_output=True,
                         text=True).stdout.split()
    want = [str(entry["latest"]) for entry in cases["latest"]]
    if got != want:
        problems.append(f"latest_file gave {got}, latestFile {want}")
    for case in cases["collections"]:
        latest_path.write_text(latest_line(case["files"]) + "\n")
        got = subprocess.run([str(executable), "latest", str(latest_path)], capture_output=True,
                             text=True).stdout.split()
        if got != [str(case["latest"])]:
            problems.append(f"{case['name']} latest_file gave {got}, latestFile {case['latest']}")
    return problems, count


# ---- error paths ----

def edited(case: dict, edit) -> dict:
    copy = json.loads(json.dumps(case))
    edit(copy)
    return copy


def nest(depth: int) -> object:
    """A value of `depth` nested arrays."""
    value: object = 1
    for _ in range(depth):
        value = [value]
    return value


def set_template(case: dict, edit) -> None:
    template = json.loads((FIXTURES / case["template"]).read_text()) \
        if isinstance(case["template"], str) else case["template"]
    edit(template)
    case["template"] = template


def first_column(template: dict) -> dict:
    return template["item_assets"]["data"]["table:columns"][0]


def text_template(case: dict, text: str) -> None:
    case["raw_template"] = text


def drop_links(template: dict) -> None:
    template["links"] = [link for link in template["links"] if link.get("type") != "text/plain"]


def repeated_key(case: dict, edit, sentinel: str, twice: str) -> None:
    """A template whose text names one key twice, which a dict cannot hold.
    `edit` puts `sentinel` in the template and its JSON text becomes `twice`."""
    template = json.loads((FIXTURES / case["template"]).read_text())
    edit(template)
    text = json.dumps(template, indent=1, ensure_ascii=False)
    require(text.count(sentinel) == 1, f"sentinel {sentinel} is not in the template once")
    text_template(case, text.replace(sentinel, twice))


def dictionary_of(template: dict) -> dict:
    return next(link for link in template["links"] if link.get("type") == "text/plain")


def error_cases(base: dict) -> list[tuple[str, dict, str]]:
    """(name, case, error name) for inputs the builder must refuse."""
    owner_hint = lambda key, value, column="pm25_atmospheric_ug_m3": (  # noqa: E731
        lambda c: c["owner"].setdefault("columns", {}).setdefault(column, {}).__setitem__(key, value))
    cases = [
        ("no file", lambda c: c.__setitem__("files", []), "no-file"),
        ("west after east", lambda c: c["files"][0].__setitem__("bbox", [1.0, 0.0, 0.0, 1.0]), "bad-file"),
        ("north of 90", lambda c: c["files"][0].__setitem__("bbox", [0.0, 0.0, 1.0, 90.5]), "bad-file"),
        ("NaN box", lambda c: c["files"][0].__setitem__("bbox", [float("nan"), 0.0, 1.0, 1.0]), "bad-file"),
        ("empty file name", lambda c: c["files"][0].__setitem__("name", ""), "bad-file"),
        ("start before 1970", lambda c: c["files"][0].__setitem__("start_us", -1), "time-range"),
        ("start in 2100", lambda c: c["files"][0].__setitem__("start_us", 4102444800000000), "time-range"),
        ("upper case Thing", lambda c: c.__setitem__("thing", c["thing"].upper()), "bad-thing"),
        ("Thing without dashes", lambda c: c.__setitem__("thing", c["thing"].replace("-", "0")), "bad-thing"),
        ("relative template href", lambda c: c.__setitem__("template_href", "templates/x.json"),
         "bad-template-link"),
        ("short template sha", lambda c: c.__setitem__("template_sha256", c["template_sha256"][:63]),
         "bad-template-link"),
        ("upper case template sha", lambda c: c.__setitem__("template_sha256", c["template_sha256"].upper()),
         "bad-template-link"),
        ("template not JSON", lambda c: text_template(c, "{\"keywords\": [\"air\"]"), "bad-template"),
        ("template trailing text", lambda c: text_template(c, "{} {}"), "bad-template"),
        ("template without keywords", lambda c: set_template(c, lambda t: t.pop("keywords")), "bad-template"),
        ("template with no instrument", lambda c: set_template(c, lambda t: t.__setitem__("instruments", [])),
         "bad-template"),
        ("template without dictionary link", lambda c: set_template(c, drop_links), "bad-template"),
        ("template column without name", lambda c: set_template(c, lambda t: first_column(t).pop("name")),
         "bad-template"),
        ("template key with an escape", lambda c: set_template(
            c, lambda t: first_column(t).__setitem__("x\"y", 1)), "bad-template"),
        ("template scales repeat a key", lambda c: repeated_key(
            c, lambda t: t.__setitem__("opensensor:scales", {"zz": {}}), '"zz": {}', '"zz": {}, "zz": {}'),
         "bad-template"),
        ("template column repeats a key", lambda c: repeated_key(
            c, lambda t: first_column(t).__setitem__("zz", 1), '"zz": 1', '"zz": 1, "zz": 2'), "bad-template"),
        ("dictionary link repeats a key", lambda c: repeated_key(
            c, lambda t: dictionary_of(t).__setitem__("zz", 1), '"zz": 1', '"zz": 1, "zz": 2'), "bad-template"),
        ("template primary not a column", lambda c: (
            set_template(c, lambda t: t.__setitem__("opensensor:primary", "nope")),
            c["owner"].pop("primary", None)), "bad-primary"),
        ("no description", lambda c: c["owner"].pop("description"), "bad-owner"),
        ("provider without name", lambda c: c["owner"]["providers"][0].__setitem__("name", ""), "bad-provider"),
        ("provider role owner", lambda c: c["owner"]["providers"][0]["roles"].append("owner"), "bad-provider"),
        ("no producer", lambda c: c["owner"]["providers"][0].__setitem__("roles", ["licensor"]), "no-producer"),
        ("no host", lambda c: c["owner"]["providers"].pop(), "no-host"),
        ("contacts not an array", lambda c: c["owner"].__setitem__("contacts", {"name": "x"}), "bad-contacts"),
        ("empty prefix", lambda c: c["owner"].__setitem__("prefix", ""), "bad-prefix"),
        ("prefix with a leading slash", lambda c: c["owner"].__setitem__("prefix", "/bucket"), "bad-prefix"),
        ("prefix with a trailing slash", lambda c: c["owner"].__setitem__("prefix", "bucket/"), "bad-prefix"),
        ("prefix with a space", lambda c: c["owner"].__setitem__("prefix", "my bucket"), "bad-prefix"),
        ("prefix of 385 bytes", lambda c: c["owner"].__setitem__("prefix", "b" * 385), "bad-prefix"),
        ("glob scheme https", lambda c: c["owner"].__setitem__("glob_scheme", "https"), "bad-prefix"),
        ("glob scheme in capitals", lambda c: c["owner"].__setitem__("glob_scheme", "S3"), "bad-prefix"),
        ("primary not a column", lambda c: c["owner"].__setitem__("primary", "nope"), "bad-primary"),
        ("hint key not a display hint", owner_hint("type", "string"), "bad-hint"),
        ("hint for no column", owner_hint("title", "x", "nope"), "bad-hint"),
        ("scale hint not a string", owner_hint("opensensor:scale", 5), "bad-hint"),
        ("hint deeper than the reader allows", owner_hint("opensensor:title_i18n", nest(25)), "bad-hint"),
        ("column scale nobody defines", owner_hint("opensensor:scale", "who-2099"), "unknown-scale"),
        ("scale not an object", lambda c: c["owner"]["scales"].__setitem__("who-2021-pm25", [1]), "bad-scale"),
        ("empty scale id", lambda c: c["owner"]["scales"].__setitem__("", {}), "bad-scale"),
    ]
    out = [(name, edited(base, edit), error) for name, edit, error in cases]
    return out


# One object that names a key twice.
REPEATED = '{"ar":"a","ar":"b"}'


def lines_with(text: str, kind: str, line: str) -> str:
    """Adds one raw input line, for inputs a dict cannot repeat."""
    return text + f"{kind} {line}\n"


def error_problems(executable: Path, directory: Path, base: dict) -> tuple[list[str], int]:
    problems: list[str] = []
    count = 0
    stored = template_texts(base)[0][2]
    for name, case, error in error_cases(base):
        text = case.pop("raw_template", None)
        if text is None:
            text = template_texts(case)[0][2] if case["template"] != base["template"] else stored
        output = run(executable, directory, input_text(case, text))
        if output != f"error {error} sent 0":
            problems.append(f"{name} gave {output[:100]}, want error {error} sent 0")
        count += 1
    # A repeated hint pair and a repeated scale id, which a dict cannot hold.
    text = input_text(base, stored)
    pm25 = hx("pm25_atmospheric_ug_m3")
    for name, extra, error in [
        ("repeated hint", lines_with(text, "hint", f"{pm25} {hx('title')} {hx(json.dumps('again'))}"), "bad-hint"),
        ("repeated scale", lines_with(text, "scale", f"{hx('who-2021-pm25')} {hx('{}')}"), "bad-scale"),
        ("hint value not JSON", lines_with(text, "hint", f"{pm25} {hx('opensensor:group')} {hx('gas')}"),
         "bad-hint"),
        ("contacts not JSON", lines_with(text, "contacts", hx("[")), "bad-contacts"),
        ("contacts repeat a key", lines_with(text, "contacts", hx('[{"name":"a","name":"b"}]')),
         "bad-contacts"),
        ("hint value repeats a key", lines_with(
            text, "hint", f"{pm25} {hx('opensensor:description_i18n')} {hx(REPEATED)}"), "bad-hint"),
        ("scale repeats a key", lines_with(text, "scale", f"{hx('example')} {hx(REPEATED)}"), "bad-scale"),
    ]:
        output = run(executable, directory, extra)
        if output != f"error {error} sent 0":
            problems.append(f"{name} gave {output[:100]}, want error {error} sent 0")
        count += 1
    # The edges that must still pass. No title is a generated case, so its
    # bytes are checked there.
    for name, edit in [
        ("prefix of 384 bytes", lambda c: c["owner"].__setitem__("prefix", "b" * 384)),
        ("hint as deep as the reader allows", lambda c: c["owner"]["columns"]["pm25_atmospheric_ug_m3"]
         .__setitem__("opensensor:title_i18n", nest(24))),
        ("start at the epoch", lambda c: c["files"][0].__setitem__("start_us", 0)),
    ]:
        output = run(executable, directory, input_text(edited(base, edit), stored))
        if not output.startswith("{"):
            problems.append(f"{name} gave {output[:100]}, want a Collection")
        count += 1
    # The upload target picks the glob scheme, nothing else moves (#261).
    plain = json.loads(run(executable, directory, input_text(base, stored)))
    for scheme in ("s3", "gs", "az"):
        output = run(executable, directory,
                     input_text(edited(base, lambda c: c["owner"].__setitem__("glob_scheme", scheme)), stored))
        moved = json.loads(output) if output.startswith("{") else {}
        want = dict(plain, **{"partition:glob": scheme + plain["partition:glob"].removeprefix("s3")})
        if moved != want:
            problems.append(f"glob scheme {scheme} gave {output[:100]}")
        count += 1
    # The writer stops at the limit and when the sink refuses.
    full = run(executable, directory, text)
    require(full.startswith("{"), f"base case gave {full[:100]}")
    size = len(full.encode())
    for name, limit, chunk, fail_after, want in [
        ("one byte short", size - 1, 64, -1, "error json-overflow"),
        ("exact limit", size, 64, -1, None),
        ("sink refuses at once", LIMIT, 64, 0, "error json-sink sent 0"),
        ("sink refuses later", LIMIT, 64, 3, "error json-sink sent 192"),
    ]:
        output = run(executable, directory, text, limit, chunk, fail_after)
        ok = output == full if want is None else output.startswith(want)
        if name == "one byte short":
            ok = ok and int(output.split()[-1]) <= size - 1
        if not ok:
            problems.append(f"{name} gave {output[:100]}, want {want or 'the Collection'}")
        count += 1
    return problems, count


# ---- proofs that the checks themselves catch what they must ----

def comparator_proofs(case: dict, validators: dict, registry: dict) -> None:
    expect = case["collection"]
    template = template_texts(case)[0][1]
    good = json.dumps(expect, separators=(",", ":"), ensure_ascii=False)
    require(not collection_problems(good, expect, template, "expect", validators, registry),
            "the canonical Collection fails its own checks")

    def caught(edit, what: str) -> None:
        doc = json.loads(good)
        edit(doc)
        text = json.dumps(doc, separators=(",", ":"), ensure_ascii=False)
        require(bool(collection_problems(text, expect, template, "mutant", validators, registry)),
                f"the checks miss {what}")

    def reorder(doc: dict) -> None:
        columns = doc["item_assets"]["data"]["table:columns"]
        columns[0], columns[1] = columns[1], columns[0]
    caught(reorder, "two columns in swapped order")
    caught(lambda d: d["providers"].pop(), "a dropped provider")
    caught(lambda d: d["links"].pop(), "a dropped license link")
    caught(lambda d: d["stac_extensions"].reverse(), "extensions in another order")
    def move_first(doc: dict) -> None:
        key = next(iter(doc))
        doc[key] = doc.pop(key)
    caught(move_first, "a member out of key order")
    require(not compact(json.dumps(expect, indent=1)), "compact() misses blanks")
    profile = validators["profile.json"]
    for edit, what in [
        (lambda d: d.__setitem__("providers", [p for p in d["providers"] if "host" not in p.get("roles", [])]),
         "no host provider"),
        (lambda d: d.__setitem__("partition:glob", "s3://bucket/year=*/*.parquet"), "a glob without thing"),
        (lambda d: d.__setitem__("links", d["links"][:2] + d["links"][3:]), "no dictionary link"),
    ]:
        doc = json.loads(good)
        edit(doc)
        require(list(profile.iter_errors(doc)), f"profile.json misses {what}")
    doc = json.loads(good)
    first_column(doc)["opensensor:scale"] = "who-2099"
    require(hint_errors(doc, registry), "hint_errors misses an unknown scale")
    doc = json.loads(good)
    first_column(doc)["unit"] = "different"
    require(public_errors(doc, template), "public_errors misses a changed unit")


# ---- build and mutants ----

def build(directory: Path, h3_objects: list[str], sanitize: bool, sources: Path = COMMON,
          name: str = "test") -> Path:
    executable = directory / f"collection-{name}"
    library = checkout(ROOT)
    command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-ffp-contract=off",
               "-I", str(board_dir(BOARD)), "-I", str(library / "include"),
               "-I", str(directory / "embedded-h3-location/include"),
               "-I", str(library / "vendor/h3/h3lib/include")]
    for path in INCLUDE:
        command += ["-I", str(sources / path)]
    if sanitize:
        command += SANITIZE
    if sources != COMMON:
        # A mutant may leave a helper unused, and the static proofs of the
        # tie break would stop the build before the runtime checks run.
        command.remove("-Werror")
        command.append("-w")
        command.append("-DSTAC_COLLECTION_MUTANT")
    command += [str(ROOT / "tools/test_stac_collection.cpp"),
                str(sources / "stac/src/os_stac_collection.cpp"),
                str(sources / "stac/src/os_stac_item.cpp"), *h3_objects, "-o", str(executable)]
    subprocess.run(command, check=True)
    return executable


# Each mutation is a bug the gate must catch, given as (name, file, old text,
# new text). The old text must appear exactly once.
SOURCE = "stac/src/os_stac_collection.cpp"
MUTATIONS = [
    ("swap the name tie break", "stac/src/os_stac_collection.h",
     "return a.name <=> b.name;", "return b.name <=> a.name;"),
    ("let an equal later file win", SOURCE,
     "if (compare_files(files[i], files[latest]) > 0)", "if (compare_files(files[i], files[latest]) >= 0)"),
    ("drop the last provider", SOURCE,
     "for (const auto &provider : owner.providers) {\n    json.begin_object();",
     "for (const auto &provider : owner.providers.first(owner.providers.size() - 1)) {\n"
     "    json.begin_object();"),
    ("start at the latest file", SOURCE,
     "extent.start_us = std::min(extent.start_us, file.start_us);",
     "extent.start_us = std::max(extent.start_us, file.start_us);"),
    ("shrink the box west", SOURCE,
     "extent.bbox[0] = std::min(extent.bbox[0], west);", "extent.bbox[0] = std::max(extent.bbox[0], west);"),
    ("file before classification", SOURCE,
     "{kTableExtension, kCfExtension, kClassificationExtension, kFileExtension,",
     "{kTableExtension, kCfExtension, kFileExtension, kClassificationExtension,"),
    ("name the year key years", SOURCE, '{.name = "year",', '{.name = "years",'),
    ("drop the license link", SOURCE,
     'link("license", "https://creativecommons.org/licenses/by/4.0/", "text/html");\n'
     '  json.text("title", "CC BY 4.0");\n  json.end_object();\n', ""),
    ("prefer the template scale", SOURCE,
     "member_copy(json, scale->key, own ? own->json : scale->value);",
     "member_copy(json, scale->key, scale->value);"),
    ("ignore an owner hint the template has", SOURCE,
     "const auto *hint = find_hint(owner.columns, name, m->key);",
     "const ColumnHint *hint = nullptr;"),
    ("append hints in front of the template members", SOURCE,
     "    json.begin_object();\n    for (Walk members(column->value);",
     "    json.begin_object();\n    for (const auto &hint : owner.columns) {\n"
     "      if (hint.column == name && member(column->value, hint.key))\n"
     "        member_copy(json, hint.key, hint.json);\n    }\n"
     "    for (Walk members(column->value);"),
    ("ignore the template primary", SOURCE,
     "return owner.primary.empty() ? t.primary : owner.primary;", "return owner.primary;"),
    ("publish an unknown scale", SOURCE,
     "if (id && !find_scale(owner.scales, *id) && !template_scale(t, *id))", "if (false)"),
    ("skip the producer check", SOURCE, "if (!producer)\n", "if (false)\n"),
    ("read values as deep as the writer", SOURCE,
     "constexpr std::size_t kMaxDepth = 24;", "constexpr std::size_t kMaxDepth = 32;"),
    ("keep the s3 glob scheme", SOURCE,
     '(owner.glob_scheme.empty() ? "s3" : owner.glob_scheme)', '"s3"'),
    ("accept any glob scheme", SOURCE,
     'owner.glob_scheme != "s3" &&\n      owner.glob_scheme != "gs" && owner.glob_scheme != "az"', "false"),
    ("drop the multihash prefix", SOURCE, 'checksum << "1220" << in.template_sha256;',
     "checksum << in.template_sha256;"),
    ("keep the template spacing", SOURCE,
     "  json.key(key);\n  copy(json, value);", "  json.raw(key, value);"),
    ("order by start", "stac/src/os_stac_collection.h",
     "if (const auto order = a.window_us <=> b.window_us; order != 0)",
     "if (const auto order = a.start_us <=> b.start_us; order != 0)"),
    ("skip escaping the description", SOURCE,
     'json.text("description", owner.description);',
     'Text<4096> quoted;\n  quoted << "\\"" << owner.description << "\\"";\n'
     '  json.raw("description", quoted.view());'),
    ("skip escaping a provider name", SOURCE,
     'json.text("name", provider.name);',
     'Text<4096> quoted;\n    quoted << "\\"" << provider.name << "\\"";\n'
     '    json.raw("name", quoted.view());'),
    ("write an empty title", SOURCE,
     'if (!owner.title.empty())\n    json.text("title", owner.title);', 'json.text("title", owner.title);'),
    ("always write roles", SOURCE, "if (!provider.roles.empty()) {", "if (true) {"),
    ("copy a repeated key twice", SOURCE, "if (b && b->key == a->key)\n          return false;",
     "if (b && b->key == a->key)\n          continue;"),
]


def mutation_proofs(directory: Path, h3_objects: list[str], cases: dict, validators: dict,
                    registry: dict) -> None:
    base = next(case for case in cases["collections"] if case["name"] == "cores3")
    for index, (name, relative, old, new) in enumerate(MUTATIONS):
        sources = directory / f"mutant-{index}"
        for part in ("location/src", "stac/src"):
            shutil.copytree(COMMON / part, sources / part)
        for part in INCLUDE:
            if part not in ("location/src", "stac/src"):
                (sources / part).parent.mkdir(parents=True, exist_ok=True)
                (sources / part).symlink_to(COMMON / part)
        target = sources / relative
        text = target.read_text()
        require(text.count(old) == 1, f"mutation '{name}' text is not in {relative} once")
        target.write_text(text.replace(old, new))
        executable = build(directory, h3_objects, False, sources, f"mutant-{index}")
        problems, _ = case_problems(executable, directory, cases, validators, registry, chunks=(64,))
        problems += error_problems(executable, directory, base)[0]
        if subprocess.run([str(executable), "unit"], capture_output=True).returncode != 0:
            problems.append("unit checks failed")
        require(bool(problems), f"mutation '{name}' was not caught")
        print(f"stac collection mutation caught: {name} ({problems[0][:90]})")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--skip-mutations", action="store_true")
    args = parser.parse_args()
    manifest()
    cases = json.loads((FIXTURES / "collection_cases.json").read_text())
    require(cases["canonical_sha256"] == CANONICAL_SHA256,
            "collection_cases.json is not from canonical.mjs at 204365f9")
    names = [case["name"] for case in cases["collections"]]
    require(len(set(names)) == len(names), "collection case names repeat")
    require(set(EXAMPLES) <= set(names), "a base case is missing")
    # The Collection builder still follows 204365f9, so its profile.json.
    validators = schema_validators(ROOT / "tools/stac_opensensor/v0.1.0/profile.json")
    registry = json.loads((FIXTURES / "registry/scales.json").read_text())
    for case in cases["collections"]:
        comparator_proofs(case, validators, registry)
    base = next(case for case in cases["collections"] if case["name"] == "cores3")
    with tempfile.TemporaryDirectory(prefix="os-stac-collection-test-") as temporary:
        directory = Path(temporary)
        h3_objects, _ = compile_library(ROOT, directory, args.sanitize)
        executable = build(directory, h3_objects, args.sanitize)
        subprocess.run([str(executable), "unit"], check=True)
        problems, count = case_problems(executable, directory, cases, validators, registry)
        require(not problems, "Collections differ from canonical.mjs or their checks\n" + "\n".join(problems[:20]))
        print(f"stac collection: {count} Collections equal canonical.mjs buildCollection and pass "
              f"profile.json, schema.json, hintErrors and columnErrors, "
              f"{len(cases['latest']) + len(names)} latest_file lists equal latestFile")
        problems, errors = error_problems(executable, directory, base)
        require(not problems, "error paths\n" + "\n".join(problems[:20]))
        print(f"stac collection: {errors} error and edge inputs give their own result")
        if not args.skip_mutations:
            if args.sanitize:
                # Mutants build without sanitizers, so the library objects
                # must too. The generated h3api.h is the same in both folders.
                (directory / "plain").mkdir()
                h3_objects, _ = compile_library(ROOT, directory / "plain", False)
            mutation_proofs(directory, h3_objects, cases, validators, registry)
    print("stac-collection-test: passed")


if __name__ == "__main__":
    main()
