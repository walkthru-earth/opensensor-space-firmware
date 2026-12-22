"""Host gate for the STAC Thing Collection builder in firmware/common/stac (#145).

Builds tools/test_stac_collection.cpp and proves six things.

1. The vendored stac-opensensor fixtures are the bytes of commit 732983f0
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
   schema.json, passes the checks.mjs hintErrors, columnErrors and
   portolanErrors rules with the pinned registry/scales.json, and keeps every
   column member that is not a display hint equal to its template column.
5. Each bad input gives its own error before any byte reaches the sink, and an
   overflow or a refusing sink stops the document.

6. The largest Collection of every registered board fits kMaxCollectionBytes,
   the limit of the device. It uses the template bytes of the firmware image,
   the longest text of every owner setting and one day of files.

Then it applies known bugs to copies of the sources and requires the gate to
catch each one. Host builds prove nothing about SD or upload behavior, and no
board calls the builder yet (#144).
"""

from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import os
import re
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path

from host_cxx import CXX_STD
from h3_library import checkout, compile_library
import boards as registered
import sensor_codecs_library
from test_stac_item import (FIXTURES, SANITIZE, board_dir, differences, key_order, manifest,
                            schema_validators, schema_problems)

ROOT = Path(__file__).resolve().parent.parent
COMMON = ROOT / "firmware/common"
CANONICAL_SHA256 = "d79d0d34dd6040ab56abad8decd8dcecc6157f6c8547cca177d9b841f190acc5"
# os_stac_item.h, which holds rfc3339() and Mobility, reads the generated
# field tables of a board. The Collection itself is board neutral, so any
# board's tables do.
BOARD = "cores3"
# check-profile.mjs HINTS, the column members a Collection may change.
HINTS = ["title", "description", "opensensor:title_i18n", "opensensor:description_i18n",
         "opensensor:decimals", "opensensor:group", "opensensor:scale"]
LIMIT = 1 << 20
CHUNKS = (1, 7, 64, 4096)
INCLUDE = ["src", "sensors/modules", "logger/src", "connectivity/src",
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


GLOB_TAIL = "/year=*/month=*/day=*/*.parquet"
STORAGE = "https://stac-extensions.github.io/storage/v2.0.0/schema.json"
STORAGE_KEYS = ("type", "platform", "bucket", "region", "account", "container", "title")


def glob_location(case: dict) -> tuple[str, str]:
    """The glob scheme and location canonical.mjs targetOf gives, what
    upload::glob_location gives a board. A case may set either by hand."""
    glob = case["target"]["glob"]
    scheme, rest = glob.split("://", 1)
    require(rest.endswith(GLOB_TAIL) and "/thing=" in rest, f"{case['name']} glob {glob} has no thing tail")
    return case.get("glob_scheme", scheme), case.get("prefix", rest[:rest.rindex("/thing=")])


def input_text(case: dict, template: str) -> str:
    owner = case["owner"]
    scheme, prefix = glob_location(case)
    lines = [
        f"thing {hx(case['thing'])}",
        f"mobility {case['mobility']}",
        f"template {hx(template)}",
        f"href {hx(case['template_href'])}",
        f"sha256 {hx(case['template_sha256'])}",
        f"glob_scheme {hx(scheme)}",
        f"prefix {hx(prefix)}",
    ]
    for key in ("title", "description", "primary", "source_url"):
        if key in owner:
            lines.append(f"{key} {hx(owner[key])}")
    storage = case.get("storage", (case["target"].get("schemes") or {}).get("upload"))
    if storage:
        lines.append(" ".join(["storage", *(hx(storage.get(key, "")) for key in STORAGE_KEYS)]))
    if "contacts" in owner:
        lines.append(f"contacts {hx(json.dumps(owner['contacts'], ensure_ascii=False))}")
    for provider in owner["providers"]:
        lines.append(" ".join(["provider", hx(provider["name"]), hx(provider.get("description", "")),
                               hx(provider.get("url", "")), hx(provider.get("email", "")),
                               *map(hx, provider.get("roles", []))]))
    for column, hints in owner.get("columns", {}).items():
        for key, value in hints.items():
            lines.append(f"hint {hx(column)} {hx(key)} {hx(json.dumps(value, ensure_ascii=False))}")
    for ident, scale in owner.get("scales", {}).items():
        lines.append(f"scale {hx(ident)} {hx(json.dumps(scale, ensure_ascii=False))}")
    for file in case["files"]:
        box = " ".join(repr(float(v)) for v in file["bbox"])
        lines.append(f"file {hx(file['name'])} {file['window_us']} {file['start_us']} {file['end_us']} {box}")
    return "\n".join(lines) + "\n"


# Each run has its own input file, so runs can go side by side.
INPUTS = itertools.count()


def run(executable: Path, directory: Path, text: str, limit: int = LIMIT, chunk: int = 64,
        fail_after: int = -1) -> str:
    path = directory / f"input-{next(INPUTS)}.txt"
    path.write_text(text)
    result = subprocess.run([str(executable), "collection", str(path), str(limit), str(chunk),
                             str(fail_after)], capture_output=True, text=True)
    path.unlink()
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


def name_key(provider: dict) -> str | None:
    """checks.mjs nameKey. Python strip() and lower() match JavaScript trim()
    and toLowerCase() on the names the cases hold."""
    name = provider.get("name")
    return name.strip().lower() if isinstance(name, str) else None


def year_of(text: str) -> int:
    return int(str(text)[:4])


def portolan_errors(doc: dict) -> list[str]:
    """checks.mjs portolanErrors at 732983f0."""
    errors = []
    providers = doc.get("providers") or []
    hosts = [p for p in providers if "host" in (p.get("roles") or [])]
    if len(hosts) != 1:
        errors.append(f"{len(hosts)} host providers, Portolan asks for exactly one")
    elif providers[-1] is not hosts[0]:
        errors.append("the host provider is not the last provider")
    mirror = len(hosts) == 1 and not any(
        "producer" in (p.get("roles") or []) and name_key(p) == name_key(hosts[0]) for p in providers)
    via = [link for link in doc.get("links") or [] if link.get("rel") == "via"]
    if mirror and not any(link.get("type") == "text/html" and re.match(r"https://[^/?#]+", link.get("href") or "")
                          for link in via):
        errors.append("a mirror, its host is no producer, has no https text/html via link to its source")
    if not mirror and via:
        errors.append("a via link on a Collection whose host is a producer")
    glob = re.match(r"(s3|gs|az)://([^/]+)/", doc.get("partition:glob") or "")
    schemes = list((doc.get("storage:schemes") or {}).values())
    if glob:
        scheme, bucket = glob.groups()
        entry = next((s for s in schemes if (s.get("container") if scheme == "az" else s.get("bucket")) == bucket),
                     None)
        kind = (entry or {}).get("type")
        if scheme == "s3" and kind not in ("aws-s3", "custom-s3"):
            errors.append(f"no aws-s3 or custom-s3 storage:schemes entry for bucket {bucket} of the s3 glob")
        elif scheme == "s3" and kind == "custom-s3" and not re.fullmatch(r"https?://[^/]+",
                                                                         entry.get("platform") or ""):
            errors.append("the custom-s3 platform is not an http or https endpoint with no path")
        elif scheme == "s3" and kind == "aws-s3" and not entry.get("region"):
            errors.append("the aws-s3 storage:schemes entry has no region")
        elif scheme == "az" and (kind != "ms-azure" or not re.fullmatch(r"[a-z0-9]{3,24}",
                                                                         entry.get("account") or "")):
            errors.append(f"no ms-azure storage:schemes entry with an account for container {bucket}")
        elif scheme == "gs" and entry:
            errors.append("a storage:schemes entry for a gs glob, Google Cloud Storage needs none")
    if bool(schemes) != (STORAGE in (doc.get("stac_extensions") or [])):
        errors.append("the Storage extension is declared exactly when storage:schemes is present")
    start = ((doc.get("extent") or {}).get("temporal") or {}).get("interval", [[None]])[0][0]
    years = [link for link in doc.get("links") or [] if link.get("rel") == "child"]
    first, last = year_of(start), year_of(doc.get("updated"))
    want = [f"./year={y}/catalog.json" for y in range(first, last + 1)]
    if [link.get("href") for link in years] != want:
        errors.append(f"child links are not one ./year=YYYY/catalog.json per year from {first} to {last}")
    for link in years:
        if link.get("type") != "application/json" or not isinstance(link.get("title"), str) or not link["title"]:
            errors.append(f"child link {link.get('href')} has no application/json type or no title")
    if parse_time(doc.get("updated")) < parse_time(start):
        errors.append("updated is before the extent start")
    return errors


def parse_time(text: str) -> datetime:
    return datetime.fromisoformat(str(text).replace("Z", "+00:00"))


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
                 + public_errors(doc, template) + portolan_errors(doc)]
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
                  registry: dict, chunks: tuple[int, ...] = CHUNKS,
                  first: bool = False) -> tuple[list[str], int]:
    """With first, returns at the first problem, which is all a mutant needs.
    Without it, the builds run side by side and are checked in order."""
    problems: list[str] = []
    count = 0
    jobs = [(input_text(case, text), chunk) for case in cases["collections"]
            for _, _, text in template_texts(case) for chunk in chunks]

    def collection(job: tuple[str, int]) -> str:
        return run(executable, directory, job[0], chunk=job[1])

    if first:
        results = map(collection, jobs)
    else:
        with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
            results = iter(list(pool.map(collection, jobs)))
    for case in cases["collections"]:
        for variant, template, _ in template_texts(case):
            for chunk in chunks:
                label = f"{case['name']} ({variant}, chunk {chunk})"
                output = next(results)
                problems += collection_problems(output, case["collection"], template, label,
                                                validators, registry)
                count += 1
                if case["name"] == case["base"] and output.startswith("{"):
                    example = json.loads((FIXTURES / EXAMPLES[case["base"]]).read_text())
                    problems += [f"{label} example {d}" for d in differences(json.loads(output), example)]
                if first and problems:
                    return problems, count
    for case in cases["refused"]:
        base = next(c for c in cases["collections"] if c["name"] == case["base"])
        refused = dict(base, name=case["name"], owner=case["owner"], target=case["target"])
        output = run(executable, directory, input_text(refused, template_texts(base)[0][2]))
        if output != f"error {case['error']} sent 0":
            problems.append(f"{case['name']} gave {output[:100]}, buildCollection refuses it")
        count += 1
        if first and problems:
            return problems, count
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


def interval_text(case: dict, value: str) -> str:
    """The template text with the sample interval written as `value`."""
    template = json.loads((FIXTURES / case["template"]).read_text())
    template["opensensor:sample_interval_s"] = 987654321
    text = json.dumps(template, indent=1, ensure_ascii=False)
    require(text.count("987654321") == 1, "the interval sentinel is not in the template once")
    return text.replace("987654321", value)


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
        ("start in 2100", lambda c: c["files"][0].update(start_us=4102444800000000, end_us=4102444800000000),
         "time-range"),
        ("end in 2100", lambda c: c["files"][0].__setitem__("end_us", 4102444800000000), "time-range"),
        ("end before its start", lambda c: c["files"][0].__setitem__("end_us", c["files"][0]["start_us"] - 1),
         "bad-file"),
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
        ("control byte in the title", lambda c: c["owner"].__setitem__("title", "Osu\u0001"), "bad-owner"),
        ("tab inside the title", lambda c: c["owner"].__setitem__("title", "Osu\tair"), "bad-owner"),
        ("DEL in the description", lambda c: c["owner"].__setitem__("description", "Air\u007f"), "bad-owner"),
        ("two hosts", lambda c: c["owner"]["providers"].append(
            {"name": "Second host", "roles": ["host"], "url": "https://example.org"}), "bad-provider"),
        ("host without url or email", lambda c: c["owner"]["providers"][-1].pop("url"), "bad-provider"),
        ("host url ftp", lambda c: c["owner"]["providers"][-1].__setitem__("url", "ftp://walkthru.earth"),
         "bad-provider"),
        ("host url with a space", lambda c: c["owner"]["providers"][-1].__setitem__("url", "https://a b"),
         "bad-provider"),
        ("host email without a dot", lambda c: (c["owner"]["providers"][-1].pop("url"),
                                                c["owner"]["providers"][-1].__setitem__("email", "data@host")),
         "bad-provider"),
        ("host email with two at signs", lambda c: (c["owner"]["providers"][-1].pop("url"),
                                                    c["owner"]["providers"][-1].__setitem__("email", "a@b@c.org")),
         "bad-provider"),
        ("mirror source http", lambda c: c["owner"].__setitem__("source_url", "http://opensensor.space"),
         "no-source-url"),
        ("mirror source query only", lambda c: c["owner"].__setitem__("source_url", "https://?x"), "no-source-url"),
        ("storage for another bucket", lambda c: c.__setitem__("storage", dict(
            c["target"]["schemes"]["upload"], bucket="other")), "bad-storage"),
        ("no storage for an s3 glob", lambda c: c.__setitem__("storage", None), "bad-storage"),
        ("custom-s3 endpoint with a path", lambda c: c.__setitem__("storage", dict(
            c["target"]["schemes"]["upload"], platform="https://data.source.coop/x")), "bad-storage"),
        ("custom-s3 endpoint ftp", lambda c: c.__setitem__("storage", dict(
            c["target"]["schemes"]["upload"], platform="ftp://data.source.coop")), "bad-storage"),
        ("aws-s3 without region", lambda c: c.__setitem__("storage", {
            "type": "aws-s3", "platform": "https://{bucket}.s3.{region}.amazonaws.com", "bucket": "walkthru-earth"}),
         "bad-storage"),
        ("unknown storage type", lambda c: c.__setitem__("storage", dict(
            c["target"]["schemes"]["upload"], type="minio")), "bad-storage"),
        ("storage for a gs glob", lambda c: c.__setitem__("glob_scheme", "gs"), "bad-storage"),
        ("ms-azure for an s3 glob", lambda c: c.__setitem__("storage", {
            "type": "ms-azure", "platform": "https://{account}.blob.core.windows.net", "account": "walkthru",
            "container": "walkthru-earth"}), "bad-storage"),
        ("az glob with custom-s3", lambda c: c.__setitem__("glob_scheme", "az"), "bad-storage"),
        ("ms-azure account in capitals", lambda c: (c.__setitem__("glob_scheme", "az"), c.__setitem__("storage", {
            "type": "ms-azure", "platform": "https://{account}.blob.core.windows.net", "account": "Walkthru",
            "container": "walkthru-earth"})), "bad-storage"),
        ("ms-azure account of 25 bytes", lambda c: (c.__setitem__("glob_scheme", "az"), c.__setitem__("storage", {
            "type": "ms-azure", "platform": "https://{account}.blob.core.windows.net", "account": "a" * 25,
            "container": "walkthru-earth"})), "bad-storage"),
        ("ms-azure for another container", lambda c: (c.__setitem__("glob_scheme", "az"), c.__setitem__(
            "storage", {"type": "ms-azure", "platform": "https://{account}.blob.core.windows.net",
                        "account": "walkthru", "container": "other"})), "bad-storage"),
        ("template title empty", lambda c: set_template(c, lambda t: t.__setitem__("title", "")), "bad-template"),
        ("template title with a newline", lambda c: set_template(c, lambda t: t.__setitem__("title", "a\nb")),
         "bad-template"),
        ("template title of 257 bytes", lambda c: set_template(c, lambda t: t.__setitem__("title", "t" * 257)),
         "bad-template"),
        ("template title not text", lambda c: set_template(c, lambda t: t.__setitem__("title", 5)), "bad-template"),
        ("template interval with an exponent", lambda c: text_template(c, interval_text(c, "1e1")), "bad-template"),
        ("template interval 10.0", lambda c: text_template(c, interval_text(c, "10.0")), "bad-template"),
        ("provider without name", lambda c: c["owner"]["providers"][0].__setitem__("name", ""), "bad-provider"),
        ("provider role owner", lambda c: c["owner"]["providers"][0]["roles"].append("owner"), "bad-provider"),
        ("no producer", lambda c: c["owner"]["providers"][0].__setitem__("roles", ["licensor"]), "no-producer"),
        ("no host", lambda c: c["owner"]["providers"].pop(), "no-host"),
        ("contacts not an array", lambda c: c["owner"].__setitem__("contacts", {"name": "x"}), "bad-contacts"),
        ("empty prefix", lambda c: c.__setitem__("prefix", ""), "bad-prefix"),
        ("prefix with a leading slash", lambda c: c.__setitem__("prefix", "/bucket"), "bad-prefix"),
        ("prefix with a trailing slash", lambda c: c.__setitem__("prefix", "bucket/"), "bad-prefix"),
        ("prefix with a space", lambda c: c.__setitem__("prefix", "my bucket"), "bad-prefix"),
        ("prefix of 385 bytes", lambda c: c.__setitem__("prefix", "b" * 385), "bad-prefix"),
        ("glob scheme https", lambda c: c.__setitem__("glob_scheme", "https"), "bad-prefix"),
        ("glob scheme in capitals", lambda c: c.__setitem__("glob_scheme", "S3"), "bad-prefix"),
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


# Host names against the producer "Osu air sensor owner", and whether the
# host is that producer. JavaScript trim() and an ASCII case fold, the rule
# the upload gate shares (firmware/common/src/os_js_text.h). The upload test
# (tools/test_upload.cpp kMirrorNames) holds the same names (#287).
MIRROR_NAMES = [
    (" osu AIR sensor OWNER ", True),
    ("\tOsu air sensor owner\t", True),
    ("osu air sensor owner\u3000", True),
    ("\u00a0Osu air sensor owner", True),
    ("Osu air sensor owner\ufeff", True),
    ("\u2028OSU air sensor owner\u2029", True),
    ("\u2000\u200aOsu air sensor owner\u202f\u205f\u1680", True),
    ("\n\v\f\rOsu air sensor owner", True),
    # Not ECMAScript spaces, or a space inside the name.
    ("Osu air sensor owner\u200b", False),
    ("Osu air sensor owner\u0085", False),
    ("Osu air sensor owner\u180e", False),
    ("Osu air sensor\u3000owner", False),
    ("Osu air sensor owner network", False),
]


def mirror_name_problems(executable: Path, directory: Path, base: dict, stored: str,
                         first: bool = False) -> tuple[list[str], int]:
    """A host named as the producer gets no via link and needs no source_url.
    Any other host is a mirror, refused without one."""
    problems: list[str] = []
    for count, (host, owner) in enumerate(MIRROR_NAMES, 1):
        case = edited(base, lambda c: (c["owner"]["providers"][-1].__setitem__("name", host),
                                       c["owner"].pop("source_url", None)))
        output = run(executable, directory, input_text(case, stored))
        if owner:
            try:
                links = json.loads(output).get("links") or []
            except (json.JSONDecodeError, AttributeError):
                links = None
            if links is None or any(link.get("rel") == "via" for link in links):
                problems.append(f"host {host!r} gave {output[:100]}, want a Collection with no via link")
        elif output != "error no-source-url sent 0":
            problems.append(f"host {host!r} gave {output[:100]}, want error no-source-url sent 0")
        if first and problems:
            return problems, count
    return problems, len(MIRROR_NAMES)


# One object that names a key twice.
REPEATED = '{"ar":"a","ar":"b"}'


def lines_with(text: str, kind: str, line: str) -> str:
    """Adds one raw input line, for inputs a dict cannot repeat."""
    return text + f"{kind} {line}\n"


def error_problems(executable: Path, directory: Path, base: dict,
                   first: bool = False) -> tuple[list[str], int]:
    """With first, returns at the first problem, which is all a mutant needs."""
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
        if first and problems:
            return problems, count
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
        if first and problems:
            return problems, count
    # The edges that must still pass. No title is a generated case, so its
    # bytes are checked there.
    for name, edit in [
        ("prefix of 384 bytes", lambda c: c.__setitem__("prefix", "walkthru-earth/" + "b" * 369)),
        ("end at its start", lambda c: c["files"][0].__setitem__("end_us", c["files"][0]["start_us"])),
        ("template title of 256 bytes", lambda c: set_template(c, lambda t: t.__setitem__("title", "t" * 256))),
        ("host by email alone", lambda c: (c["owner"]["providers"][-1].pop("url"),
                                           c["owner"]["providers"][-1].__setitem__("email", "data@walkthru.earth"))),
        ("hint as deep as the reader allows", lambda c: c["owner"]["columns"]["pm25_atmospheric_ug_m3"]
         .__setitem__("opensensor:title_i18n", nest(24))),
        ("start at the epoch", lambda c: c["files"][0].__setitem__("start_us", 0)),
    ]:
        output = run(executable, directory, input_text(edited(base, edit), stored))
        if not output.startswith("{"):
            problems.append(f"{name} gave {output[:100]}, want a Collection")
        count += 1
        if first and problems:
            return problems, count
    names, named = mirror_name_problems(executable, directory, base, stored, first)
    problems += names
    count += named
    if first and problems:
        return problems, count
    # The writer stops at the limit and when the sink refuses.
    full = run(executable, directory, text)
    if not full.startswith("{"):
        problems.append(f"base case gave {full[:100]}")
        return problems, count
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
    hosts = [p for p in expect["providers"] if "host" in p.get("roles", [])]
    if len(expect["providers"]) > 1:
        caught(lambda d: d["providers"].reverse(), "the host not last")
    caught(lambda d: d["links"].append({"rel": "child", "href": "./year=2099/catalog.json",
                                        "type": "application/json", "title": "Files of 2099"}), "a year too many")
    caught(lambda d: d["stac_extensions"].remove(STORAGE) if STORAGE in d["stac_extensions"]
           else d["stac_extensions"].insert(0, STORAGE), "the Storage extension off its schemes")
    caught(lambda d: d.__setitem__("updated", d["extent"]["temporal"]["interval"][0][0]), "updated at the start")
    require(len(hosts) == 1, "a canonical Collection without one host")
    doc = json.loads(good)
    doc["links"] = [link for link in doc["links"] if link["rel"] != "via"]
    mirror = not any("producer" in p.get("roles", []) and name_key(p) == name_key(hosts[0])
                     for p in expect["providers"])
    require(bool(portolan_errors(doc)) == mirror, "portolan_errors misses a mirror without its via link")
    doc = json.loads(good)
    doc["updated"] = "1970-01-01T00:00:00Z"
    require(bool(portolan_errors(doc)), "portolan_errors misses updated before the start")
    require(not compact(json.dumps(expect, indent=1)), "compact() misses blanks")
    profile = validators["profile.json"]
    for edit, what in [
        (lambda d: d.__setitem__("providers", [p for p in d["providers"] if "host" not in p.get("roles", [])]),
         "no host provider"),
        (lambda d: d.__setitem__("partition:glob", "s3://bucket/year=*/*.parquet"), "a glob without thing"),
        (lambda d: d.__setitem__("links", [link for link in d["links"] if link.get("type") != "text/plain"]),
         "no dictionary link"),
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
          name: str = "test", shared: list[str] | None = None, compile_only: bool = False) -> Path:
    """Links the test binary. With shared, the harness and os_stac_item.cpp
    come as objects built once, and only os_stac_collection.cpp compiles.
    With compile_only, builds those two objects into the mutant-shared folder
    instead."""
    executable = directory / f"collection-{name}"
    library = checkout(ROOT)
    command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-ffp-contract=off",
               "-I", str(board_dir(BOARD)), "-I", str(library / "include"),
               "-I", str(directory / "embedded-h3-location/include"),
               "-I", str(library / "vendor/h3/h3lib/include"),
               *sensor_codecs_library.include_flags(ROOT)]
    for path in INCLUDE:
        command += ["-I", str(sources / path)]
    if sanitize:
        command += SANITIZE
    if sources != COMMON or compile_only:
        # A mutant may leave a helper unused, and the static proofs of the
        # tie break would stop the build before the runtime checks run.
        command.remove("-Werror")
        command.append("-w")
        command.append("-DSTAC_COLLECTION_MUTANT")
    harness = [str(ROOT / "tools/test_stac_collection.cpp"), str(sources / "stac/src/os_stac_item.cpp")]
    if compile_only:
        subprocess.run(command + ["-c", *harness], check=True, cwd=directory / "mutant-shared")
        return directory / "mutant-shared"
    command += [*(shared if shared else harness), str(sources / "stac/src/os_stac_collection.cpp"),
                *h3_objects, "-o", str(executable)]
    subprocess.run(command, check=True)
    return executable


# Each mutation is a bug the gate must catch, given as (name, file, old text,
# new text). The old text must appear exactly once.
SOURCE = "stac/src/os_stac_collection.cpp"
# The ECMAScript trim and the provider name rule, shared with the upload gate.
JS_TEXT = "src/os_js_text.h"
MUTATIONS = [
    ("swap the name tie break", "stac/src/os_stac_collection.h",
     "return a.name <=> b.name;", "return b.name <=> a.name;"),
    ("let an equal later file win", SOURCE,
     "if (compare_files(files[i], files[latest]) > 0)", "if (compare_files(files[i], files[latest]) >= 0)"),
    ("write the providers in owner order", SOURCE,
     "    if (!has_role(provider, \"host\"))\n      write_provider(json, provider);\n  }\n"
     "  for (const auto &provider : owner.providers) {\n    if (has_role(provider, \"host\"))\n"
     "      write_provider(json, provider);\n  }",
     "    write_provider(json, provider);\n  }"),
    ("drop the host provider", SOURCE,
     "    if (has_role(provider, \"host\"))\n      write_provider(json, provider);",
     "    if (false)\n      write_provider(json, provider);"),
    ("drop the provider email", SOURCE, "if (!provider.email.empty())", "if (false)"),
    ("allow two hosts", SOURCE, "if (++hosts > 1 ||", "if (++hosts > 9 ||"),
    ("accept an unreachable host", SOURCE,
     "!(host_url(provider.url) || host_email(provider.email))", "false"),
    ("build a mirror without a source", SOURCE,
     "if (mirror && !source_url(owner.source_url))", "if (false)"),
    ("drop the via link", SOURCE, "if (checked.mirror) {", "if (false) {"),
    ("put a via link on every Collection", SOURCE, "if (checked.mirror) {", "if (true) {"),
    ("compare names untrimmed", JS_TEXT, "  a = trim(a);\n  b = trim(b);\n", ""),
    ("compare names with case", JS_TEXT,
     "return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;", "return c;"),
    ("trim ASCII spaces only", JS_TEXT, "return c >= 0x2000 && c <= 0x200A;", "return false;"),
    # The upload gate's rule before #287.
    ("trim space and tab alone", JS_TEXT, "constexpr bool is_space(char32_t c) {\n",
     "constexpr bool is_space(char32_t c) {\n  return c == 0x20 || c == 0x09;\n"),
    ("trim no U+3000", JS_TEXT, "  case 0x3000:\n", ""),
    ("skip the title fallback", SOURCE,
     'json.text("title", js_blank(owner.title) ? t.title : owner.title);', 'json.text("title", owner.title);'),
    ("skip the description fallback", SOURCE, "if (js_blank(owner.description)) {", "if (false) {"),
    ("allow a control byte in the title", SOURCE,
     "(!js_blank(owner.title) && has_control(owner.title)) ||", ""),
    ("stop the years at the start", SOURCE,
     "year <= year_of(updated); ++year)", "year <= year_of(start); ++year)"),
    ("date updated at the start", SOURCE,
     "rfc3339(updated, checked->extent.end_us);", "rfc3339(updated, checked->extent.start_us);"),
    ("end at the first file", SOURCE,
     "extent.end_us = std::max(extent.end_us, file.end_us);", ""),
    ("accept an end before its start", SOURCE, "south > north || file.end_us < file.start_us)", "south > north)"),
    ("drop the storage extension", SOURCE,
     "  if (storage)\n    json.string_value(kStorageExtension);\n", ""),
    ("drop the Portolan extension", SOURCE, "  json.string_value(kPortolanExtension);\n", ""),
    ("drop the storage schemes", SOURCE,
     "  if (storage)\n    write_storage(json, owner.storage);\n", ""),
    ("skip the storage check", SOURCE, "if (!storage_fits(owner))", "if (false)"),
    ("accept an aws-s3 entry without region", SOURCE, "return !s.region.empty();", "return true;"),
    ("drop the thumbnail", SOURCE, "  write_assets(json);\n", ""),
    ("drop the README link", SOURCE, 'link("describedby", "./README.md", "text/markdown");',
     'link("describedby", "./README.txt", "text/markdown");'),
    ("accept any template interval", SOURCE, "!js_number_text(out.interval)",
     "number_end(out.interval, 0) != out.interval.size()"),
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
    ("read values as deep as the writer", "stac/src/os_stac_json_read.h",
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
    ("always write roles", SOURCE, "if (!provider.roles.empty()) {", "if (true) {"),
    ("copy a repeated key twice", "stac/src/os_stac_json_read.h", "if (b && b->key == a->key)\n          return false;",
     "if (b && b->key == a->key)\n          continue;"),
]


def mutation_proofs(directory: Path, h3_objects: list[str], cases: dict, validators: dict,
                    registry: dict) -> None:
    base = next(case for case in cases["collections"] if case["name"] == "cores3")

    def prove(index: int, name: str, relative: str, old: str, new: str) -> list[str]:
        # Each mutant has its own folder for its sources, binary and inputs,
        # so mutants run side by side.
        sources = directory / f"mutant-{index}"
        for part in ("src", "location/src", "stac/src"):
            shutil.copytree(COMMON / part, sources / part)
        for part in INCLUDE:
            if part not in ("src", "location/src", "stac/src"):
                (sources / part).parent.mkdir(parents=True, exist_ok=True)
                (sources / part).symlink_to(COMMON / part)
        target = sources / relative
        text = target.read_text()
        require(text.count(old) == 1, f"mutation '{name}' text is not in {relative} once")
        target.write_text(text.replace(old, new))
        # A mutant of os_stac_collection.cpp alone links the shared objects.
        executable = build(directory, h3_objects, False, sources, f"mutant-{index}",
                           shared=shared if relative == SOURCE else None)
        # One problem catches a mutant. The cheap checks run first, then the
        # base case alone, which catches the most, then the error inputs,
        # and the schema checks of every case, slow and under the GIL, last.
        if subprocess.run([str(executable), "unit"], capture_output=True).returncode != 0:
            return ["unit checks failed"]
        probe = {"collections": [base], "refused": [], "latest": []}
        for check in (lambda: case_problems(executable, sources, probe, validators, registry,
                                            chunks=(64,), first=True),
                      lambda: error_problems(executable, sources, base, first=True),
                      lambda: case_problems(executable, sources, cases, validators, registry,
                                            chunks=(64,), first=True)):
            problems = check()[0]
            if problems:
                return problems
        return []

    # The harness and os_stac_item.cpp, built once with the mutant flags from
    # the unchanged sources, for every mutant that changes only SOURCE.
    objects = directory / "mutant-shared"
    objects.mkdir()
    build(directory, h3_objects, False, COMMON, "shared", compile_only=True)
    shared = [str(objects / "test_stac_collection.o"), str(objects / "os_stac_item.o")]
    require(all(Path(o).is_file() for o in shared), "the shared mutant objects are missing")

    with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        futures = [pool.submit(prove, index, *mutation) for index, mutation in enumerate(MUTATIONS)]
        for (name, *_), future in zip(MUTATIONS, futures):
            problems = future.result()
            require(bool(problems), f"mutation '{name}' was not caught")
            print(f"stac collection mutation caught: {name} ({problems[0][:90]})")


# ---- the largest Collection of each board ----

def constant(path: str, name: str) -> int:
    """An integer the firmware defines, or pins in a static_assert."""
    found = re.search(rf"\b{name} ==? (\d+)[;)]", (COMMON / path).read_text())
    require(found is not None, f"{path} has no {name}")
    return int(found.group(1))


def image_template(board: registered.Board, directory: Path) -> str:
    """kTemplateJson as the compiler reads it, the bytes in the board image."""
    source = directory / f"template-{board.alias}.cpp"
    source.write_text('#include <cstdio>\n#include "telemetry_template.h"\nint main() {\n'
                      "  std::fputs(telemetry::contract::kTemplateJson, stdout);\n}\n")
    executable = source.with_suffix("")
    subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / board.app), str(source),
                    "-o", str(executable)], check=True)
    text = subprocess.run([str(executable)], check=True, capture_output=True).stdout
    digest = (ROOT / board.app / "telemetry_descriptor_digest.h").read_text()
    require(hashlib.sha256(text).hexdigest() in digest, f"{board.alias} template is not its descriptor digest")
    return text.decode("ascii")


def largest_case(fill: str) -> dict:
    """What os_logger_upload_render.cpp passes with every text at its longest,
    owner texts of the character `fill`, and one day of files."""
    config, target, upload = ("runtime/src/device_config.h", "upload/src/os_upload_target.h",
                              "upload/src/os_upload_config.h")
    thing = "00000000-0000-4000-8000-000000000000"

    def url(size: int) -> str:
        return "https://example.org/".ljust(size, "u")

    bucket = "b" * constant(target, "kMaxBucket")
    prefix = f"{bucket}/".ljust(constant(target, "kMaxGlobLocation"), "p")
    day = 1_767_225_600_000_001  # 2026-01-01
    return {
        "name": "largest", "thing": thing, "mobility": "moving",
        "template_href": "https://raw.githubusercontent.com/walkthru-earth/opensensor-space-firmware/"
                         f"{'0' * 40}/docs/shared/templates/{'b' * 40}/{'0' * 64}.json",
        "template_sha256": "0" * 64,
        "target": {"glob": f"s3://{prefix}/thing={thing}{GLOB_TAIL}"},
        "storage": {"type": "custom-s3", "platform": "https://".ljust(constant(target, "kMaxEndpoint"), "e"),
                    "bucket": bucket, "region": "r" * 32, "title": "t" * 32},
        "owner": {
            "title": fill * constant(config, "kOwnerTitleMax"),
            "description": fill * constant(config, "kOwnerDescriptionMax"),
            "source_url": url(constant(upload, "kMaxSourceUrl")),
            "providers": [
                {"name": fill * constant(config, "kOwnerProviderMax"), "roles": ["producer", "licensor"],
                 "url": url(constant(config, "kOwnerUrlMax"))},
                {"name": "h" * constant(upload, "kMaxHostName"), "roles": ["host"],
                 "url": url(constant(upload, "kMaxHostUrl"))}],
        },
        "files": [{"name": "uploaded", "window_us": day, "start_us": day, "end_us": day + 86_399_999_998,
                   "bbox": [-179.12345678901234, -89.12345678901234, 179.12345678901234, 89.12345678901234]}],
    }


def board_problems(executable: Path, directory: Path, validators) -> list[str]:
    limit = int(subprocess.run([str(executable), "limit"], check=True, capture_output=True, text=True).stdout)
    problems = []
    for board in registered.boards():
        template = image_template(board, directory)
        largest = 0
        # A quote takes two bytes in JSON.
        for fill in ("a", '"'):
            text = input_text(largest_case(fill), template)
            free = run(executable, directory, text)
            require(free.startswith("{"), f"{board.alias} largest Collection does not build, {free[:200]}")
            size = len(free.encode())
            largest = max(largest, size)
            errors = schema_problems(validators, json.loads(free), board.alias)
            if errors:
                problems.append(f"{board.alias} largest Collection is not valid, {errors[:3]}")
            # The exact edge, so the size here is the size the builder counts.
            if run(executable, directory, text, size) != free:
                problems.append(f"{board.alias} does not fit its own size {size}")
            if not run(executable, directory, text, size - 1).startswith("error json-overflow"):
                problems.append(f"{board.alias} fits in {size - 1} bytes")
            if run(executable, directory, text, limit) != free:
                problems.append(f"{board.alias} largest Collection takes {size} bytes and kMaxCollectionBytes in "
                                f"firmware/common/stac/src/os_stac_collection.h is {limit}, so the board cannot "
                                "publish collection.json, README.md or AGENTS.md")
        print(f"stac collection {board.alias}: the largest takes {largest} of {limit} bytes")
    return problems


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--skip-mutations", action="store_true")
    args = parser.parse_args()
    manifest()
    cases = json.loads((FIXTURES / "collection_cases.json").read_text())
    require(cases["canonical_sha256"] == CANONICAL_SHA256,
            "collection_cases.json is not from canonical.mjs at 732983f0")
    names = [case["name"] for case in cases["collections"]]
    require(len(set(names)) == len(names), "collection case names repeat")
    require(set(EXAMPLES) <= set(names), "a base case is missing")
    require(cases["refused"], "no refused owner config")
    validators = schema_validators()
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
        print(f"stac collection: {count} Collections equal canonical.mjs buildCollection, or are refused "
              f"as it refuses them, and pass profile.json, schema.json, hintErrors, columnErrors and "
              f"portolanErrors, "
              f"{len(cases['latest']) + len(names)} latest_file lists equal latestFile")
        problems, errors = error_problems(executable, directory, base)
        require(not problems, "error paths\n" + "\n".join(problems[:20]))
        print(f"stac collection: {errors} error and edge inputs give their own result")
        problems = board_problems(executable, directory, validators)
        require(not problems, "Collection limit\n" + "\n".join(problems))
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
