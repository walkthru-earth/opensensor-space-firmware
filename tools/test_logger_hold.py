"""Exercise the PSRAM hold ring for rows taken before the first UTC anchor."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD


# The wiring in os_logger.cpp no host test runs (final review, 2026-12-15).
LOGGER_PINS = {
    # A row is stamped with the anchor even when it is held behind earlier
    # rows, so LIVE keeps its UTC during the drain, which restamps it.
    "collect stamps every row with the current anchor":
        r"stamp_clock\(row, generation, source, mono_anchor, utc_anchor\);",
    # The setup check reads the same location snapshot as the row labels.
    "the setup check uses the row's own location":
        r"::config::setup_pending\(labels\.location, ::config::setup_record\(\)\)",
    # Held rows wait while no root can take them, instead of dropping in the
    # worker.
    "the drain waits for a writable root":
        r"if \(!generation \|\| !rows_writable\.load\(\)\)\s*return;",
}


def check_logger_wiring(root: Path) -> None:
    source = (root / "firmware/common/logger/src/os_logger.cpp").read_text(
        encoding="utf-8")
    for what, pattern in LOGGER_PINS.items():
        # The stamp call stands in collect() and in drain_hold().
        want = 2 if what.startswith("collect stamps") else 1
        if len(re.findall(pattern, source)) < want:
            raise SystemExit(f"FAIL os_logger.cpp: {what}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    check_logger_wiring(root)
    with tempfile.TemporaryDirectory(prefix="os-logger-hold-") as directory:
        executable = Path(directory) / "hold-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(common / "src"), "-I", str(common / "logger/src"),
                   str(common / "logger/tests/test_hold.cpp"),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("Hold ring: packed widths, drop oldest, label slots, capacity "
          "bounds, ordered drain and logger wiring passed")


if __name__ == "__main__":
    main()
