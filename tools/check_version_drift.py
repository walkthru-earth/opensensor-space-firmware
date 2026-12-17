"""Fail when a current doc names a version the code no longer has (#111).

The root README status table is the single source of truth for board
versions, and a few current docs still repeat them. This check ties each
repeat to the code, so a release that bumps the code without the docs fails.

Sources of truth
  board identity   kFirmware, kSchemaName and kDictionaryVersion in each
                   board app's telemetry_contract.h, and the FIELD row count
                   of its telemetry_fields.inc
  ESP-IDF          ESP_IDF_VERSION in tools/idf-dependencies.lock
  components       the exact `==X` pins in the idf_component.yml files we own,
                   the embedded-h3-location tag and LZ4_VERSION in the board
                   dependencies.env files

Claims checked, only in current docs (CLAIM_FILES plus each board's app
README and AGENTS.md and its docs/boards/<slug>/README.md). Dated history
(docs/history/, bench records, the mobile migration log) is never read.
  status table     one row per board in the root README, with the firmware
                   version, the schema and dictionary names and the column
                   count of the code
  identity         every idf-<board>-parquet-v<version> names the current
                   kFirmware of a board
  schema names     every <family>-telemetry-v<n> names the current schema or
                   dictionary of a board
  dictionary       `<schema>` ... dictionary v<n>, and schema v<n>/dictionary
                   v<n> in a board's own files, match the code
  columns          N-column next to a schema name, and a bold **N-column** in
                   a board's own files, match the FIELD count
  ESP-IDF          ESP-IDF X.Y.Z and docs.espressif.com/projects/esp-idf/en/vX.Y.Z
  components       M5Unified, M5GFX, mDNS, led_strip, embedded-h3-location
                   and LZ4 followed by a bold **version**

Exit 0 when clean, 1 with one path:line per finding, 2 when the facts cannot
be read. Run with `pixi run version-drift`, tested by `pixi run
version-drift-test`.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import sys

import boards

ROOT = Path(__file__).resolve().parents[1]
# Current docs outside the board folders that repeat versions.
CLAIM_FILES = (
    "README.md",
    "AGENTS.md",
    "docs/README.md",
    "docs/shared/development.md",
    "firmware/common/README.md",
)
IDF_LOCK = "tools/idf-dependencies.lock"
H3_MANIFEST = "firmware/common/location/idf_component.yml"
CONTRACT = re.compile(r'\bk(Firmware|SchemaName|DictionaryVersion) =\s*"([^"]+)"')
IDENTITY = re.compile(r"\b(idf-[a-z0-9]+-parquet)-v(\d+(?:\.\d+)*)\b")
SCHEMA = re.compile(r"\b([a-z0-9]+(?:-[a-z0-9]+)*-telemetry)-v(\d+)\b")
IDF_CLAIMS = (
    re.compile(r"\bESP-IDF\s+\**(\d+\.\d+\.\d+)\b"),
    re.compile(r"docs\.espressif\.com/projects/esp-idf/en/v(\d+\.\d+\.\d+)/"),
)
# Doc name of a component to its key in Facts.components.
COMPONENT_NAMES = {
    "M5Unified": "m5stack/m5unified",
    "M5GFX": "m5stack/m5gfx",
    "mDNS": "espressif/mdns",
    "led_strip": "espressif/led_strip",
    "embedded-h3-location": "embedded-h3-location",
    "LZ4": "lz4",
}


class FactError(ValueError):
    """A source of truth is missing or ambiguous."""


@dataclass(frozen=True)
class BoardFacts:
    slug: str
    project: str  # firmware/esp-idf-<board>
    firmware: str  # kFirmware, idf-<board>-parquet-v<version>
    schema: str  # kSchemaName
    dictionary: str  # kDictionaryVersion
    columns: int  # FIELD rows in telemetry_fields.inc

    @property
    def version(self) -> str:
        """The README status table form of kFirmware, such as v6.37."""
        match = IDENTITY.fullmatch(self.firmware)
        return f"v{match.group(2)}" if match else self.firmware

    @property
    def own_files(self) -> tuple[str, ...]:
        """The current docs that belong to this board alone."""
        return (f"{self.project}/README.md", f"{self.project}/AGENTS.md", f"docs/boards/{self.slug}/README.md")


@dataclass(frozen=True)
class Facts:
    boards: tuple[BoardFacts, ...]
    idf: str
    components: dict[str, str]


def board_facts(root: Path, board: boards.Board) -> BoardFacts:
    header = root / board.app / "telemetry_contract.h"
    fields = root / board.app / "telemetry_fields.inc"
    try:
        text = header.read_text(encoding="utf-8")
        field_text = fields.read_text(encoding="utf-8")
    except OSError as error:
        raise FactError(f"{board.app}: {error}") from error
    found: dict[str, list[str]] = {}
    for name, value in CONTRACT.findall(text):
        found.setdefault(name, []).append(value)
    for name in ("Firmware", "SchemaName", "DictionaryVersion"):
        if len(found.get(name, [])) != 1:
            raise FactError(f"{board.app}/telemetry_contract.h must define k{name} once")
    if IDENTITY.fullmatch(found["Firmware"][0]) is None:
        raise FactError(f"{board.app}: kFirmware {found['Firmware'][0]!r} is not idf-<board>-parquet-v<version>")
    columns = len(re.findall(r"^FIELD\(", field_text, re.MULTILINE))
    if columns == 0:
        raise FactError(f"{board.app}/telemetry_fields.inc has no FIELD rows")
    return BoardFacts(slug=board.slug, project=board.project, firmware=found["Firmware"][0],
                      schema=found["SchemaName"][0], dictionary=found["DictionaryVersion"][0], columns=columns)


def read_facts(root: Path = ROOT) -> Facts:
    try:
        registry = boards.boards(root)
    except boards.BoardError as error:
        raise FactError(f"board registry, {error}") from error
    found = tuple(board_facts(root, board) for board in registry)
    lock = (root / IDF_LOCK).read_text(encoding="utf-8")
    idf = re.search(r"^ESP_IDF_VERSION=(\S+)$", lock, re.MULTILINE)
    if idf is None:
        raise FactError(f"{IDF_LOCK} has no ESP_IDF_VERSION")
    components: dict[str, str] = {}
    for path in sorted((root / "firmware").rglob("idf_component.yml")):
        if {"managed_components", "build"} & set(path.relative_to(root).parts):
            continue
        for name, version in re.findall(r'^\s+([\w.-]+/[\w.-]+):\s*"==([^"]+)"\s*$',
                                        path.read_text(encoding="utf-8"), re.MULTILINE):
            components[name] = version
    h3 = re.search(r'^\s+version:\s+"([^"]+)"\s*$', (root / H3_MANIFEST).read_text(encoding="utf-8"), re.MULTILINE)
    if h3 is not None:
        components["embedded-h3-location"] = h3.group(1)
    lz4 = {match for path in sorted((root / "firmware").glob("*/dependencies.env"))
           for match in re.findall(r"^LZ4_VERSION=(\S+)$", path.read_text(encoding="utf-8"), re.MULTILINE)}
    if len(lz4) == 1:
        components["lz4"] = lz4.pop()
    return Facts(boards=found, idf=idf.group(1), components=components)


def claim_files(facts: Facts) -> list[str]:
    names = list(CLAIM_FILES)
    for board in facts.boards:
        names += [name for name in board.own_files if name not in names]
    return names


def status_rows(text: str) -> list[tuple[int, list[str]]]:
    """Line number and cells of every body row of the root README status table."""
    rows = []
    in_status = False
    for number, line in enumerate(text.splitlines(), 1):
        if line.startswith("## "):
            in_status = line.strip() == "## Status"
            continue
        if in_status and line.startswith("| [") and line.rstrip().endswith("|"):
            rows.append((number, [cell.strip() for cell in line.strip().strip("|").split("|")]))
    return rows


def check_status_table(text: str, facts: Facts) -> list[str]:
    out = []
    seen: dict[str, int] = {}
    for number, cells in status_rows(text):
        where = f"README.md:{number}"
        board = next((b for b in facts.boards
                      if f"]({b.project}/" in cells[0] or f"](docs/boards/{b.slug}/" in cells[0]), None)
        if board is None:
            out.append(f"{where}: status row names no board app")
            continue
        if board.slug in seen:
            out.append(f"{where}: second status row for {board.slug}")
        seen[board.slug] = number
        if len(cells) < 4:
            out.append(f"{where}: status row for {board.slug} has {len(cells)} cells")
            continue
        if cells[1] != board.version:
            out.append(f"{where}: {board.slug} firmware {cells[1]}, the code says {board.version}")
        expected = f"`{board.schema}`, `{board.dictionary}`"
        if cells[2] != expected:
            out.append(f"{where}: {board.slug} schema and dictionary {cells[2]}, the code says {expected}")
        if cells[3] != str(board.columns):
            out.append(f"{where}: {board.slug} columns {cells[3]}, the code has {board.columns} FIELD rows")
    for board in facts.boards:
        if board.slug not in seen:
            out.append(f"README.md: the status table has no row for {board.slug}")
    return out


def check_text(name: str, text: str, facts: Facts) -> list[str]:
    out = []
    identities = {IDENTITY.fullmatch(b.firmware).group(1): b for b in facts.boards}
    families = {}
    for board in facts.boards:
        for value in (board.schema, board.dictionary):
            family = SCHEMA.fullmatch(value)
            if family is not None:
                families[family.group(1)] = board
    own = next((b for b in facts.boards if name in b.own_files), None)

    for number, line in enumerate(text.splitlines(), 1):
        where = f"{name}:{number}"
        for match in IDENTITY.finditer(line):
            board = identities.get(match.group(1))
            if board is None:
                out.append(f"{where}: {match.group(0)} names no board")
            elif match.group(0) != board.firmware:
                out.append(f"{where}: {match.group(0)}, the code says {board.firmware}")
        for match in SCHEMA.finditer(line):
            board = families.get(match.group(1))
            if board is None:
                out.append(f"{where}: {match.group(0)} names no board schema or dictionary")
            elif match.group(0) not in (board.schema, board.dictionary):
                out.append(f"{where}: {match.group(0)}, the code says {board.schema} and {board.dictionary}")
        for match in re.finditer(r"`(" + SCHEMA.pattern + r")`[^.\n]{0,40}?\bdictionary v(\d+)\b", line):
            board = families.get(match.group(2))
            if board is not None and board.schema == match.group(1):
                want = SCHEMA.fullmatch(board.dictionary)
                if want is not None and match.group(4) != want.group(2):
                    out.append(f"{where}: {board.schema} with dictionary v{match.group(4)}, "
                               f"the code says {board.dictionary}")
        for match in re.finditer(r"\b(\d+)-column\b[^.\n]{0,60}?`?(" + SCHEMA.pattern + r")`?", line):
            board = families.get(match.group(3))
            if board is not None and match.group(2) in (board.schema, board.dictionary) \
                    and int(match.group(1)) != board.columns:
                out.append(f"{where}: {match.group(1)}-column {board.slug}, the code has {board.columns} FIELD rows")
        if own is not None:
            for match in re.finditer(r"\*\*(\d+)-column\*\*", line):
                if int(match.group(1)) != own.columns:
                    out.append(f"{where}: {match.group(1)}-column, the code has {own.columns} FIELD rows")
            for match in re.finditer(r"\bschema v(\d+)/dictionary v(\d+)\b", line):
                schema, dictionary = SCHEMA.fullmatch(own.schema), SCHEMA.fullmatch(own.dictionary)
                if schema is not None and dictionary is not None \
                        and (match.group(1), match.group(2)) != (schema.group(2), dictionary.group(2)):
                    out.append(f"{where}: {match.group(0)}, the code says {own.schema} and {own.dictionary}")
        for pattern in IDF_CLAIMS:
            for match in pattern.finditer(line):
                if match.group(1) != facts.idf:
                    out.append(f"{where}: ESP-IDF {match.group(1)}, {IDF_LOCK} pins {facts.idf}")
        for label, key in COMPONENT_NAMES.items():
            pin = facts.components.get(key)
            if pin is None:
                continue
            for match in re.finditer(r"(?<![\w-])" + re.escape(label) + r"(?![\w-])[^*\n|]{0,24}?\*\*(v?\d+\.\d+\.\d+)\*\*",
                                     line):
                if match.group(1) != pin:
                    out.append(f"{where}: {label} {match.group(1)}, the pin is {pin}")
    return out


def check(texts: dict[str, str], facts: Facts) -> list[str]:
    """Every finding over the named texts. A name missing from texts is skipped."""
    out = []
    if "README.md" in texts:
        out += check_status_table(texts["README.md"], facts)
    for name in claim_files(facts):
        if name in texts:
            out += check_text(name, texts[name], facts)
    return out


def load_texts(root: Path, facts: Facts) -> dict[str, str]:
    texts = {}
    for name in claim_files(facts):
        path = root / name
        if path.is_file():
            texts[name] = path.read_text(encoding="utf-8")
    return texts


def main(argv: list[str]) -> int:
    if argv:
        print("usage: python tools/check_version_drift.py", file=sys.stderr)
        return 2
    try:
        facts = read_facts(ROOT)
    except (FactError, OSError) as error:
        print(f"!!! version drift check cannot read its sources, {error}", file=sys.stderr)
        return 2
    found = check(load_texts(ROOT, facts), facts)
    for finding in found:
        print(f"!!! {finding}")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
