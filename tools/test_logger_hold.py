"""Exercise the PSRAM hold ring for rows taken before the first UTC anchor."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import tempfile
from host_cxx import CXX_STD


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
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
          "bounds and ordered drain passed")


if __name__ == "__main__":
    main()
