"""Build and run one fake-bus test of the pinned sensor codecs; no device is accessed.

The drivers and parsers come from walkthru-earth/embedded-sensor-codecs at the
commit every board dependencies.lock names (tools/sensor_codecs_library.py).
Each test is tools/test_<name>.cpp, and the PMS frame test also links the
library's pms_frame.cpp.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import tempfile

from host_cxx import CXX_STD
import sensor_codecs_library

# Test name to (source under tools/, links the library sources, pass line).
TESTS = {
    "pms_frame": ("test_pms_frame.cpp", True,
                  "Plantower frame models, resync, noise, both length guards and command answer counting passed"),
    "pms_wake": ("test_pms_wake.cpp", False,
                 "Plantower warm-up from wake, stale rewake and int64 edges passed"),
    "ltr553": ("test_ltr553.cpp", False,
               "LTR553 setup, rollback, freshness, gain and saturation passed"),
    "max17048": ("test_max17048.cpp", False,
                 "MAX17048 decode bounds, register order, extended registers, "
                 "RI clear, IO failures and unset IO passed"),
    "sen6x": ("test_sen6x.cpp", False,
              "SEN6x framing, CRC, decode, status, text and conditioning window passed"),
}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", choices=sorted(TESTS))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    source, links, passed = TESTS[args.name]
    with tempfile.TemporaryDirectory(prefix=f"os-{args.name}-test-") as directory:
        executable = Path(directory) / f"{args.name}-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   *sensor_codecs_library.include_flags(root),
                   str(root / "tools" / source),
                   *(sensor_codecs_library.sources(root) if links else []),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print(passed)


if __name__ == "__main__":
    main()
