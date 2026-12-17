"""Check the privacy round of #170, #171 and #172 on the host.

Builds logger/tests/test_privacy.cpp (the shared wipe, the PIN gate and its
RTC retained count, the secret slot, the salted device_id, the Thing id renew
and the mDNS TXT) and checks the sources for what a host binary cannot see.

* os_wipe.h is the one wipe. No other file defines a volatile wipe loop or a
  wipe_bytes template, and the helper keeps its volatile store.
* The PSK readback of `parquet wifi-profile` is a Kconfig option, default n,
  and no board turns it on.
* The PIN gate count lives in RTC_NOINIT memory, never in NVS.
* The mDNS TXT is built from mdns_txt.h, with no `dev` or `thing` key.
* The device_id column is derived from the salt, not the factory MAC.

The golden hashes in the C++ test are recomputed here with hashlib, so the
two can only agree when both follow the documented recipe.
"""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

from host_cxx import CXX_STD

ROOT = Path(__file__).resolve().parent.parent
COMMON = ROOT / "firmware/common"
WIPE = COMMON / "src/os_wipe.h"

# Pointer declarations that only a hand rolled wipe loop needs.
VOLATILE_WIPE = re.compile(
    r"volatile\s+(?:std::)?(?:byte|uint8_t|unsigned\s+char|char)\s*\*")
WIPE_TEMPLATE = re.compile(r"template\s*<[^>]*>\s*(?:inline\s+)?void\s+wipe_bytes\s*\(")


def sources() -> list[Path]:
    found: list[Path] = []
    for base in [COMMON, *sorted((ROOT / "firmware").glob("esp-idf-*"))]:
        if base == COMMON or base.is_dir():
            for path in base.rglob("*"):
                if path.suffix not in {".h", ".hpp", ".cpp", ".c", ".inc"}:
                    continue
                parts = set(path.relative_to(ROOT).parts)
                if parts & {"managed_components", "build", "third_party", "vendor"}:
                    continue
                if path.is_relative_to(COMMON) and base != COMMON:
                    continue
                found.append(path)
    return found


def check_one_wipe() -> None:
    helper = WIPE.read_text(encoding="utf-8")
    assert "volatile std::byte *out = bytes.data();" in helper, \
        "os_wipe.h lost its volatile store"
    assert "out[i] = std::byte{0};" in helper, "os_wipe.h no longer zeroes each byte"
    for path in sources():
        if path == WIPE:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        relative = path.relative_to(ROOT)
        assert not VOLATILE_WIPE.search(text), f"{relative} defines its own volatile wipe, use os_wipe.h"
        assert not WIPE_TEMPLATE.search(text), f"{relative} defines its own wipe_bytes, use os_wipe.h"
    upload = (COMMON / "upload/src/os_upload_text.h").read_text(encoding="utf-8")
    assert re.search(r"void secure_zero\(std::array<T, N> &data\) \{\s*"
                     r"opensensor::wipe_bytes\(data\);\s*\}", upload), \
        "secure_zero must call the shared wipe"


def check_wifi_profile_option() -> None:
    kconfig = (COMMON / "logger/Kconfig").read_text(encoding="utf-8")
    block = re.search(r"config OS_LOGGER_SERIAL_WIFI_PROFILE\n(.*?)(?:\nconfig |\Z)", kconfig, re.S)
    assert block and re.search(r"^\s*default n\s*$", block[1], re.M), \
        "OS_LOGGER_SERIAL_WIFI_PROFILE must default to n"
    for defaults in (ROOT / "firmware").rglob("sdkconfig*"):
        if "managed_components" in defaults.parts or "build" in defaults.parts:
            continue
        text = defaults.read_text(encoding="utf-8", errors="replace")
        assert "CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE=y" not in text, \
            f"{defaults.relative_to(ROOT)} turns the PSK readback on"
    for board in (ROOT / "boards").rglob("*.json") if (ROOT / "boards").is_dir() else []:
        assert "OS_LOGGER_SERIAL_WIFI_PROFILE" not in board.read_text(encoding="utf-8")
    logger = (COMMON / "logger/src/os_logger.cpp").read_text(encoding="utf-8")
    guarded = re.search(r'"parquet wifi-profile"\) == 0\) \{\s*#if CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE'
                        r'([\s\S]*?)#else([\s\S]*?)#endif', logger)
    assert guarded, "parquet wifi-profile must sit behind CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE"
    assert "format_wifi_profile" not in guarded[2] and "reason=disabled" in guarded[2]
    assert logger.count("format_wifi_profile(") == 1


def check_pin_gate_storage() -> None:
    logger = (COMMON / "logger/src/os_logger.cpp").read_text(encoding="utf-8")
    assert re.search(r"^RTC_NOINIT_ATTR pin_gate::Retained pin_retained;$", logger, re.M), \
        "the PIN failure count must live in RTC_NOINIT memory"
    assert "pin_gate_state.emplace(pin_retained, " in logger
    gate = (COMMON / "logger/src/os_logger_pin_gate.h").read_text(encoding="utf-8")
    assert "nvs_" not in gate, "the PIN gate never writes NVS"
    # The PIN is never formatted into a reply of the gated commands.
    secret = re.search(r"std::optional<secret_command::Verb> serve_secret_line\(\) \{([\s\S]*?)\n\}\n",
                       logger)
    assert secret, "serve_secret_line() is missing"
    assert "parsed->pin" in secret[1]
    for call in re.findall(r"(?:printf|println)\(([\s\S]*?)\);", secret[1]):
        assert "pin" not in call.replace("OS PIN", "").replace("pin_gate", "").lower(), \
            f"a reply formats the PIN: {call.strip()[:80]}"


def check_slot_storage() -> None:
    """The slot values live in PSRAM and are attached before any producer."""
    logger = (COMMON / "logger/src/os_logger.cpp").read_text(encoding="utf-8")
    helper = re.search(r"void attach_psram\(SecretSlot<T> &slot.*?\n\}", logger, re.S)
    assert helper and "MALLOC_CAP_SPIRAM" in helper[0] and "slot.attach(" in helper[0], \
        "attach_psram must put the slot value in PSRAM"
    worker = logger.index("xTaskCreate(storage_worker")
    for slot in ("serial_secret", "control_secret"):
        call = logger.find(f"attach_psram({slot}, ")
        assert 0 <= call < worker, f"{slot} must be attached before the worker starts"
    slot_header = (COMMON / "logger/src/os_logger_secret_slot.h").read_text(encoding="utf-8")
    assert "T *value_ = nullptr;" in slot_header, "the slot holds a pointer, not the value"


def check_mdns() -> None:
    wifi = (COMMON / "connectivity/src/wifi_link.cpp").read_text(encoding="utf-8")
    assert "ossync::mdns::txt_items(" in wifi, "the TXT record must come from mdns_txt.h"
    for key in ('"dev"', '"thing"'):
        assert not re.search(r"\.key\s*=\s*" + re.escape(key), wifi), f"the TXT names {key}"
        assert not re.search(r"\{\s*" + re.escape(key) + r"\s*,", wifi), f"the TXT names {key}"


def check_device_id_source() -> None:
    logger = (COMMON / "logger/src/os_logger.cpp").read_text(encoding="utf-8")
    assert "device_id::derive(salt, mac)" in logger
    assert not re.search(r"device\s*=\s*std::accumulate", logger), \
        "device_id must not be the raw MAC"
    begin = re.search(r"if \(const auto id = device_identity\(\); !id\) \{[\s\S]*?device = \*id;", logger)
    assert begin, "begin() must take device from the salted identity"


def golden() -> None:
    salt = bytes(range(16))
    mac = bytes([0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC])
    test = (COMMON / "logger/tests/test_privacy.cpp").read_text(encoding="utf-8")
    expected = {
        hashlib.sha256(b"opensensor-device-id-v1" + salt + mac).hexdigest()[:12],
        hashlib.sha256(b"opensensor-device-id-v1" + b"\xff" * 16 + mac).hexdigest()[:12],
        hashlib.sha256(b"opensensor-mdns-thing-v1" + b"fixture").hexdigest()[:8],
        hashlib.sha256(b"opensensor-mdns-thing-v1"
                       + b"0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0").hexdigest()[:8],
    }
    for value in expected:
        assert f'"{value}"' in test, f"test_privacy.cpp lost the hashlib golden {value}"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    check_one_wipe()
    check_wifi_profile_option()
    check_pin_gate_storage()
    check_slot_storage()
    check_mdns()
    check_device_id_source()
    golden()
    with tempfile.TemporaryDirectory(prefix="os-privacy-") as directory:
        executable = Path(directory) / "privacy-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-pthread",
                   "-I", str(COMMON / "src"), "-I", str(COMMON / "logger/src"),
                   "-I", str(COMMON / "connectivity/src"),
                   str(COMMON / "logger/tests/test_privacy.cpp"),
                   str(COMMON / "src/sha256_stream.cpp"), "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("Privacy: one volatile wipe, PIN gate with RTC retained lockout, secret slot, "
          "salted device_id, Thing id renew, mDNS thash TXT and the off by default PSK readback passed")


if __name__ == "__main__":
    main()
