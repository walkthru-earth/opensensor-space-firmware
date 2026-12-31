"""Build and run one fake-bus test of the pinned sensor codecs; no device is accessed.

The drivers and parsers come from walkthru-earth/embedded-sensor-codecs at the
commit every board dependencies.lock names (tools/sensor_codecs_library.py).
Each test is tools/test_<name>.cpp, and the PMS frame test also links the
library's pms_frame.cpp.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from host_cxx import CXX_STD
import sensor_codecs_library

# Test name to (source under tools/, links the library sources, pass line).
TESTS = {
    "pms_frame": ("test_pms_frame.cpp", True,
                  "Plantower frame models, resync, noise and both length guards passed"),
    "pms_wake": ("test_pms_wake.cpp", False,
                 "Plantower warm-up from wake, stale rewake and int64 edges passed"),
    "ltr553": ("test_ltr553.cpp", False,
               "LTR553 setup, rollback, freshness, gain and saturation passed"),
    "max17048": ("test_max17048.cpp", False,
                 "MAX17048 decode bounds, register order, extended registers, "
                 "RI clear, IO failures and unset IO passed"),
    "sen6x": ("test_sen6x.cpp", False,
              "SEN6x framing, CRC, decode, status, text, board probe, product type without 0x "
              "and conditioning window passed"),
}

# Calls no board makes. The result of identify(), the heater calls and run_scan()
# can differ since codecs 1.3.0. assume_variant() did not change, but it sets a
# variant and so turns on the command gates. Before a board makes one, read "No
# board calls" in firmware/common/sensors/AGENTS.md, test the new path and take
# the name out of this list. This is a plain text search for `name(`. It does not
# see a function pointer or a macro.
UNUSED = re.compile(r"\b(identify|assume_variant|activate_sht_heater|sht_heater_measurements|run_scan)\s*\(")


def unused_calls(text: str) -> list[str]:
    """The UNUSED names that C++ `text` calls outside of comments."""
    return UNUSED.findall(re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.DOTALL))


def check_unused_calls(root: Path) -> None:
    if unused_calls("// identify()\nauto who = sen6x.identify();\nrun_scan (plan);") != ["identify", "run_scan"]:
        raise SystemExit("the search for unused codecs calls does not work")
    sources = [path for pattern in ("*.cpp", "*.h", "*.inc") for path in (root / "firmware").rglob(pattern)
               if not {"managed_components", "build", "vendor"} & set(path.relative_to(root).parts)]
    if not any(path.name == "sensor_bringup.h" for path in sources):
        raise SystemExit("the search for unused codecs calls misses the board sources")
    found = [f"{path.relative_to(root)} calls {name}()" for path in sorted(sources)
             for name in unused_calls(path.read_text())]
    if found:
        raise SystemExit("\n".join([*found, "see UNUSED in tools/test_sensor_codecs.py"]))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", choices=sorted(TESTS))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    source, links, passed = TESTS[args.name]
    if args.name == "sen6x":
        check_unused_calls(root)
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
