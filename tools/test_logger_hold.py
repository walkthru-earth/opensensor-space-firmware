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
        r"::config::setup_pending\(labels\.location, labels\.setup\)",
    # Held rows wait while no root can take them, instead of dropping in the
    # worker.
    # A battery pause holds the drain too (#167).
    "the drain waits for a writable root and no battery pause":
        r"if \(!rows_writable\.load\(\) \|\| battery_paused\.load\(\)\)\s*return;",
    # Each enqueue checks again, a pass can stop the worker taking rows, and
    # a critical battery can pause between two rows.
    "the drain rechecks before every enqueue":
        r"if \(!rows_writable\.load\(\) \|\| battery_paused\.load\(\) \|\|\s*"
        r"!work::enqueue\(samples, &row, worker_wakeup\)\)",
    # The battery pause (#167). A paused row is neither stored nor held, and
    # the check comes before the setup and hold branches.
    "collect stores and holds nothing during a battery pause":
        r"if \(battery_paused\.load\(\)\) \{\s*fate = \"battery\";\s*\} else if "
        r"\(admit == hold::Admit::Skip\)",
    # No flash copy back starts during a pause.
    "the copy back waits for a battery pause to end":
        r"!emergency_close\.preempt\(uptime_ms\(\)\) && !battery_paused\.load\(\);",
    # The worker closes a file that queued rows reopened, once per pause.
    "the worker sweeps each pause once":
        r"pause_sweep\.due\(pause_generation\.load\(\), battery_paused\.load\(\),",
    # report_battery sets the pause before it wakes the worker.
    "the pause is raised before the worker wakes":
        r"pause_generation\.fetch_add\(1\);\s*battery_paused = true;\s*if \(worker_wakeup\)",
    # Rows taken before the first anchor are dated from it, rows held after
    # it keep the anchor they were stamped with when taken.
    # set_clock() pins the first accepted anchor of the boot under the clock
    # lock, so two anchors before one drain pass still date held rows from
    # the first.
    "set_clock pins the first accepted anchor":
        r"first_anchor = hold::pin_first\(\s*first_anchor,",
    "the drain dates undated rows from the pinned first anchor":
        r"first = first_anchor;",
    "the drain keeps a stamp made at capture":
        r"if \(row\.data\[clock_epoch\] == 0\)",
    # The worker mirrors writability, and where rows go (#216), before it
    # drops an unfitted row too.
    "the worker publishes writability on the early drop":
        r"rows_writable = can_commit\(storage_ready\);\s*"
        r"rows_to_flash = commit_to_flash\(\);\s*\+\+dropped;\s*continue;",
}


def check_logger_wiring(root: Path) -> None:
    source = (root / "firmware/common/logger/src/os_logger.cpp").read_text(
        encoding="utf-8")
    for what, pattern in LOGGER_PINS.items():
        if not re.search(pattern, source):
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
