"""Exercise the shared notice set: fixed bits, priority and screen copy."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD


# Every board with a screen shows the logger's top notice (0005). The
# e-paper boards feed it to the shared UI, the CoreS3 prints its English line.
SCREEN_WIRING = {
    "firmware/esp-idf-cores3/bringup/main.cpp":
        r"opensensor::notice::top\(oslogger::notices\(\)\)[\s\S]{0,200}"
        r"opensensor::notice::english\(",
    "firmware/esp-idf-crowpanel-epaper/logger/main.cpp":
        r"next\.notice = opensensor::notice::top\(oslogger::notices\(\)\);",
    "firmware/esp-idf-waveshare-epaper-397/logger/main.cpp":
        r"next\.notice = opensensor::notice::top\(oslogger::notices\(\)\);",
}


def check_screen_wiring(root: Path) -> None:
    for relative, pattern in SCREEN_WIRING.items():
        source = (root / relative).read_text(encoding="utf-8")
        if not re.search(pattern, source):
            raise SystemExit(f"FAIL {relative} does not show the top notice")
    # A notice change redraws the e-paper at once, past the refresh setting.
    for relative in list(SCREEN_WIRING)[1:]:
        source = (root / relative).read_text(encoding="utf-8")
        if "current.notice != drawn.notice" not in source:
            raise SystemExit(f"FAIL {relative} waits to redraw a new notice")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    check_screen_wiring(root)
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
          "copy and screen wiring passed")


if __name__ == "__main__":
    main()
