"""Test physical UART provisioning with real validators/control actions and SDK fakes."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from h3_library import library_flags
from host_cxx import CXX_STD


# Every copy of a secret-bearing command is wiped after use (#258), and no
# secret rides in the command queue (#171). A serial line with a PIN or a
# credential and a SET_CONFIG wait in a SecretSlot whose release() wipes them,
# the queue carries only a marker. Each pattern must match once in its file,
# and the wipe and release counts are pinned, so a removed or moved wipe fails
# here, not only on a device.
LOGGER = "firmware/common/logger/src/os_logger.cpp"
PROVISION = "firmware/common/logger/src/os_logger_provision.cpp"
WIPES = (
    (LOGGER, r"bool enqueue_line\(const Command &input\) \{\s*"
             r"if \(!secret_command::carries_secret\(input\.text\)\)\s*"
             r"return work::enqueue\(commands, &input, worker_wakeup\);\s*"
             r"(?://[^\n]*\n\s*)*if \(!serial_secret\.put_with\(\[&input\]\(SerialLine &slot\) \{\s*"
             r"std::memcpy\(slot\.data\(\), input\.text, slot\.size\(\)\);\s*\}\)\)\s*"
             r"return false;[\s\S]{0,300}?marker\.source = Command::Source::SerialSecret;"
             r"[\s\S]{0,200}?serial_secret\.release\(\);\s*return false;",
     "poll() moves a secret line into serial_secret and queues only a marker"),
    (LOGGER, r"void poll\(\) \{[\s\S]*?!enqueue_line\(input\)[\s\S]{0,400}?wipe_bytes\(input\.text\);",
     "poll() wipes its line buffer"),
    (LOGGER, r"bool enqueue_request\(const ble::ControlRequest &request\) \{"
             r"[\s\S]{0,400}?if \(request\.bytes\[0\] == ble::kOpSetConfig\) \{"
             r"[\s\S]{0,300}?if \(!control_secret\.put\(request\)\)\s*return false;\s*"
             r"command\.source = Command::Source::ControlSecret;[\s\S]{0,120}?"
             r"control_secret\.release\(\);\s*return false;\s*\}"
             r"[\s\S]{0,300}?const bool queued = work::enqueue\(commands, &command, "
             r"worker_wakeup\);\s*(?://[^\n]*\n\s*)*wipe_bytes\(command\.control\);\s*"
             r"return queued;",
     "enqueue_request() keeps SET_CONFIG out of the queue and wipes its stack copy"),
    (LOGGER, r"serve_control\(command\.control, count, storage_ready\);\s*"
             r"wipe_bytes\(command\.control\);\s*continue;",
     "the worker wipes a served radio request"),
    (LOGGER, r"Source::ControlSecret\) \{\s*if \(const auto \*request = control_secret\.held\(\)\)\s*"
             r"serve_control\(\*request, count, storage_ready\);\s*(?://[^\n]*\n\s*)*"
             r"control_secret\.release\(\);\s*continue;",
     "the worker wipes a served SET_CONFIG"),
    (LOGGER, r"if \(!parked\.secret\)\s*parked\.request = command\.control;\s*"
             r"parked\.waiting = true;\s*wipe_bytes\(command\.control\);\s*continue;",
     "the worker parks a SET_CONFIG by flag only and wipes a request it parks"),
    (LOGGER, r"if \(parked\.secret\) \{\s*parked\.secret = false;\s*"
             r"if \(const auto \*request = control_secret\.held\(\)\)\s*"
             r"serve_control\(\*request, count, storage_ready\);\s*(?://[^\n]*\n\s*)*"
             r"control_secret\.release\(\);\s*\} else \{\s*"
             r"serve_control\(parked\.request, count, storage_ready\);\s*"
             r"wipe_bytes\(parked\.request\);\s*\}\s*continue;",
     "the worker wipes a parked request once served"),
    (LOGGER, r"xQueueReset\(commands\);\s*(?://[^\n]*\n\s*)*serial_secret\.release\(\);\s*"
             r"control_secret\.release\(\);\s*parked\.waiting = false;\s*"
             r"parked\.secret = false;\s*wipe_bytes\(parked\.request\);",
     "an archive erase wipes the slots and the parked request it drops"),
    (LOGGER, r"void release_secrets\(\) \{\s*(?://[^\n]*\n\s*)*serial_secret\.release\(\);\s*"
             r"control_secret\.release\(\);\s*parked\.waiting = false;\s*"
             r"parked\.secret = false;\s*wipe_bytes\(parked\.request\);\s*\}",
     "a factory reset wipes the slots and the parked request before the restart"),
    (LOGGER, r"std::optional<secret_command::Verb> serve_secret_line\(\) \{\s*"
             r"struct Release \{\s*~Release\(\) \{ serial_secret\.release\(\); \}\s*\} release;"
             r"[\s\S]{0,900}?auto pin = ::config::owner_pin\(\);[\s\S]{0,300}?wipe_bytes\(pin\);",
     "serve_secret_line() wipes the held line on every exit and its PIN copy"),
    (LOGGER, r"auto pin = ::config::owner_pin\(\);\s*opensensor::console::printf\("
             r"[\s\S]{0,120}?wipe_bytes\(pin\);",
     "owner-pin wipes its PIN copy"),
    (LOGGER, r"auto settings = ::config::get\(\);\s*const auto length =\s*"
             r"format_wifi_profile\(settings, profile, sizeof\(profile\)\);\s*"
             r"wipe_bytes\(settings\);[\s\S]{0,300}?wipe_bytes\(profile\);",
     "wifi-profile wipes the settings copy and the printed profile"),
    (LOGGER, r"wipe_bytes\(mac\);\s*wipe_bytes\(salt\);\s*return id;",
     "device_identity() wipes the MAC and the salt"),
    (PROVISION, r"ble::ControlRequest request\{\};\s*(?://[^\n]*\n\s*)*struct WipeOnExit \{"
                r"[\s\S]{0,120}?~WipeOnExit\(\) \{ wipe_bytes\(request\); \}"
                r"[\s\S]{0,40}?wipe\{request\};",
     "apply_config_hex() wipes its decoded request on every exit"),
)
WIPE_COUNTS = {LOGGER: 13, PROVISION: 1}
# Every slot claim has its release on each path, pinned the same way.
RELEASE_COUNTS = {LOGGER: 9}  # 7, plus both slots in the factory reset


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
    for relative, count in RELEASE_COUNTS.items():
        found = (root / relative).read_text(encoding="utf-8").count(".release()")
        if found != count:
            raise SystemExit(f"FAIL {relative}: {found} slot releases, want "
                             f"{count}. Pin a new release here")
    # The old CONFIRM word and a queued config-hex are gone for good.
    logger = (root / LOGGER).read_text(encoding="utf-8")
    for stale in ("erase-archive CONFIRM", "apply_config_hex(command.text"):
        if stale in logger:
            raise SystemExit(f"FAIL {LOGGER}: {stale!r} is back")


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
