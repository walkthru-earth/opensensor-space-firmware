"""Test physical UART provisioning with real validators/control actions and SDK fakes."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from h3_library import library_flags
from host_cxx import CXX_STD


# Every copy of a secret-bearing command is wiped after use (#258). Each
# pattern must match once in its file, and the wipe count is pinned, so a
# removed or moved wipe fails here, not only on a device.
LOGGER = "firmware/common/logger/src/os_logger.cpp"
PROVISION = "firmware/common/logger/src/os_logger_provision.cpp"
WIPES = (
    (LOGGER, r"apply_config_hex\(command\.text \+ 19\);[\s\S]{0,900}?"
             r"wipe_bytes\(command\.text\);\s*\} else if",
     "the worker wipes the config-hex command text"),
    (LOGGER, r"void poll\(\) \{[\s\S]*?wipe_bytes\(input\.text\);",
     "poll() wipes its line buffer"),
    (LOGGER, r"bool enqueue_request\(const ble::ControlRequest &request\) \{"
             r"[\s\S]{0,700}?const bool queued = work::enqueue\(commands, &command, "
             r"worker_wakeup\);\s*(?://[^\n]*\n\s*)*wipe_bytes\(command\.control\);\s*"
             r"return queued;",
     "enqueue_request() wipes its stack copy after queueing"),
    (LOGGER, r"serve_control\(command\.control, count, storage_ready\);\s*"
             r"wipe_bytes\(command\.control\);\s*continue;",
     "the worker wipes a served radio request"),
    (LOGGER, r"parked\.request = command\.control;\s*parked\.waiting = true;\s*"
             r"wipe_bytes\(command\.control\);\s*continue;",
     "the worker wipes a request it parks"),
    (LOGGER, r"serve_control\(parked\.request, count, storage_ready\);\s*"
             r"(?://[^\n]*\n\s*)*wipe_bytes\(parked\.request\);\s*continue;",
     "the worker wipes a parked request once served"),
    (LOGGER, r"xQueueReset\(commands\);\s*parked\.waiting = false;\s*"
             r"wipe_bytes\(parked\.request\);",
     "an archive erase wipes the dropped parked request"),
    (PROVISION, r"ble::ControlRequest request\{\};\s*(?://[^\n]*\n\s*)*struct WipeOnExit \{"
                r"[\s\S]{0,120}?~WipeOnExit\(\) \{ wipe_bytes\(request\); \}"
                r"[\s\S]{0,40}?wipe\{request\};",
     "apply_config_hex() wipes its decoded request on every exit"),
)
WIPE_COUNTS = {LOGGER: 7, PROVISION: 1}


def check_wipes(root: Path) -> None:
    for relative, pattern, what in WIPES:
        source = (root / relative).read_text(encoding="utf-8")
        if len(re.findall(pattern, source)) != 1:
            raise SystemExit(f"FAIL {relative}: {what}")
    for relative, count in WIPE_COUNTS.items():
        found = (root / relative).read_text(encoding="utf-8").count("wipe_bytes(")
        if found != count:
            raise SystemExit(f"FAIL {relative}: {found} wipe_bytes calls, want "
                             f"{count}. Pin a new wipe here")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    check_wipes(root)
    with tempfile.TemporaryDirectory(prefix="aq-logger-provision-") as directory:
        executable = Path(directory) / "provision-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-pthread",
                   "-I", str(root / "tools/host_fakes/config")]
        for library in ["src", "runtime/src", "connectivity/src", "logger/src", "power/src"]:
            command += ["-I", str(common / library)]
        command += [str(common / "logger/tests/test_provision.cpp"),
                    str(common / "logger/src/os_logger_provision.cpp"),
                    str(common / "runtime/src/device_config.cpp"),
                    str(common / "runtime/src/debug_log.cpp"),
                    str(root / "tools/host_fakes/config/os_console.cpp"),
                    str(common / "connectivity/src/control_sync.cpp"),
                    str(common / "connectivity/src/disconnect.cpp"),
                    "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        command += library_flags(root, Path(directory), args.sanitize)
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("UART provisioning: UTF-8 hex round-trip, secrecy, validators, actions, bounds and wipe sites passed")


if __name__ == "__main__":
    main()
