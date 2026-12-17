"""Exercise the shared notice set: fixed bits, priority and screen copy."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
import boards
from host_cxx import CXX_STD


# Every board with a screen shows the logger's top notice (0005). The
# e-paper boards feed it to the shared UI, the CoreS3 prints its English line.
# Keyed by board alias, the app path comes from board.json.
SCREEN_WIRING = {
    "cores3":
        r"opensensor::notice::top\(oslogger::notices\(\)\)[\s\S]{0,200}"
        r"opensensor::notice::english\(",
    "crowpanel":
        r"next\.notice = opensensor::notice::top\(oslogger::notices\(\)\);",
    "epaper397":
        r"next\.notice = opensensor::notice::top\(oslogger::notices\(\)\);",
}


def board_main(root: Path, alias: str) -> tuple[str, str]:
    relative = f"{boards.find(alias, root).app}/main.cpp"
    return relative, (root / relative).read_text(encoding="utf-8")


def check_screen_wiring(root: Path) -> None:
    for alias, pattern in SCREEN_WIRING.items():
        relative, source = board_main(root, alias)
        if not re.search(pattern, source):
            raise SystemExit(f"FAIL {relative} does not show the top notice")
    # A notice change redraws the e-paper at once, past the refresh setting.
    for alias in ("crowpanel", "epaper397"):
        relative, source = board_main(root, alias)
        if "current.notice != drawn.notice" not in source:
            raise SystemExit(f"FAIL {relative} waits to redraw a new notice")


# The worker mirrors where the next commit goes on every path that updates
# rows_writable, and notices() hands it to derive_notices() (#216). Without
# them bit 4 never rises and the host tests of derive_notices() still pass.
FLASH_FALLBACK_WIRING = (
    (r"rows_writable = can_commit\(storage_ready\);\s*"
     r"rows_to_flash = commit_to_flash\(\);\s*\+\+dropped;\s*continue;",
     "the dropped row path mirrors rows_to_flash beside rows_writable"),
    (r"rows_writable = can_commit\(storage_ready\);\s*"
     r"rows_to_flash = commit_to_flash\(\);\s*storage_decided = true;",
     "the worker pass mirrors rows_to_flash beside rows_writable"),
    (r"opensensor::notice::Set notices\(\) \{[\s\S]{0,600}?"
     r"\.rows_to_flash = rows_to_flash\.load\(\)",
     "notices() passes rows_to_flash to derive_notices()"),
)


def check_flash_fallback_wiring(root: Path) -> None:
    relative = "firmware/common/logger/src/os_logger.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    for pattern, what in FLASH_FALLBACK_WIRING:
        if len(re.findall(pattern, source)) != 1:
            raise SystemExit(f"FAIL {relative}: {what}")
    if len(re.findall(r"(?<![.\w])rows_to_flash = ", source)) != 2:
        raise SystemExit(f"FAIL {relative}: rows_to_flash is written only by "
                         "the two worker mirrors")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    check_screen_wiring(root)
    check_flash_fallback_wiring(root)
    with tempfile.TemporaryDirectory(prefix="os-notices-") as directory:
        executable = Path(directory) / "notices-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(common / "src"),
                   str(common / "logger/tests/test_notices.cpp"),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("Notices: fixed bits, priority order, idempotent raise, screen "
          "copy, screen wiring and flash fallback wiring passed")


if __name__ == "__main__":
    main()
