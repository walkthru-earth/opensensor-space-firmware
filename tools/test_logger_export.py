"""Check the serial export DATA line (#258 L1) against the host reader."""
from __future__ import annotations

import argparse
import binascii
from pathlib import Path
import random
import re
import subprocess
import tempfile

import parquet_device
from host_cxx import CXX_STD


# The worker sends DATA lines to the physical console only, never the log ring.
SEND_FILE_PINS = {
    "the line comes from serial_export::data_line":
        r"serial_export::data_line\(\s*offset, std::span\(block\)\.first\(count\), line\);",
    "the line goes to the physical console":
        r"opensensor::console::write\(\s*reinterpret_cast<const std::uint8_t \*>\(line\.data\(\)\), length\);",
}


def check_send_file(root: Path) -> None:
    source = (root / "firmware/common/logger/src/os_logger.cpp").read_text(encoding="utf-8")
    start = source.index("void send_file(const char *name) {")
    body = source[start:source.index("\n}\n", start)]
    for what, pattern in SEND_FILE_PINS.items():
        if not re.search(pattern, body):
            raise SystemExit(f"FAIL send_file: {what}")
    if re.search(r'oslog\.\w+\("PARQUET DATA offset', body):
        raise SystemExit("FAIL send_file: a DATA line goes through oslog")


def round_trip(executable: Path, payload: bytes, name: str) -> None:
    lines = subprocess.run([str(executable), "--lines"], input=payload,
                           capture_output=True, check=True).stdout.decode("ascii")
    data = lines.splitlines()
    assert all(line.startswith("PARQUET DATA offset=") for line in data)
    # The worker's BEGIN and END formats, with a normal log line in between.
    transfer = [f"PARQUET DATA BEGIN name={name} bytes={len(payload)}",
                "PARQUET ROW seq=1", *data,
                f"PARQUET DATA END name={name} bytes={len(payload)} "
                f"crc32={binascii.crc32(payload) & 0xFFFFFFFF:08x}"]
    received = parquet_device.receive_file(iter(transfer), name)
    if received != payload:
        raise SystemExit(f"FAIL round trip of {len(payload)} bytes")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    check_send_file(root)
    with tempfile.TemporaryDirectory(prefix="os-logger-export-") as directory:
        executable = Path(directory) / "export-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(root / "firmware/common/logger/src"),
                   str(root / "firmware/common/logger/tests/test_export.cpp"),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
        generator = random.Random(258)
        for size in (12, 255, 256, 257, 512, 1000, 70_001):
            payload = bytes(generator.randrange(256) for _ in range(size))
            round_trip(executable, payload, "2026/12/17/sample.parquet")
    print("Serial export: DATA line format, bounds, console only path and "
          "host reader round trip passed")


if __name__ == "__main__":
    main()
