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
* The PIN compare has no early exit and the retained lockout block is never
  cleared before the gate reads it.
* A secret verb runs only after decide() passed the PIN check, and the
  factory reset runs its fixed steps through os_logger_factory_reset.h with no
  archive removal.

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
    # The retained block is read only by the gate. A boot that cleared it
    # before the emplace would let a DTR or RTS reset clear the lockout.
    uses = re.findall(r"\bpin_retained\b", logger)
    assert len(uses) == 2, f"pin_retained must appear only in its declaration and the emplace, found {len(uses)}"
    # The compare touches every digit, a mismatch does not leave the loop.
    each = re.search(r"same_pin_each\(std::string_view given,[\s\S]*?\n\}\n", gate)
    assert each, "same_pin_each is missing"
    loop = re.search(r"for \(std::size_t i = kPinDigits; i-- > 0;\) \{([\s\S]*?)\n  \}", each[0])
    assert loop and "return" not in loop[1] and "break" not in loop[1] and "difference |=" in loop[1], \
        "the PIN compare loop must not exit early"
    assert re.search(r"same_pin\(std::string_view given,\s*std::uint32_t pin\) \{\s*"
                     r"return same_pin_each\(given, pin,", gate), "same_pin must be same_pin_each"
    assert "nvs_" not in gate, "the PIN gate never writes NVS"
    # The PIN is never formatted into a reply of the gated commands.
    secret = re.search(r"std::optional<secret_command::Verb> serve_secret_line\(\) \{([\s\S]*?)\n\}\n",
                       logger)
    assert secret, "serve_secret_line() is missing"
    # The verb runs only when decide() set `run`, after the PIN check.
    assert "secret_command::decide(" in secret[1]
    assert "parse(" not in secret[1].replace("decide(", ""), "serve_secret_line must not parse past decide()"
    returns = re.findall(r"return ([^;]+);", secret[1])
    assert set(returns) == {"std::nullopt", "decision.run"}, returns
    assert re.search(r"if \(!decision\.run\) \{[\s\S]*?return std::nullopt;", secret[1])
    slot = (COMMON / "logger/src/os_logger_secret_slot.h").read_text(encoding="utf-8")
    decide = re.search(r"inline Decision decide\([\s\S]*?\n\}\n", slot)
    assert decide, "decide() is missing"
    body = decide[0]
    assert body.index("gate->check(") < body.index("decision.run = parsed->verb;"), \
        "decide() must set run only after the PIN check"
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
    # The console line goes straight into the slot, with no stack copy.
    enqueue = function_body(logger, "bool enqueue_line(const Command &input) {")
    assert "serial_secret.put_with(" in enqueue and "SerialLine line" not in enqueue, \
        "enqueue_line must fill the slot in place"


def function_body(text: str, signature: str) -> str:
    start = text.index(signature)
    end = text.index("\n}\n", start)
    return text[start:end]


DEFINITION = re.compile(r"^(?:[\w:<>,*& \[\]]+?[\s*&])?([A-Za-z_]\w*)\(([^;{}]*?)\)\s*(?:const\s*)?"
                        r"(?:noexcept\s*)?\{$", re.M | re.S)
UNQUALIFIED_CALL = re.compile(r"(?<![.>\w:])([A-Za-z_]\w*)\s*\(")
NOT_CALLS = {"if", "for", "while", "switch", "return", "sizeof", "static_cast", "reinterpret_cast",
             "const_cast", "decltype"}
# What no path from the factory reset may contain: an archive erase, a card
# format or an NVS partition erase. The writer's own commit path may still
# remove a STAC sidecar .json.partial and an empty marker folder.
RESET_NEVER = ("erase_archive(", "remove_empty_flash_directories(", "nvs_flash_erase",
               "esp_vfs_fat_sdcard_format", "f_mkfs(")


def braced(text: str, brace: int) -> str:
    depth = 0
    for index in range(brace, len(text)):
        depth += {"{": 1, "}": -1}.get(text[index], 0)
        if depth == 0:
            return text[brace:index + 1]
    raise AssertionError("unbalanced braces")


def reset_reach(logger: str) -> dict[str, str]:
    """Every function of os_logger.cpp an unqualified call chain reaches from
    ResetSteps, mapped to the caller it was reached from. Names, not types,
    so it over-approximates. A qualified call is not followed, its text is
    in the caller's body, which RESET_NEVER is checked against."""
    bodies: dict[str, list[str]] = {}
    for match in DEFINITION.finditer(logger):
        if match.group(1) not in NOT_CALLS:
            bodies.setdefault(match.group(1), []).append(braced(logger, match.end() - 1))
    start = logger.index("struct ResetSteps {")
    steps = braced(logger, logger.index("{", start))
    reached: dict[str, str] = {}
    queue = [(name, "ResetSteps") for name in UNQUALIFIED_CALL.findall(steps)]
    while queue:
        name, caller = queue.pop(0)
        if name in NOT_CALLS or name in reached or name not in bodies:
            continue
        reached[name] = caller
        for body in bodies[name]:
            queue += [(callee, name) for callee in UNQUALIFIED_CALL.findall(body)]
    reached["ResetSteps"] = ""
    bodies["ResetSteps"] = [steps]
    for name in reached:
        for body in bodies[name]:
            for banned in RESET_NEVER:
                assert banned not in body, f"the factory reset reaches {banned} through {name}"
    return reached


def check_factory_reset() -> None:
    """The device factory reset runs through the seam with the real steps, and
    no step can remove an archive file."""
    logger = (COMMON / "logger/src/os_logger.cpp").read_text(encoding="utf-8")
    steps = function_body(logger, "struct ResetSteps {")
    wanted = {
        "clear_bonds": ["ble::clear_bonds()", "::config::erase_ble_bonds()",
                        "result != ble::BondClear::NotRunning"],
        "erase_settings": ["::config::factory_reset()"],
        "remove_ca": ["remove_upload_ca()", "ca != CaFiles::Error"],
        "renew_thing": ["thing_id::renew("],
        "renew_device": ["device_id::renew("],
        "clear_gate": ["pin_gate_state->clear()"],
        "stop": ["archive_reset = true;", "copy_back::cancel(\"reset\")"],
        "release_secrets": ["serial_secret.release();", "control_secret.release();",
                            "parked.waiting = false;", "parked.secret = false;",
                            "wipe_bytes(parked.request);"],
        "restart": ["esp_restart()"],
        "settle": ["vTaskDelay("],
    }
    for step, calls in wanted.items():
        body = (re.search(r"\b" + step + r"\(\) \{([^\n]*)\}\n", steps)
                or re.search(r"\b" + step + r"\(\) \{([\s\S]*?)\n  \}\n", steps))
        assert body, f"ResetSteps::{step} is missing"
        for call in calls:
            assert call in body[1], f"ResetSteps::{step} must call {call}"
    for banned in ("erase_archive", "unlink(", "rmdir(", "remove(", "format", "nvs_flash_erase"):
        assert banned not in steps.replace("remove_upload_ca()", "").replace("remove_ca()", ""), \
            f"the factory reset must not call {banned}"
    reached = reset_reach(logger)
    assert {"governed_commit", "commit_writable", "remove_upload_ca"} <= set(reached), \
        "the reset reach walk lost the commit path"
    # The PIN gate count is cleared by the reset step alone, so a boot or any
    # other path cannot drop a lockout.
    assert logger.count("pin_gate_state->clear()") == 1
    gate_step = re.search(r"static void clear_gate\(\) \{([\s\S]*?)\n  \}\n", steps)
    assert gate_step and "pin_gate_state->clear()" in gate_step[1]
    uses = re.findall(r"pin_gate_state(?:->|\.)(\w+)\(", logger)
    assert uses.count("clear") == 1 and uses.count("emplace") == 1, uses
    assert set(uses) <= {"clear", "emplace", "failures", "retry_after_s"}, \
        f"only the reset step clears the PIN gate, found {sorted(set(uses))}"
    assert not re.search(r"pin_gate_state\s*=", logger), "the PIN gate is never replaced"
    # Only a host clear or an NVS erase of the bonds is a success. Busy,
    # Timeout and Error stay failures.
    bonds = re.search(r"static factory_reset::Step clear_bonds\(\) \{([\s\S]*?)\n  \}\n", steps)
    assert bonds, "ResetSteps::clear_bonds is missing"
    assert set(re.findall(r"BondClear::(\w+)", bonds[1])) == {"Cleared", "NotRunning"}, \
        "the bond step may name only Cleared and NotRunning"
    assert re.search(r"if \(result == ble::BondClear::Cleared\)\s*return \{\.ok = true, \.name = \"cleared\"\};",
                     bonds[1])
    assert re.search(r"if \(result != ble::BondClear::NotRunning\)\s*"
                     r"return \{\.ok = false, \.name = ble::bond_clear_name\(result\)\};", bonds[1])
    assert bonds[1].count(".ok = true") == 2, "cleared and erased are the only successes"
    ca = function_body(logger, "CaFiles remove_upload_ca() {")
    assert "opensensor::storage::kFlashUploadDirectory" in ca
    runner = function_body(logger, "void run_factory_reset(std::size_t &count, bool &storage_ready) {")
    assert "factory_reset::run(steps)" in runner
    assert logger.count("run_factory_reset(") == 2, "one definition and one call"
    dispatch = re.search(r"authorised = serve_secret_line\(\);\s*if \(!authorised\)\s*continue;\s*\}\s*"
                         r"if \(authorised == secret_command::Verb::FactoryReset\) \{\s*"
                         r"run_factory_reset\(count, storage_ready\);", logger)
    assert dispatch, "the reset must run only for an authorised serial line"
    seam = (COMMON / "logger/src/os_logger_factory_reset.h").read_text(encoding="utf-8")
    order = ["finish_file", "stop", "clear_bonds", "erase_settings", "remove_ca", "renew_thing",
             "renew_device", "clear_gate", "report", "settle", "release_secrets", "restart"]
    run = function_body(seam, "template <typename Steps> Report run(Steps &steps) {")
    positions = [run.index(f"steps.{step}(") for step in order]
    assert positions == sorted(positions), "the factory reset order changed"
    # BLE off is not a skip, the bonds stay in NVS `nimble_bond`.
    config = (COMMON / "runtime/src/device_config.cpp").read_text(encoding="utf-8")
    assert 'erase_namespace("nimble_bond")' in config
    assert 'erase("nvs.net80211", ResetError::Wifi);' in config
    assert "nvs_flash_erase" not in config, "never a raw NVS partition erase"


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
    check_factory_reset()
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
