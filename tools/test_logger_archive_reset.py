"""Check allowlisted physical archive reset, partials and symlink rejection."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

import parquet_device
from host_cxx import CXX_STD


def check_reset_command() -> None:
    # The PIN goes to the device and nowhere else, never argv or stdout.
    pin = "246810"
    for text, sentinel in [("parquet erase-archive", "PARQUET ERASE_ARCHIVE"),
                           ("parquet factory-reset", "OS FACTORY_RESET")]:
        args = SimpleNamespace(text=text, timeout=1)
        lines = [(f"{sentinel} ok=1 files=200 directories=12 reboot_required=1", True),
                 (f"{sentinel} ok=0 files=1 directories=0 reboot_required=1", False),
                 (f"{sentinel} ok=0 reason=no-storage", False),
                 (f"I (4429) wifi_init: tcp mss: 1440{sentinel} ok=1 files=130 directories=63 reboot_required=1", True),
                 (f"I (4429) wifi_init: tcp mss: 1440{sentinel} ok=0 files=1 directories=0 reboot_required=1", False),
                 ("OS PIN ok=0 command=x reason=wrong failures=1 retry_after_s=0", False),
                 ("OS PIN ok=0 command=x reason=locked failures=3 retry_after_s=30", False)]
        for line, success in lines:
            with patch.object(parquet_device, "send_command") as send, \
                    patch.object(parquet_device, "lines_until", return_value=iter([line])), \
                    patch("builtins.print") as printed:
                try:
                    assert parquet_device.command(None, args, pin_source=lambda: pin) == 0 and success
                except RuntimeError as error:
                    assert not success
                    assert pin not in str(error)
                send.assert_called_once_with(None, f"{text} {pin}")
                assert all(pin not in str(call) for call in printed.call_args_list)
    # The old CONFIRM form and a PIN on the command line are refused unsent.
    for text in ["parquet erase-archive CONFIRM", f"parquet erase-archive {pin}",
                 f"parquet factory-reset {pin}", "parquet config-hex 00"]:
        with patch.object(parquet_device, "send_command") as send:
            try:
                parquet_device.command(None, SimpleNamespace(text=text, timeout=1),
                                       pin_source=lambda: pin)
                raise AssertionError(f"{text!r} accepted")
            except ValueError:
                send.assert_not_called()
    # OS_DEVICE_PIN first, then the hidden prompt, six digits only.
    with patch.dict(parquet_device.os.environ, {"OS_DEVICE_PIN": pin}):
        assert parquet_device.device_pin(prompt=lambda _: "000000") == pin
    with patch.dict(parquet_device.os.environ, {}, clear=True):
        assert parquet_device.device_pin(prompt=lambda _: " 135791 ") == "135791"
        for bad in ["12345", "1234567", "12a456", ""]:
            try:
                parquet_device.device_pin(prompt=lambda _: bad)
                raise AssertionError(f"{bad!r} accepted as a PIN")
            except ValueError as error:
                assert bad == "" or bad not in str(error)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    check_reset_command()
    root = Path(__file__).resolve().parent.parent
    logger = root / "firmware/common/logger"
    with tempfile.TemporaryDirectory(prefix="aq-logger-archive-reset-") as directory:
        executable = Path(directory) / "archive-reset-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(logger / "src"),
                   str(logger / "tests/test_archive_reset.cpp"), "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("Archive reset checks passed: exact roots, partials, legacy, symlinks, exact depth and entry caps, post-order removal and close before rmdir")


if __name__ == "__main__":
    main()
