"""Host checks for shared numeric rows, UTC helpers and archive wire primitives.

Synthetic tests do not establish board radio, sensor, SD or power-loss behavior.
"""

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
    # The clock headers compile alone, so they never lean on include order.
    with tempfile.TemporaryDirectory(prefix="aq-common-alone-") as directory:
        for header in ("utc_clock.h", "time_sync.h", "os_crc32.h"):
            alone = Path(directory) / f"{Path(header).stem}_alone.cpp"
            alone.write_text(f'#include "{header}"\n')
            subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                            "-I", str(root / "firmware/common/src"), str(alone)], check=True)
    sources = {"common": "tools/test_common.cpp", "crc32": "tools/test_crc32.cpp"}
    builds = [("common", "loop", [])]
    # The shared CRC-32 is built twice. The second build swaps in the ROM
    # routine the device calls, through a host stand-in.
    builds += [("crc32", "loop", []),
               ("crc32", "rom", ["-DOS_CRC32_ROM", "-I", str(root / "tools/rom_crc_host_fake")])]
    for name, variant, extra in builds:
        with tempfile.TemporaryDirectory(prefix="aq-common-test-") as directory:
            executable = Path(directory) / f"{name}-test-{variant}"
            command = [
                "clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                "-I", str(root / "firmware/common/src"), *extra,
                str(root / sources[name]), "-o", str(executable),
            ]
            if args.sanitize:
                command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            subprocess.run(command, check=True)
            subprocess.run([str(executable)], check=True)
    print("Shared sample, UTC, wire and archive checks and the shared CRC-32 (loop and ROM routine) passed")


if __name__ == "__main__":
    main()
