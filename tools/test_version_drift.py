"""Host tests for check_version_drift.py (#111).

The repo itself must be clean. Then a small fixture of claim texts is checked
clean, and each mutation of one claim or one fact must fail with the expected
message. Run with `pixi run version-drift-test`.
"""

from __future__ import annotations

from pathlib import Path
import subprocess
import sys

import check_version_drift as vd

CORES3 = vd.BoardFacts(slug="m5stack-cores3", project="firmware/esp-idf-cores3",
                       firmware="idf-cores3-parquet-v6.37", schema="cores3-telemetry-v6",
                       dictionary="cores3-telemetry-v8", columns=81)
PANEL = vd.BoardFacts(slug="elecrow-crowpanel-epaper-42", project="firmware/esp-idf-crowpanel-epaper",
                      firmware="idf-crowpanel-parquet-v0.5", schema="crowpanel-epaper-telemetry-v1",
                      dictionary="crowpanel-epaper-telemetry-v1", columns=39)
FACTS = vd.Facts(boards=(CORES3, PANEL), idf="6.1.1",
                 components={"m5stack/m5unified": "0.3.1", "m5stack/m5gfx": "0.3.1", "espressif/mdns": "1.16.0",
                             "espressif/led_strip": "3.1.1", "embedded-h3-location": "v2.1.0", "lz4": "1.11.0"})

README = """# opensensor-space-firmware

## Status

| Board app | Firmware | Schema and dictionary | Columns | Sensor set 1 | Hardware evidence |
| --- | --- | --- | --- | --- | --- |
| [M5Stack CoreS3](firmware/esp-idf-cores3/README.md) | v6.37 | `cores3-telemetry-v6`, `cores3-telemetry-v8` | 81 | PM | v6.21 on 2026-10-26 |
| [CrowPanel](firmware/esp-idf-crowpanel-epaper/README.md) | v0.5 | `crowpanel-epaper-telemetry-v1`, `crowpanel-epaper-telemetry-v1` | 39 | SEN63C | None |

## Quick start

| [Not a status row](docs/README.md) | v9.9 | x | 1 | y | z |
"""
CORES3_README = """# CoreS3

The current source is a pure **ESP-IDF 6.1.1** application, firmware identity
**`idf-cores3-parquet-v6.37`**, with an **81-column** CoreS3 schema
`cores3-telemetry-v6` and dictionary `cores3-telemetry-v8`. Since v6.12 the
instants are microseconds. M5Unified **0.3.1** and M5GFX **0.3.1** are native.
Location uses embedded-h3-location **v2.1.0**. LZ4 is vendored **1.11.0**.
See [SD guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/storage/sdmmc.html).
"""
CORES3_AGENTS = "- Current firmware is `idf-cores3-parquet-v6.37`, schema v6/dictionary v8 with\n  81 fields.\n"
COMMON = ("CoreS3 retains its 81-column `cores3-telemetry-v6` schema with dictionary v8.\n"
          "Connectivity uses managed mDNS **1.16.0** and led_strip **3.1.1**. Arduino used M5Unified 0.2.21.\n")
TEXTS = {
    "README.md": README,
    "firmware/esp-idf-cores3/README.md": CORES3_README,
    "firmware/esp-idf-cores3/AGENTS.md": CORES3_AGENTS,
    "firmware/common/README.md": COMMON,
    # Not a claim file, so stale text here is never read.
    "docs/history/cores3-arduino-app.md": "`idf-cores3-parquet-v6.9`, ESP-IDF 5.5.5, M5Unified **0.2.21**\n",
}

# (file, old, new, expected message fragment)
MUTATIONS = [
    ("README.md", "| v6.37 |", "| v6.34 |", "README.md:7: m5stack-cores3 firmware v6.34, the code says v6.37"),
    ("README.md", "`cores3-telemetry-v6`, `cores3-telemetry-v8`", "`cores3-telemetry-v6`, `cores3-telemetry-v7`",
     "schema and dictionary"),
    ("README.md", "| 81 |", "| 80 |", "columns 80, the code has 81 FIELD rows"),
    ("README.md", "| [CrowPanel](firmware/esp-idf-crowpanel-epaper/README.md) | v0.5", "| [CrowPanel](x.md) | v0.5",
     "status row names no board app"),
    ("README.md", "## Quick start", "| [Again](firmware/esp-idf-cores3/README.md) | v6.37 | "
     "`cores3-telemetry-v6`, `cores3-telemetry-v8` | 81 | PM | x |\n\n## Quick start", "second status row"),
    ("firmware/esp-idf-cores3/README.md", "idf-cores3-parquet-v6.37", "idf-cores3-parquet-v6.36",
     "idf-cores3-parquet-v6.36, the code says idf-cores3-parquet-v6.37"),
    ("firmware/esp-idf-cores3/README.md", "idf-cores3-parquet-v6.37", "idf-core3-parquet-v6.37", "names no board"),
    ("firmware/esp-idf-cores3/README.md", "`cores3-telemetry-v8`", "`cores3-telemetry-v9`",
     "cores3-telemetry-v9, the code says"),
    ("firmware/esp-idf-cores3/README.md", "`cores3-telemetry-v8`", "`core-telemetry-v8`",
     "names no board schema or dictionary"),
    ("firmware/esp-idf-cores3/README.md", "**81-column**", "**77-column**", "77-column, the code has 81"),
    ("firmware/esp-idf-cores3/README.md", "**ESP-IDF 6.1.1**", "**ESP-IDF 6.1.2**", "ESP-IDF 6.1.2, tools/"),
    ("firmware/esp-idf-cores3/README.md", "/en/v6.1.1/", "/en/v6.1.0/", "ESP-IDF 6.1.0"),
    ("firmware/esp-idf-cores3/README.md", "M5Unified **0.3.1**", "M5Unified **0.3.0**", "M5Unified 0.3.0, the pin is 0.3.1"),
    ("firmware/esp-idf-cores3/README.md", "M5GFX **0.3.1**", "M5GFX **0.2.28**", "M5GFX 0.2.28"),
    ("firmware/esp-idf-cores3/README.md", "embedded-h3-location **v2.1.0**", "embedded-h3-location **v2.0.0**",
     "embedded-h3-location v2.0.0"),
    ("firmware/esp-idf-cores3/README.md", "LZ4 is vendored **1.11.0**", "LZ4 is vendored **1.10.0**", "LZ4 1.10.0"),
    ("firmware/esp-idf-cores3/AGENTS.md", "schema v6/dictionary v8", "schema v6/dictionary v7",
     "schema v6/dictionary v7, the code says"),
    ("firmware/common/README.md", "dictionary v8", "dictionary v7", "with dictionary v7, the code says cores3-telemetry-v8"),
    ("firmware/common/README.md", "81-column", "82-column", "82-column m5stack-cores3, the code has 81"),
    ("firmware/common/README.md", "mDNS **1.16.0**", "mDNS **1.15.1**", "mDNS 1.15.1, the pin is 1.16.0"),
    ("firmware/common/README.md", "led_strip **3.1.1**", "led_strip **3.0.0**", "led_strip 3.0.0"),
]


def check_repo() -> None:
    facts = vd.read_facts(vd.ROOT)
    assert {b.slug for b in facts.boards} == {b.slug for b in vd.boards.boards(vd.ROOT)}, facts.boards
    assert facts.idf and all(b.columns > 0 for b in facts.boards), facts
    for key in vd.COMPONENT_NAMES.values():
        assert key in facts.components, key
    found = vd.check(vd.load_texts(vd.ROOT, facts), facts)
    assert found == [], "\n".join(found)
    # Every board's own docs are claim files, and dated history never is.
    names = vd.claim_files(facts)
    assert all(name in names for b in facts.boards for name in b.own_files), names
    assert not any(name.startswith("docs/history/") or name.endswith("bench-verified.md") for name in names), names


def check_fixture() -> None:
    assert vd.check(TEXTS, FACTS) == [], vd.check(TEXTS, FACTS)
    for name, old, new, expected in MUTATIONS:
        assert TEXTS[name].count(old) >= 1, (name, old)
        texts = dict(TEXTS)
        texts[name] = texts[name].replace(old, new, 1)
        found = vd.check(texts, FACTS)
        assert found and any(expected in line for line in found), (name, old, new, found)
    # A board with no status row fails, and a fact change fails every stale claim.
    texts = dict(TEXTS)
    texts["README.md"] = "\n".join(line for line in README.splitlines() if "CrowPanel" not in line)
    assert vd.check(texts, FACTS) == ["README.md: the status table has no row for elecrow-crowpanel-epaper-42"]
    bumped = vd.Facts(boards=(vd.BoardFacts(**{**CORES3.__dict__, "firmware": "idf-cores3-parquet-v6.38"}), PANEL),
                      idf=FACTS.idf, components=FACTS.components)
    found = vd.check(TEXTS, bumped)
    assert len(found) == 3 and all("v6.3" in line for line in found), found
    assert vd.check(TEXTS, vd.Facts(boards=FACTS.boards, idf="6.2.0", components=FACTS.components)) != []


def check_exit_code() -> None:
    script = Path(__file__).resolve().parent / "check_version_drift.py"
    result = subprocess.run([sys.executable, str(script)], capture_output=True, text=True)
    assert result.returncode == 0 and result.stdout == "", result
    result = subprocess.run([sys.executable, str(script), "extra"], capture_output=True, text=True)
    assert result.returncode == 2, result


def main() -> None:
    check_repo()
    check_fixture()
    check_exit_code()
    print(f"PASS version drift, repo clean, {len(MUTATIONS)} mutations fail, history never read")


if __name__ == "__main__":
    main()
