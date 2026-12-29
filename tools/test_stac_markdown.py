"""Host gate for the Collection README.md and AGENTS.md renderer in
firmware/common/stac (#144).

Builds tools/test_stac_markdown.cpp and proves five things.

1. The vendored fixtures are the bytes of stac-opensensor commit 770f0886
   (tools/fixtures/stac/SHA256SUMS), and markdown_cases.json came from
   portolan.mjs at that commit.
2. render_markdown() gives the bytes of portolan.mjs renderCollectionReadme
   and renderCollectionAgents for every case, for several staging chunk
   sizes, and the text passes a port of portolan.mjs markdownErrors.
3. Each Collection portolan.mjs cannot render gives its own error, and a
   short line buffer, an overflow or a refusing sink sends no byte, or stops
   the document.
4. The text of each golden upload target (#336) names the https folder people
   read at and never the upload endpoint, and a gateway in front of source.coop
   gives the bytes of a sourcecoop target.
5. Known bugs applied to copies of the source are each caught.

Host builds prove nothing about SD or upload behavior, and no board calls
the renderer yet (#144).
"""

from __future__ import annotations

import argparse
import itertools
import json
import os
import re
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from host_cxx import CXX_STD
from test_stac_item import FIXTURES, SANITIZE, manifest

ROOT = Path(__file__).resolve().parent.parent
COMMON = ROOT / "firmware/common"
GOLDEN_TARGETS = ROOT / "tools/stac_opensensor/fixtures/upload-targets.json"
SOURCE_COOP = "https://data.source.coop"
PORTOLAN_SHA256 = "f87a8ac6d769d3892e9d604c380e2e4acca2429ec9cca909c7d90c4e6e52b23f"
LINE = 4096
LIMIT = 1 << 20
CHUNKS = (1, 7, 64, 4096)
KINDS = {"readme": "collectionReadme", "agents": "collectionAgents"}
# portolan.mjs SECTIONS.
SECTIONS = {
    "collectionReadme": ["Data", "Columns", "Reading", "License", "Provenance"],
    "collectionAgents": ["Access", "Schema", "Quality", "Queries", "Related"],
}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"stac-markdown-test: {message}")


def escape_text(text: str) -> str:
    """portolan.mjs escapeText."""
    return re.sub(r"([<>|\[\]\\])", r"\\\1", text)


def markdown_errors(kind: str, text: str, doc: dict) -> list[str]:
    """portolan.mjs markdownErrors at 770f0886."""
    errors = []
    lines = text.split("\n")
    first = lines[0] if lines else ""
    if kind.endswith("Agents"):
        ok = re.match(r"# .+", first) is not None
    else:
        ok = first == f"# {escape_text(doc['title'])}"
    if not ok:
        errors.append(f"the first line is not the title heading # {doc['title']}")
    headings = [line[3:].strip() for line in lines if line.startswith("## ")]
    at = -1
    for section in SECTIONS[kind]:
        try:
            at = headings.index(section, at + 1)
        except ValueError:
            errors.append(f"no ## {section} section after the ones before it")
    glob = doc["partition:glob"]
    if f"`{glob}`" not in text and f"'{glob}'" not in text:
        errors.append("the partition glob is not given")
    if kind == "collectionReadme":
        if doc["license"] not in text:
            errors.append(f"the license {doc['license']} is not named")
        for column in doc.get("item_assets", {}).get("data", {}).get("table:columns", []):
            if f"`{column['name']}`" not in text:
                errors.append(f"column {column['name']} is not listed")
    if kind == "collectionAgents" and not ("hive_types" in text and "union_by_name" in text):
        errors.append("hive_types and union_by_name are not explained")
    return errors


def resolve_collections(cases: dict) -> None:
    """Puts the Collection of each case back, from collection_cases.json or
    from its members against the cores3 Collection."""
    collections = {c["name"]: c["collection"]
                   for c in json.loads((FIXTURES / "collection_cases.json").read_text())["collections"]}
    base = collections["cores3"]
    for case in cases["cases"] + cases["refused"]:
        if "collection_case" in case:
            case["collection"] = collections[case["collection_case"]]
        else:
            case["collection"] = {m[0]: (m[1] if len(m) == 2 else json.loads(json.dumps(base[m[0]])))
                                  for m in case["members"]}


# Each run has its own input file, so runs can go side by side.
INPUTS = itertools.count()


def run(executable: Path, directory: Path, kind: str, collection: str, line: int = LINE, chunk: int = 64,
        limit: int = LIMIT, fail_after: int = -1) -> bytes:
    path = directory / f"collection-{next(INPUTS)}.json"
    path.write_text(collection)
    result = subprocess.run([str(executable), "render", kind, str(path), str(line), str(chunk), str(limit),
                             str(fail_after)], capture_output=True)
    path.unlink()
    if result.returncode != 0:
        return f"crash {result.returncode} {result.stderr.decode(errors='replace')[:200]}".encode()
    return result.stdout


def compact(doc: dict) -> str:
    return json.dumps(doc, separators=(",", ":"), ensure_ascii=False)


def case_problems(executable: Path, directory: Path, cases: dict,
                  chunks: tuple[int, ...] = CHUNKS, first: bool = False) -> tuple[list[str], int]:
    """With first, returns at the first problem, which is all a mutant needs.
    Without it, the renders run side by side and are checked in order."""
    problems: list[str] = []
    count = 0
    jobs = []
    for case in cases["cases"]:
        texts = [("compact", compact(case["collection"])),
                 ("ascii", json.dumps(case["collection"], indent=2, ensure_ascii=True))]
        for kind in KINDS:
            for variant, text in texts:
                for chunk in chunks if variant == "compact" else chunks[-1:]:
                    jobs.append((kind, text, chunk))
    def render(job: tuple[str, str, int]) -> bytes:
        return run(executable, directory, job[0], job[1], chunk=job[2])

    if first:
        results = map(render, jobs)
    else:
        with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
            results = iter(list(pool.map(render, jobs)))
    for case in cases["cases"]:
        for kind, name in KINDS.items():
            want = case[kind].encode()
            for variant in ("compact", "ascii"):
                for chunk in chunks if variant == "compact" else chunks[-1:]:
                    got = next(results)
                    count += 1
                    if got != want:
                        problems.append(f"{case['name']} {kind} ({variant}, chunk {chunk}) "
                                        f"differs from portolan.mjs: {first_difference(got, want)}")
            for error in markdown_errors(name, case[kind], case["collection"]):
                problems.append(f"{case['name']} {kind} {error}")
            if first and problems:
                return problems, count
    for case in cases["refused"]:
        require(case["throws"], f"portolan.mjs renders the refused case {case['name']}")
        for kind in KINDS:
            got = run(executable, directory, kind, compact(case["collection"])).decode(errors="replace")
            count += 1
            if got.strip() != f"error {case['error']} sent 0":
                problems.append(f"{case['name']} {kind} gave {got[:100]}, want error {case['error']} sent 0")
            if first and problems:
                return problems, count
    return problems, count


def first_difference(got: bytes, want: bytes) -> str:
    a = got.decode(errors="replace").split("\n")
    b = want.decode().split("\n")
    for index, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return f"line {index + 1} {x[:90]!r} != {y[:90]!r}"
    return f"{len(a)} lines, not {len(b)}"


# ---- error paths ----

def gate_of(doc: dict, gate: object) -> None:
    doc["opensensor:primary"] = "pm25_ug_m3"
    column = next(c for c in doc["item_assets"]["data"]["table:columns"] if c["name"] == "pm25_ug_m3")
    column["opensensor:valid_when"] = gate


def target_problems(executable: Path, directory: Path, bases: list[dict]) -> tuple[list[str], int]:
    """The documents of the golden upload targets. test_upload.cpp proves that
    the board gives the glob and the scheme used here."""
    golden = json.loads(GOLDEN_TARGETS.read_text())
    accepted = golden["accepted"]
    problems, gateways, count = [], 0, 0

    def documents(base: dict, glob: str, schemes: dict) -> list[str]:
        doc = {**base, "storage:schemes": schemes, "partition:glob": glob}
        return [run(executable, directory, kind, compact(doc)).decode(errors="replace") for kind in KINDS]

    coop = next(case["storage_schemes"]["upload"] for case in accepted if case["target"]["kind"] == "sourcecoop")
    for base in bases:
        for case in accepted:
            target, count = case["target"], count + 1
            texts = documents(base, case["partition_glob"], case["storage_schemes"])
            where = f"{case['name']} for {base['id']}"
            if any(text.count(case["https"]) == 0 for text in texts):
                problems.append(f"{where} does not name {case['https']}")
            public = target.get("public_endpoint")
            if not public:
                continue
            upload = re.sub(r"^https?://(\{bucket\}\.)?", "", target["endpoint"])
            if public != target["endpoint"] and any(upload in text for text in texts):
                problems.append(f"{where} names the upload endpoint")
            if public == SOURCE_COOP:
                gateways += 1
                direct = {"upload": {**coop, "bucket": target["bucket"]}}
                if texts != documents(base, case["partition_glob"], direct):
                    problems.append(f"{where} is not the text of a sourcecoop target")
    require(gateways == 3 * len(bases), f"{gateways} gateways in front of source.coop, not 3 for each board")
    return problems, count


def error_cases(base: dict) -> list[tuple[str, str, str]]:
    """(name, Collection text, error name) for inputs the renderer refuses
    where portolan.mjs would print `undefined` or other text no reader
    wants."""
    def edited(edit) -> str:
        doc = json.loads(json.dumps(base))
        edit(doc)
        return compact(doc)
    good = compact(base)
    return [
        ("not JSON", good[:-1], "bad-collection"),
        ("an array", "[" + good + "]", "bad-collection"),
        ("a key named twice", good[:-1] + ',"license":"x"}', "bad-collection"),
        ("title not text", edited(lambda d: d.__setitem__("title", 5)), "bad-collection"),
        ("no description", edited(lambda d: d.pop("description")), "bad-collection"),
        ("interval with an exponent", good.replace('"opensensor:sample_interval_s":10',
                                                   '"opensensor:sample_interval_s":1e1'), "bad-collection"),
        ("interval as text", edited(lambda d: d.__setitem__("opensensor:sample_interval_s", "10")),
         "bad-collection"),
        ("escaped id", good.replace(f'"id":"{base["id"]}"', '"id":"\\u0033' + base["id"][1:] + '"'),
         "bad-collection"),
        ("no start", edited(lambda d: d["extent"]["temporal"].__setitem__("interval", [[None, None]])),
         "bad-collection"),
        ("host without contact", edited(lambda d: d["providers"][-1].pop("url")), "bad-collection"),
        ("provider not an object", edited(lambda d: d["providers"].insert(0, "x")), "bad-collection"),
        ("column without type", edited(lambda d: d["item_assets"]["data"]["table:columns"][0].pop("type")),
         "bad-collection"),
        ("column unit null", edited(lambda d: d["item_assets"]["data"]["table:columns"][0].__setitem__(
            "unit", None)), "bad-collection"),
        ("column title a number", edited(lambda d: d["item_assets"]["data"]["table:columns"][0].__setitem__(
            "title", 3)), "bad-collection"),
        ("no primary datetime", edited(lambda d: d["item_assets"]["data"].pop("table:primary_datetime")),
         "bad-collection"),
        ("storage entry not an object", edited(lambda d: d["storage:schemes"].__setitem__("upload", 1)),
         "bad-collection"),
        ("gate a number", edited(lambda d: gate_of(d, 5)), "bad-collection"),
        ("gate without column", edited(lambda d: gate_of(d, {"finite": True})), "bad-collection"),
        ("gate finite as text", edited(lambda d: gate_of(d, {"column": "x", "finite": "yes"})), "bad-collection"),
        ("gate without equals", edited(lambda d: gate_of(d, {"column": "x"})), "bad-collection"),
        ("gate equals an object", edited(lambda d: gate_of(d, {"column": "x", "equals": {}})), "bad-collection"),
        ("gate equals minus zero", edited(lambda d: gate_of(d, {"column": "x", "equals": 0})).replace(
            '"equals":0', '"equals":-0'), "bad-collection"),
        ("folder with a line separator", edited(lambda d: d.__setitem__(
            "partition:glob", d["partition:glob"].replace("/thing=", "\u2028/thing="))), "no-access"),
        ("glob with no folder", edited(lambda d: d.__setitem__(
            "partition:glob", "s3://walkthru-earth/year=*/month=*/day=*/*.parquet")), "no-access"),
    ]


def error_problems(executable: Path, directory: Path, base: dict,
                   first: bool = False) -> tuple[list[str], int]:
    """With first, returns at the first problem, which is all a mutant needs."""
    problems: list[str] = []
    count = 0
    for name, text, error in error_cases(base):
        for kind in KINDS:
            got = run(executable, directory, kind, text).decode(errors="replace")
            count += 1
            if got.strip() != f"error {error} sent 0":
                problems.append(f"{name} {kind} gave {got[:100]}, want error {error} sent 0")
            if first and problems:
                return problems, count
    # A gate equals that portolan.mjs prints as its JSON text.
    for equals, want in [(True, "pms = true)"), (None, "pms = 'null')"), (12, "pms = 12)"),
                         ("a'b", "pms = 'a''b')")]:
        doc = json.loads(json.dumps(base))
        gate_of(doc, {"column": "pms", "equals": equals})
        got = run(executable, directory, "agents", compact(doc)).decode()
        count += 1
        if f"FILTER (WHERE {want} AS mean_pm25_ug_m3" not in got:
            problems.append(f"gate equals {equals!r} gave no FILTER (WHERE {want}")
        if first and problems:
            return problems, count
    # Only AGENTS.md holds the gate, so only it is refused, as in portolan.mjs.
    # U+00A0 is the first character after the control characters.
    for equals, control in [("a\nb", True), ("a\x85b", True), ("a\xa0b", False)]:
        doc = json.loads(json.dumps(base))
        gate_of(doc, {"column": "pms", "equals": equals})
        for kind, refused in [("readme", False), ("agents", control)]:
            got = run(executable, directory, kind, json.dumps(doc)).decode(errors="replace")
            count += 1
            if (got.strip() == "error bad-collection sent 0") != refused:
                problems.append(f"gate equals {equals!r} gave {got[:80]!r} for {kind}")
            if first and problems:
                return problems, count
    # kMarkdownLineBytes fits a description of 2000 bytes that all escape,
    # and refuses one past the buffer.
    for size, want in [(2000, None), (2100, "error line-too-long sent 0")]:
        doc = json.loads(json.dumps(base))
        doc["description"] = "|" * size
        got = run(executable, directory, "readme", compact(doc)).decode(errors="replace")
        count += 1
        fits = not got.startswith(("error", "crash")) and "\\|" * 8 in got
        if (got.strip() != want) if want else not fits:
            problems.append(f"a {size} byte description gave {got[:80]!r}")
        if first and problems:
            return problems, count
    text = compact(base)
    for kind in KINDS:
        full = run(executable, directory, kind, text)
        size = len(full)
        longest = max(len(line.encode()) for line in full.decode().split("\n"))
        for name, args, want in [
            ("one byte short", {"limit": size - 1}, b"error overflow sent 0"),
            ("exact limit", {"limit": size}, full),
            ("sink refuses at once", {"fail_after": 0}, b"error sink sent 0"),
            ("sink refuses later", {"fail_after": 3}, b"error sink sent 192"),
            ("no staging", {"chunk": 0}, full),
        ]:
            got = run(executable, directory, kind, text, **args)
            count += 1
            if got.strip() != want.strip():
                problems.append(f"{kind} {name} gave {got[:80]!r}")
            if first and problems:
                return problems, count
        # The longest line before the wrap is at least the longest output
        # line, so a buffer that short fails and sends nothing.
        got = run(executable, directory, kind, text, line=longest - 1)
        count += 1
        if got.strip() != b"error line-too-long sent 0":
            problems.append(f"{kind} short line buffer gave {got[:80]!r}")
    return problems, count


# ---- the markdownErrors port catches what it must ----

def checker_proofs(case: dict) -> None:
    doc = case["collection"]
    for kind, name in KINDS.items():
        text = case[kind]
        require(not markdown_errors(name, text, doc), f"{case['name']} {kind} fails markdown_errors")
        for edit, what in [
            (lambda t: t.replace("\n## " + SECTIONS[name][2] + "\n", "\n## Other\n"), "a missing section"),
            (lambda t: t.split("\n", 1)[1], "no title heading"),
            (lambda t: t.replace(doc["partition:glob"], "s3://x"), "no glob"),
        ]:
            require(bool(markdown_errors(name, edit(text), doc)), f"markdown_errors misses {what} in {kind}")
    require(bool(markdown_errors("collectionReadme", case["readme"].replace(
        f"`{doc['item_assets']['data']['table:columns'][0]['name']}`", "x"), doc)),
        "markdown_errors misses a column")
    require(bool(markdown_errors("collectionAgents", case["agents"].replace("union_by_name", "union"), doc)),
            "markdown_errors misses union_by_name")


# ---- build and mutants ----

def build(directory: Path, sanitize: bool, sources: Path = COMMON, name: str = "test") -> Path:
    executable = directory / f"markdown-{name}"
    command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-I", str(COMMON / "src"),
               "-I", str(sources / "stac/src")]
    if sanitize:
        command += SANITIZE
    if sources != COMMON:
        command.remove("-Werror")
        command.append("-w")
    command += [str(ROOT / "tools/test_stac_markdown.cpp"), str(sources / "stac/src/os_stac_markdown.cpp"),
                "-o", str(executable)]
    subprocess.run(command, check=True)
    return executable


SOURCE = "stac/src/os_stac_markdown.cpp"
MUTATIONS = [
    ("wrap at 121", SOURCE, "if (utf16_length(text) <= kMarkdownWidth) {",
     "if (utf16_length(text) <= kMarkdownWidth + 1) {"),
    ("count bytes as code units", SOURCE, "n += b >= 0xF0 ? 2 : 1;", "n += 1;"),
    ("break inside a code span", SOURCE, "if (c == ' ' && !code && depth == 0) {", "if (c == ' ' && depth == 0) {"),
    ("break inside a link", SOURCE, "if (c == ' ' && !code && depth == 0) {", "if (c == ' ' && !code) {"),
    ("no indent for list lines", SOURCE, 'text.starts_with("- ") ? "  " : ""', '""'),
    ("wrap a table row", SOURCE, "text.starts_with('|') || ", ""),
    ("wrap a fenced line", SOURCE, "if (fenced_ || fence ||", "if (fence ||"),
    ("skip the pipe escape", SOURCE, "c == '>' || c == '|' ||", "c == '>' ||"),
    ("keep a single SQL quote", SOURCE, "if (c == quote_)", "if (false)"),
    ("never quote an SQL name", SOURCE, "    return quoted('\"', [&] { raw(before).raw(name); });",
     "    return raw(before).raw(name);"),
    ("no quotes for a digit first", SOURCE, "!(first[0] >= '0' && first[0] <= '9') &&", ""),
    ("no check of the delete character", SOURCE, "b == 0x7F || ", ""),
    ("no check of a line break", SOURCE, "b < 0x20 || ", ""),
    ("control characters end one early", SOURCE, "b <= 0x9F", "b < 0x9F"),
    ("control characters end one late", SOURCE, "b <= 0x9F", "b <= 0xA0"),
    ("null gate without quotes", SOURCE, 'else if (doc.gate_equals == "null")', "else if (false)"),
    ("drop the surrogate pair", SOURCE, "c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);", ""),
    ("host name for the store", SOURCE, 'access.store = "Amazon S3";', 'access.store = "S3";'),
    ("custom title ignored", SOURCE, 'access.store = e.title.value_or("S3 compatible object storage");',
     'access.store = "S3 compatible object storage";'),
    ("path style for a bucket host", SOURCE, 'line.raw(", URL_STYLE \'").raw(vhost ? "vhost" : "path")',
     'line.raw(", URL_STYLE \'").raw("path")'),
    ("forget USE_SSL", SOURCE, 'line.raw(", USE_SSL false");', ""),
    ("keep {bucket}. in the host", SOURCE, "line.raw(host.substr(0, at)).raw(host.substr(at + 9));",
     "line.raw(host);"),
    ("mention storage for gs", SOURCE, "    access.has_entry = false;\n", ""),
    ("no FILTER", SOURCE, "    gate(md.more(), doc);\n", ""),
    ("ignore finite", SOURCE, "doc.gate_finite = finite == \"true\";", "doc.gate_finite = false;"),
    ("credit producers", SOURCE, 'names(md.line().raw("Credit "), doc.providers, "licensor");',
     'names(md.line().raw("Credit "), doc.providers, "producer");'),
    ("host email first", SOURCE, "md.more().raw(url.empty() ? *plain_member(doc.host, \"email\") : url);",
     "md.more().raw(plain_member(doc.host, \"email\").value_or(url));"),
    ("list with commas only", SOURCE, 'line.raw(i + 1 == count ? " and " : ", ");', 'line.raw(", ");'),
    ("title over CF name", SOURCE, "title && title->size() > 2", "false"),
    ("first link only", SOURCE, "plain_member(link->value, \"type\") == type)", "true)"),
    ("send on the first pass", SOURCE, "for (const bool send : {false, true}) {", "for (const bool send : {true}) {"),
]


def mutation_proofs(directory: Path, cases: dict, base: dict) -> None:
    def prove(index: int, name: str, relative: str, old: str, new: str) -> list[str]:
        # Each mutant has its own folder for its sources, binary and inputs,
        # so mutants run side by side.
        sources = directory / f"mutant-{index}"
        shutil.copytree(COMMON / "stac/src", sources / "stac/src")
        target = sources / relative
        text = target.read_text()
        require(text.count(old) == 1, f"mutation '{name}' text is not in {relative} once")
        target.write_text(text.replace(old, new))
        executable = build(sources, False, sources, f"mutant-{index}")
        # One problem catches a mutant, so each check returns at its first.
        problems, _ = case_problems(executable, sources, cases, chunks=(64,), first=True)
        return problems or error_problems(executable, sources, base, first=True)[0]

    with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        futures = [pool.submit(prove, index, *mutation) for index, mutation in enumerate(MUTATIONS)]
        for (name, *_), future in zip(MUTATIONS, futures):
            problems = future.result()
            require(bool(problems), f"mutation '{name}' was not caught")
            print(f"stac markdown mutation caught: {name} ({problems[0][:90]})")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--skip-mutations", action="store_true")
    args = parser.parse_args()
    manifest()
    cases = json.loads((FIXTURES / "markdown_cases.json").read_text())
    require(cases["portolan_sha256"] == PORTOLAN_SHA256, "markdown_cases.json is not from portolan.mjs at 770f0886")
    resolve_collections(cases)
    names = [case["name"] for case in cases["cases"]]
    require(len(set(names)) == len(names), "markdown case names repeat")
    base = next(case for case in cases["cases"] if case["name"] == "cores3")
    for case in cases["cases"]:
        checker_proofs(case)
    with tempfile.TemporaryDirectory(prefix="os-stac-markdown-test-") as temporary:
        directory = Path(temporary)
        executable = build(directory, args.sanitize)
        subprocess.run([str(executable), "unit"], check=True)
        problems, count = case_problems(executable, directory, cases)
        require(not problems, "Markdown differs from portolan.mjs\n" + "\n".join(problems[:20]))
        print(f"stac markdown: {count} renders equal portolan.mjs or are refused as it throws, "
              f"and pass markdownErrors")
        boards = [case["collection"] for case in cases["cases"] if case["name"] in ("cores3", "waveshare", "crowpanel")]
        require(len(boards) == 3, "a base case of a board is missing")
        problems, targets = target_problems(executable, directory, boards)
        require(not problems, "golden upload targets\n" + "\n".join(problems[:20]))
        print(f"stac markdown: {targets} golden upload targets name the place people read at")
        problems, errors = error_problems(executable, directory, base["collection"])
        require(not problems, "error paths\n" + "\n".join(problems[:20]))
        print(f"stac markdown: {errors} error and edge inputs give their own result")
        if not args.skip_mutations:
            mutation_proofs(directory, cases, base["collection"])
    print("stac-markdown-test: passed")


if __name__ == "__main__":
    main()
