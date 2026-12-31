"""Test real LAN transport routing with host TCP sockets and platform fakes."""

from __future__ import annotations

import argparse
import errno
from pathlib import Path
import socket
import subprocess
import tempfile
from host_cxx import CXX_STD
from opensensor_client.wire import LAN_PORT


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    with tempfile.TemporaryDirectory(prefix="aq-wifi-test-") as directory:
        executable = Path(directory) / "wifi-test"
        command = [
            "clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-pthread",
            "-I", str(root / "tools/wifi_host_fakes"),
            "-I", str(root / "firmware/common/runtime/src"),
            "-I", str(root / "firmware/common/src"),
            "-I", str(root / "firmware/common/connectivity/src"),
            "-I", str(root / "firmware/common/logger/src"),
            str(root / "tools/test_wifi_link.cpp"),
            str(root / "firmware/common/runtime/src/debug_log.cpp"),
            str(root / "firmware/common/connectivity/src/network_time.cpp"),
            str(root / "firmware/common/connectivity/src/disconnect.cpp"),
            str(root / "firmware/common/connectivity/src/frame_ring.cpp"),
            str(root / "firmware/common/connectivity/src/archive_sync.cpp"),
            str(root / "firmware/common/src/sha256_stream.cpp"),
            "-o", str(executable),
        ]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        # The board port is taken during the run, so a fixture that needs it fails here.
        # When something else has it already, that does the same as long as it stays.
        with socket.socket() as taken:
            try:
                taken.bind(("127.0.0.1", LAN_PORT))
                taken.listen()
            except OSError as error:
                if error.errno != errno.EADDRINUSE:
                    raise
            subprocess.run([str(executable)], check=True)
    print("LAN transport: native lifecycle/scans, authentication, routing, pushes, stale sessions, typed BYE per close path, per peer rings, slow-peer isolation, the worker wait bound, the battery close wait preempt, ABORT of a LIST job on a full ring, ABORT stamping, one pending handshake per address and the clamped WIFI_AP name passed")


if __name__ == "__main__":
    main()
