"""Build and run the device uploader tests (#81) on the host."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

import boards
from host_cxx import CXX_STD

SOURCES = (
    "os_upload_sigv4.cpp",
    "os_upload_sts.cpp",
    "os_upload_policy.cpp",
    "os_upload_ledger.cpp",
    "os_upload_session.cpp",
)

# The footer thing.board slug in a board's telemetry_contract.h.
FOOTER_BOARD = re.compile(r'^constexpr const char \*kBoard = "([^"]*)";$', re.MULTILINE)


def footer_slugs(root: Path) -> list[str]:
    """Each board's footer slug, read from its contract and checked against board.json (#144)."""
    slugs = []
    for board in boards.boards(root):
        contract = root / board.app / "telemetry_contract.h"
        found = FOOTER_BOARD.findall(contract.read_text())
        if len(found) != 1:
            raise SystemExit(f"{contract}: expected one kBoard footer slug, found {len(found)}")
        if found[0] != board.slug:
            raise SystemExit(f"{contract}: kBoard {found[0]!r} is not the board.json slug {board.slug!r}")
        slugs.append(found[0])
    return slugs


# The transport refuses an unsafe header before esp_http_client sees it (#258).
HEADER_GUARD = re.compile(
    r"for \(const Header &header : request\.headers\) \{[\s\S]{0,400}?"
    r"if \(!text::header_safe\(header\.name, header\.value\) \|\|[\s\S]{0,300}?"
    r"esp_http_client_set_header\(client,[\s\S]{0,120}?"
    r"return fail\(TransportError::Body\);")


def check_header_guard(root: Path) -> None:
    relative = "firmware/common/upload/src/os_upload_device.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    if len(HEADER_GUARD.findall(source)) != 1:
        raise SystemExit(f"FAIL {relative}: every header must pass "
                         "text::header_safe() before esp_http_client_set_header")
    if source.count("esp_http_client_set_header(") != 1:
        raise SystemExit(f"FAIL {relative}: one guarded set_header call only")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    upload = root / "firmware/common/upload/src"
    slugs = footer_slugs(root)
    check_header_guard(root)
    with tempfile.TemporaryDirectory(prefix="os-upload-") as directory:
        executable = Path(directory) / "upload-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(root / "firmware/common/src"),
                   str(root / "tools/test_upload.cpp"),
                   *(str(upload / source) for source in SOURCES),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable), *slugs], check=True)
    print("upload SigV4 vectors, STS body and parser, policy, admission, order, "
          f"ledger and session passed, dev keys for {len(slugs)} footer slugs")


if __name__ == "__main__":
    main()
