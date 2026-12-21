#!/usr/bin/env python3
"""First flash image of a factory board, one Intel HEX file per board (#45).

The app .bin of a release cannot start a board that has another bootloader and
partition table. This image also holds our bootloader, partition table and
blank otadata. It is Intel HEX and not a padded raw image on purpose. A raw
image fills every gap with 0xFF, so writing it at 0x0 wipes NVS without a
word. HEX records carry their own addresses and leave the gaps out, so the
file never holds or touches NVS, app1, the core dump or the flash archive.

A factory board still needs an erase. Its old NVS pages sit where ours go and
an old file system sits where the archive goes. So the erase is a visible step
of `write` (esptool --erase-all) and never a side effect of the file. `write`
refuses a board whose backup shows that OpenSensor ran on it.

  make   merge the four files of a checked board build into one .hex and write
         <image>.sha256 next to it, then run check against the build
  check  parse an image and compare it with the board's partition layout
  write  check the image and the full backup, compare the start of the flash
         with the backup, then erase the flash and write the image

Usage:
  pixi run first-flash-image make --board cores3 \\
      --build firmware/esp-idf-cores3/build/bringup --out dist/<name>.first-flash.hex
  pixi run first-flash-image check --board cores3 <name>.first-flash.hex
  pixi run first-flash --board cores3 --port <checked port> \\
      --backup backup/m5stack-cores3-flash-<stamp>.bin --image <name>.first-flash.hex

See docs/shared/first-flash.md.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import tempfile

from intelhex import IntelHex, IntelHexError

import boards
import check_idf_target as target
import release_identity as identity

ESPTOOL = [sys.executable, "-m", "esptool", "--chip", "esp32s3"]
SUFFIX = ".first-flash.hex"
SECTOR = 0x1000
BOOTLOADER, TABLE, OTADATA, APP = 0x0, 0x8000, 0xE000, 0x10000
TABLE_BYTES, OTADATA_BYTES = 0xC00, 0x2000
# esp_image_header_t of ESP-IDF 6.1.1, components/bootloader_support/include/
# esp_app_format.h. chip_id sits at byte 12, hash_appended at byte 23, and the
# high half of byte 3 is the flash size.
IMAGE_HEADER = 24
CHIP_ID_ESP32S3 = 9
FLASH_SIZE_CODE = {8 * target.MIB: 3, 16 * target.MIB: 4}

# Text that must never ship. Key and token shapes need a value after the
# marker, because the firmware holds the bare markers for its own parsers.
FORBIDDEN = (
    ("a PEM private key", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----\r?\n[A-Za-z0-9+/=]{16}")),
    ("a source.coop key", re.compile(rb"sck_[A-Za-z0-9]{16}")),
    ("an AWS access key id", re.compile(rb"(?:AKIA|ASIA)[0-9A-Z]{16}")),
    ("a SAS signature", re.compile(rb"[?&]sig=[A-Za-z0-9%+/]{32}")),
    ("a home directory path", re.compile(rb"/(?:Users|home)/[A-Za-z0-9._-]+/")),
)

# What an OpenSensor board leaves in flash. Every version stored its settings
# in the NVS namespace `parquet` and names itself <board>-parquet-v<version>.
OUR_NAMESPACES = frozenset({b"parquet", b"oscfg"})
OUR_IDENTITY = re.compile(rb"[a-z0-9]+-parquet-v[0-9]")


class FirstFlashError(ValueError):
    """The image, the backup or the board is not what a first flash needs."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise FirstFlashError(message)


def table_entries(data: bytes) -> list[tuple]:
    try:
        return target.partitions(data)
    except (ValueError, struct.error) as error:
        raise FirstFlashError(f"partition table, {error}") from error


def xor_bytes(data: bytes) -> int:
    """XOR of every byte, folding the data as one integer to stay fast."""
    size = 1
    while size < len(data):
        size *= 2
    value = int.from_bytes(data, "little")
    while size > 1:
        size //= 2
        value = (value >> (8 * size)) ^ (value & ((1 << (8 * size)) - 1))
    return value


def esp_image_size(data: bytes, name: str) -> int:
    """Length of one valid ESP32-S3 image with an appended SHA-256, checksum and digest checked."""
    require(len(data) > IMAGE_HEADER and data[0] == identity.IMAGE_MAGIC, f"{name} is not an ESP image")
    require(struct.unpack_from("<H", data, 12)[0] == CHIP_ID_ESP32S3, f"{name} is not built for ESP32-S3")
    require(data[23] == 1, f"{name} has no appended SHA-256")
    offset, checksum = IMAGE_HEADER, 0xEF
    for _ in range(data[1]):
        require(offset + 8 <= len(data), f"{name} is cut short")
        size = struct.unpack_from("<I", data, offset + 4)[0]
        offset += 8
        require(offset + size <= len(data), f"{name} is cut short")
        checksum ^= xor_bytes(data[offset:offset + size])
        offset += size
    offset = (offset + 16) & ~15  # the checksum is the last byte of a 16 byte block
    require(offset + 32 <= len(data), f"{name} is cut short")
    require(data[offset - 1] == checksum, f"{name} checksum does not match")
    require(hashlib.sha256(data[:offset]).digest() == data[offset:offset + 32], f"{name} SHA-256 does not match")
    return offset + 32


def load(path: Path) -> dict[int, bytes]:
    """The contiguous runs of an Intel HEX file by start address. Any other file is refused."""
    try:
        require(path.read_bytes()[:1] == b":", f"{path.name} is not Intel HEX. An app .bin cannot first flash a "
                                               f"board, use the {SUFFIX} file")
        image = IntelHex()
        image.loadhex(str(path))
        return {start: image.tobinstr(start=start, end=end - 1) for start, end in image.segments()}
    except (OSError, UnicodeDecodeError, IntelHexError) as error:
        raise FirstFlashError(f"cannot read {path}, {error}") from error


def check_forbidden(data: bytes, extra: tuple[Path, ...] = ()) -> None:
    """No secret, home directory or build path in the bytes. Never prints what matched."""
    for label, pattern in FORBIDDEN:
        require(pattern.search(data) is None, f"the image holds {label}")
    for path in extra:
        require(str(path).encode() not in data, "the image holds a build path")


def check_image(path: Path, board: boards.Board) -> dict[int, bytes]:
    """The four parts of a first flash image by offset, or FirstFlashError on the first broken rule."""
    layout = target.layout(board)
    region = {name: (start, start + size) for name, _, _, start, size, _ in layout}
    runs = load(path)
    # otadata ends where app0 starts, so those two parts form one run.
    require(sorted(runs) == [BOOTLOADER, TABLE, OTADATA],
            f"image runs start at {[hex(start) for start in sorted(runs)]}, expected bootloader 0x0, "
            "partition table 0x8000 and otadata with app0 0xe000")
    require(region["otadata"] == (OTADATA, APP) and region["app0"][0] == APP, "unexpected board layout")
    # esptool erases whole sectors, so round up before the overlap check.
    for start, data in runs.items():
        end = (start + len(data) + SECTOR - 1) & ~(SECTOR - 1)
        for name, (low, high) in region.items():
            require(name in ("otadata", "app0") or end <= low or start >= high, f"the image writes over {name}")
    parts = {BOOTLOADER: runs[BOOTLOADER], TABLE: runs[TABLE],
             OTADATA: runs[OTADATA][:OTADATA_BYTES], APP: runs[OTADATA][OTADATA_BYTES:]}

    boot = parts[BOOTLOADER]
    require(len(boot) <= TABLE, "the bootloader runs into the partition table")
    require(esp_image_size(boot, "bootloader") == len(boot), "bytes follow the bootloader image")
    require(boot[3] >> 4 == FLASH_SIZE_CODE[board.flash_bytes],
            f"the bootloader is not built for {target.flash_size_name(board)} flash")
    require(len(parts[TABLE]) == TABLE_BYTES, f"the partition table is not {TABLE_BYTES:#x} bytes")
    require(table_entries(parts[TABLE]) == layout, f"the partition table is not the {board.alias} layout")
    require(parts[OTADATA] == b"\xff" * OTADATA_BYTES, "otadata is not blank, a first flash must boot app0")
    app = parts[APP]
    require(len(app) <= region["app0"][1] - APP, "the app does not fit app0")
    require(esp_image_size(app, "app") == len(app), "bytes follow the app image")
    try:
        identity.app_description(app)
        ours = identity.board_firmware(board, boards.ROOT)
    except identity.IdentityError as error:
        raise FirstFlashError(str(error)) from error
    held = {found.decode("ascii").rpartition("-v")[0] for found in identity.FIRMWARE_IN_IMAGE.findall(app)}
    require(held == {ours.rpartition("-v")[0]}, f"the app is for {sorted(held)}, not for {board.alias}")
    check_forbidden(b"".join(parts.values()), (boards.ROOT,))

    sidecar = Path(f"{path}.sha256")
    if sidecar.exists():
        require(sidecar.read_text(encoding="ascii").split() == [sha256(path), path.name],
                f"{path.name} does not match {sidecar.name}, download it again")
    return parts


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build_parts(build: Path) -> dict[int, Path]:
    """The four files of the build's own flash plan, which check_idf_target.py has verified."""
    try:
        plan = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))["flash_files"]
        files = {int(offset, 0): build / name for offset, name in plan.items()}
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        raise FirstFlashError(f"cannot read the flash plan of {build}, {error}") from error
    require(sorted(files) == [BOOTLOADER, TABLE, OTADATA, APP],
            "the flash plan must hold only bootloader, partition table, otadata and app0")
    missing = [str(path) for path in files.values() if not path.is_file()]
    require(not missing, f"missing build files {', '.join(missing)}")
    return files


def make(board: boards.Board, build: Path, out: Path) -> str:
    """Merge the build into out, prove each part equals its build file and return the SHA-256."""
    require(out.name.endswith(SUFFIX), f"the image name must end in {SUFFIX}")
    files = build_parts(build)
    # A failed check leaves no image under the release name.
    with tempfile.TemporaryDirectory(dir=out.parent, prefix=".first-flash-") as scratch:
        merged = Path(scratch) / out.name
        pairs = [text for offset in sorted(files) for text in (hex(offset), str(files[offset]))]
        # No --flash-* option, so merge-bin keeps every header byte of the build.
        run([*ESPTOOL, "merge-bin", "--format", "hex", "--output", str(merged), *pairs],
            "merge-bin failed")
        parts = check_image(merged, board)
        for offset, path in files.items():
            require(parts[offset] == path.read_bytes(), f"the image differs from {path.name}")
        check_forbidden(b"".join(parts.values()), (build.resolve(),))
        digest = sha256(merged)
        merged.replace(out)
    Path(f"{out}.sha256").write_text(f"{digest}  {out.name}\n", encoding="ascii")
    return digest


def nvs_namespaces(flash: bytes, entries: list[tuple]) -> set[bytes]:
    """Namespace names in every NVS partition. A namespace is a U8 entry of index 0
    in a 32 byte slot with its name at byte 8 (nvs_types.hpp in ESP-IDF 6.1.1)."""
    names = set()
    for _, kind, subtype, start, size, _ in entries:
        if (kind, subtype) == (1, 2):
            for slot in range(start, start + size, 32):
                if flash[slot:slot + 2] == b"\x00\x01":
                    names.add(flash[slot + 8:slot + 24].split(b"\0", 1)[0])
    return names


def check_backup(path: Path, board: boards.Board) -> bytes:
    """The bytes of a full backup of a board that never ran OpenSensor."""
    require(path.name.startswith(f"{board.backup_prefix}-flash-") and path.suffix == ".bin",
            f"the backup must be named {board.backup_prefix}-flash-*.bin, take one with pixi run backup")
    try:
        flash = path.read_bytes()
    except OSError as error:
        raise FirstFlashError(f"cannot read the backup, {error}") from error
    require(len(flash) == board.flash_bytes, f"the backup must be exactly {board.flash_bytes} bytes")
    table = flash[TABLE:TABLE + TABLE_BYTES]
    # A blank chip has no table. Any other unreadable table cannot be judged.
    entries = [] if table == b"\xff" * TABLE_BYTES else table_entries(table)
    require(not nvs_namespaces(flash, entries) & OUR_NAMESPACES and OUR_IDENTITY.search(flash) is None,
            f"this board already ran OpenSensor. A first flash would destroy its Thing id, pairing PIN, Wi-Fi and "
            f"upload settings and any rows in flash. Nothing was written. Update it with the {board.alias}-flash "
            "task, which keeps them")
    return flash


def run(command: list[str], failure: str) -> None:
    code = subprocess.run(command, check=False).returncode
    require(code == 0, f"esptool exit {code}, {failure}")


def write(board: boards.Board, port: Path, backup: Path, image: Path) -> None:
    require(port.exists() and stat.S_ISCHR(port.stat().st_mode), f"{port} is not a serial device, see pixi run ports")
    check_image(image, board)
    flash = check_backup(backup, board)
    print(f"First flash of {board.slug} on {port} with {image.name}\n  SHA-256 {sha256(image)}\n"
          "This erases the whole flash and replaces the factory firmware. To go back, use\n"
          f"  pixi run restore --board {board.alias} --port {port} {backup}", flush=True)
    esptool = [*ESPTOOL, "--port", str(port), "--baud", "115200", "--before", "default-reset", "--after", "hard-reset"]
    with tempfile.TemporaryDirectory(prefix="first-flash-") as scratch:
        # The bootloader and the partition table do not change while a board
        # runs. They must equal the backup, so another board on this port,
        # such as one that runs OpenSensor, stops here before the erase.
        head = Path(scratch) / "backup-head.bin"
        head.write_bytes(flash[:TABLE + SECTOR])
        run([*esptool, "verify-flash", "0x0", str(head)],
            "the board on this port could not be matched with the backup. Nothing was written")
    run([*esptool, "write-flash", "--erase-all", "0x0", str(image)],
        "the write did not finish and the flash may be erased. Restore the backup with the command above, then "
        "start again")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    make_parser = commands.add_parser("make", help="merge a board build into one checked image")
    make_parser.add_argument("--build", type=Path, required=True)
    make_parser.add_argument("--out", type=Path, required=True)
    check_parser = commands.add_parser("check", help="check an image against the board layout")
    check_parser.add_argument("image", type=Path)
    write_parser = commands.add_parser("write", help="erase a factory board and write the image")
    write_parser.add_argument("--port", type=Path, required=True)
    write_parser.add_argument("--backup", type=Path, required=True)
    write_parser.add_argument("--image", type=Path, required=True)
    for command in (make_parser, check_parser, write_parser):
        command.add_argument("--board", required=True, help="board name tools/boards.py resolves")
    args = parser.parse_args(argv)
    try:
        board = boards.find(args.board)
        if args.command == "make":
            print(f"{make(board, args.build, args.out)}  {args.out.name}")
        elif args.command == "check":
            check_image(args.image, board)
            print(f"{args.image.name} fits {board.slug}, SHA-256 {sha256(args.image)}")
        else:
            write(board, args.port, args.backup, args.image)
    except (boards.BoardError, FirstFlashError) as error:
        print(f"first flash: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
