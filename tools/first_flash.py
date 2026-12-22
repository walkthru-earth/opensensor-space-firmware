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
of `write` and never a side effect of the file. The board decides, not a file.
`write` opens the port once and keeps the chip in the esptool stub from the
first read to the last write, with no reset between. In that one session it
reads the MAC, refuses a board that holds OpenSensor, proves by on chip MD5
that every byte of the flash is in the backup, reads the MAC again and only
then erases. Anything it cannot read or judge is a refusal.

  make   merge the four files of a checked board build into one .hex and write
         <image>.sha256 next to it, then run check against the build
  check  parse an image and compare it with the board's partition layout
  write  take a full backup of a factory board, or check the one given, then
         erase the flash and write the image, all in one session
  restore  write a full backup to the board with the given MAC and to no other,
         run by tools/restore-flash.sh --mac

Usage:
  pixi run first-flash-image make --board cores3 \\
      --build firmware/esp-idf-cores3/build/bringup --out dist/<name>.first-flash.hex
  pixi run first-flash-image check --board cores3 <name>.first-flash.hex
  pixi run first-flash --board cores3 --port <checked port> --image <name>.first-flash.hex

See docs/shared/first-flash.md.
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import stat
import struct
import subprocess
import sys
import tempfile

from esptool import cmds as flasher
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
# Every native app has an ESP-IDF project name that starts with opensensor.
OUR_NAMESPACES = (b"parquet", b"oscfg")
OUR_IDENTITY = re.compile(rb"[a-z0-9]-parquet-v[0-9]")
OUR_PROJECT = b"opensensor"
MD5_CHUNK = target.MIB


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
        code = subprocess.run([*ESPTOOL, "merge-bin", "--format", "hex", "--output", str(merged), *pairs],
                              check=False).returncode
        require(code == 0, f"esptool merge-bin failed with exit {code}")
        parts = check_image(merged, board)
        for offset, path in files.items():
            require(parts[offset] == path.read_bytes(), f"the image differs from {path.name}")
        check_forbidden(b"".join(parts.values()), (build.resolve(),))
        digest = sha256(merged)
        merged.replace(out)
    Path(f"{out}.sha256").write_text(f"{digest}  {out.name}\n", encoding="ascii")
    return digest


def ran_opensensor(data: bytes) -> bool:
    """Our NVS namespace or firmware identity anywhere in the bytes.

    An NVS namespace is a U8 entry of index 0 in a 32 byte slot with its NUL
    padded name at byte 8 (nvs_types.hpp in ESP-IDF 6.1.1). The search covers
    all bytes and not only the NVS partitions of the table, so settings left
    behind by another table count too. An erased entry counts as well."""
    if OUR_IDENTITY.search(data):
        return True
    for name in OUR_NAMESPACES:
        padded = name.ljust(16, b"\0")
        at = data.find(padded)
        while at >= 0:
            if at % 32 == 8 and data[at - 8:at - 6] == b"\x00\x01":
                return True
            at = data.find(padded, at + 1)
    return False


def refuse_ours(ours: bool, board: boards.Board, where: str) -> None:
    require(not ours, f"{where} shows that this board already ran OpenSensor. A first flash would destroy its Thing "
                      "id, pairing PIN, Wi-Fi and upload settings and any rows in flash. Update it with the "
                      f"{board.alias}-flash task, which keeps them")


def flash_table(table: bytes, board: boards.Board) -> list[tuple]:
    """Entries of a foreign partition table. A blank chip has none, any other unreadable table is refused."""
    entries = [] if table == b"\xff" * TABLE_BYTES else table_entries(table)
    require(all(start + size <= board.flash_bytes for _, _, _, start, size, _ in entries),
            "the partition table does not fit the flash")
    return entries


def check_backup(path: Path, board: boards.Board) -> bytes:
    """The bytes of a full backup of a board that never ran OpenSensor."""
    require(path.name.startswith(f"{board.backup_prefix}-flash-") and path.suffix == ".bin",
            f"the backup must be named {board.backup_prefix}-flash-*.bin")
    # The restore command names the real file, and a link may point to another name.
    require(not path.is_symlink(), "the backup is a symbolic link, give the file itself")
    try:
        flash = path.read_bytes()
    except OSError as error:
        raise FirstFlashError(f"cannot read the backup, {error}") from error
    require(len(flash) == board.flash_bytes, f"the backup must be exactly {board.flash_bytes} bytes")
    flash_table(flash[TABLE:TABLE + TABLE_BYTES], board)
    refuse_ours(ran_opensensor(flash), board, "the backup")
    return flash


def connect(port: Path, board: boards.Board):
    """Reset the board into the ROM loader once and start the esptool stub. No later step resets it."""
    esp = flasher.detect_chip(str(port), 115200, "default-reset")
    try:
        require(esp.CHIP_NAME == "ESP32-S3", f"the chip is {esp.CHIP_NAME}, not ESP32-S3")
        require(not esp.secure_download_mode and not esp.get_secure_boot_enabled()
                and not esp.get_flash_encryption_enabled(), "secure boot, flash encryption or secure download is on")
        esp = flasher.run_stub(esp)
        require(esp.IS_STUB, "the esptool stub did not start")
        # No _set_flash_parameters as the esptool commands do before a read. Stub
        # 2.0.0 of the pinned 5.7.0 sets the size from the flash ID at its start
        # and a read past it fails. Check this again when esptool moves.
        flasher.attach_flash(esp)
        size = flasher.detect_flash_size(esp)
        require(size == target.flash_size_name(board),
                f"the board has {size} flash, {board.alias} needs {target.flash_size_name(board)}")
    except BaseException:
        esp._port.close()
        raise
    # write_flash reopens the port by name and goes on after a lost connection.
    # Another board may be there by then, so one lost connection is the end.
    esp.WRITE_FLASH_ATTEMPTS = 1
    return esp


def check_live(esp, board: boards.Board) -> None:
    """Refuse a board that holds OpenSensor now, from its own table, NVS partitions and app headers."""
    for _, kind, subtype, start, size, _ in flash_table(esp.read_flash(TABLE, TABLE_BYTES), board):
        if (kind, subtype) == (1, 2):
            refuse_ours(ran_opensensor(esp.read_flash(start, size)), board, "the NVS on the board")
        if kind == 0:
            head = esp.read_flash(start, identity.DESC_OFFSET + identity.DESC_BYTES)
            project = identity.DESC_OFFSET + identity.FIELDS["project_name"][0]
            refuse_ours(head[project:].startswith(OUR_PROJECT), board, "the app on the board")


def take_backup(esp, board: boards.Board, folder: Path) -> Path:
    """Read the whole flash in this session into a new private file, as tools/backup-flash.sh names it."""
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    path = folder / f"{board.backup_prefix}-flash-{datetime.now(timezone.utc):%Y%m%dT%H%M%SZ}.bin"
    # mkstemp makes the file readable by the owner only. A read that fails
    # leaves nothing under a backup name.
    handle, partial = tempfile.mkstemp(dir=folder, prefix=".first-flash-")
    try:
        with os.fdopen(handle, "wb") as out:
            for start in range(0, board.flash_bytes, MD5_CHUNK):
                print(f"Backing up {start // target.MIB} of {board.flash_bytes // target.MIB} MiB", flush=True)
                out.write(esp.read_flash(start, MD5_CHUNK))
            out.flush()
            os.fsync(out.fileno())
        os.link(partial, path)
    finally:
        os.unlink(partial)
    print(f"Backup {path}\n  SHA-256 {sha256(path)}", flush=True)
    return path


def check_same(esp, flash: bytes) -> None:
    """Every byte the erase will destroy is in the backup, by an MD5 computed on the chip."""
    for start in range(0, len(flash), MD5_CHUNK):
        chunk = flash[start:start + MD5_CHUNK]
        require(esp.flash_md5sum(start, len(chunk)) == hashlib.md5(chunk).hexdigest(),
                f"the flash of this board differs from the backup in {start:#x} to {start + len(chunk) - 1:#x}. It is "
                "another board, or its firmware wrote to flash since. Run the command again without --backup, it "
                "then takes a new backup in the same session")


def restart(esp, reset: bool) -> None:
    """End the session. The result before it stands, so a failed restart is only a note."""
    try:
        if reset:
            flasher.reset_chip(esp, "hard-reset")
    except (Exception, KeyboardInterrupt) as error:
        print(f"The board did not restart, press reset. {error or type(error).__name__}", file=sys.stderr)
    finally:
        esp._port.close()


def write(board: boards.Board, port: Path, backup: Path | None, image: Path, folder: Path) -> None:
    require(port.exists() and stat.S_ISCHR(port.stat().st_mode), f"{port} is not a serial device, see pixi run ports")
    parts = check_image(image, board)
    if backup is not None:
        check_backup(backup, board)
    print(f"First flash of {board.slug} on {port} with {image.name}\n  SHA-256 {sha256(image)}\n"
          "This command cannot tell two board types with the same chip and flash size apart, such as a CoreS3 and a "
          f"Waveshare. Check that the board on this port is a {board.slug}, press Ctrl C if it is not", flush=True)
    esp, erasing, restore = None, False, ""
    try:
        esp = connect(port, board)
        mac = esp.read_mac("BASE_MAC")
        mac_text = bytes(mac).hex(":")
        print(f"Board MAC {mac_text}", flush=True)
        check_live(esp, board)
        saved = take_backup(esp, board, folder) if backup is None else backup
        check_same(esp, check_backup(saved, board))
        require(esp.read_mac("BASE_MAC") == mac, "the board on the port changed")
        restore = shlex.join(["pixi", "run", "restore", "--board", board.alias, "--port", str(port),
                              "--mac", mac_text, str(saved.resolve())])
        print(f"Erasing the whole flash. This replaces the factory firmware. To go back, run\n  {restore}", flush=True)
        erasing = True
        flasher.write_flash(esp, sorted(parts.items()), erase_all=True)
        erasing = False
        print("OpenSensor is written and verified. The board restarts now, press reset if it does not.", flush=True)
    except (Exception, KeyboardInterrupt) as error:
        reason = str(error) or type(error).__name__
        if erasing:
            raise FirstFlashError(f"{reason}\nThe write did not finish and the flash may be empty. Another "
                                  "board may have this port name now. Check it with pixi run ports and "
                                  f"pixi run mac --port {port}. The MAC of this board is {mac_text}. If the port name "
                                  f"changed, change it in this command, which puts the factory firmware back\n"
                                  f"  {restore}\nThen start again") from error
        raise FirstFlashError(f"{reason}. Nothing was written") from error
    finally:
        if esp is not None:
            restart(esp, not erasing)


def restore_board(board: boards.Board, port: Path, mac: str, image: Path) -> None:
    """Write a full backup to the board with this MAC. The MAC check and the write share one session."""
    require(re.fullmatch(r"[0-9a-f]{2}(:[0-9a-f]{2}){5}", mac) is not None, "--mac must look like aa:bb:cc:dd:ee:ff")
    try:
        flash = image.read_bytes()
    except OSError as error:
        raise FirstFlashError(f"cannot read the backup, {error}") from error
    require(len(flash) == board.flash_bytes, f"the backup must be exactly {board.flash_bytes} bytes")
    esp, writing = None, False
    try:
        esp = connect(port, board)
        found = bytes(esp.read_mac("BASE_MAC")).hex(":")
        require(found == mac, f"the board on {port} has MAC {found}, not {mac}. Find its port with pixi run ports")
        writing = True
        flasher.write_flash(esp, [(0, flash)])
        writing = False
        print(f"The backup is written to the board with MAC {mac} and verified", flush=True)
    except (Exception, KeyboardInterrupt) as error:
        state = "The restore did not finish, run it again" if writing else "Nothing was written"
        raise FirstFlashError(f"{error or type(error).__name__}. {state}") from error
    finally:
        if esp is not None:
            restart(esp, not writing)


def cli_path(text: str) -> Path:
    """Pixi runs a task from the repository root and keeps the folder the user typed it in as INIT_CWD."""
    return Path(os.environ.get("INIT_CWD") or os.getcwd()) / text


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    make_parser = commands.add_parser("make", help="merge a board build into one checked image")
    make_parser.add_argument("--build", type=cli_path, required=True)
    make_parser.add_argument("--out", type=cli_path, required=True)
    check_parser = commands.add_parser("check", help="check an image against the board layout")
    check_parser.add_argument("image", type=cli_path)
    write_parser = commands.add_parser("write", help="erase a factory board and write the image")
    write_parser.add_argument("--port", type=Path, required=True)
    write_parser.add_argument("--backup", type=cli_path,
                              help="a full backup of this board as it is now, else the command takes one")
    write_parser.add_argument("--image", type=cli_path, required=True)
    restore_parser = commands.add_parser("restore", help="write a full backup to the board with this MAC")
    restore_parser.add_argument("--port", type=Path, required=True)
    restore_parser.add_argument("--mac", type=str.lower, required=True)
    restore_parser.add_argument("image", type=cli_path)
    for command in (make_parser, check_parser, write_parser, restore_parser):
        command.add_argument("--board", required=True, help="board name tools/boards.py resolves")
    args = parser.parse_args(argv)
    try:
        board = boards.find(args.board)
        if args.command == "make":
            print(f"{make(board, args.build, args.out)}  {args.out.name}")
        elif args.command == "check":
            check_image(args.image, board)
            print(f"{args.image.name} fits {board.slug}, SHA-256 {sha256(args.image)}")
        elif args.command == "restore":
            restore_board(board, args.port, args.mac, args.image)
        else:
            write(board, args.port, args.backup, args.image, boards.ROOT / "backup")
    except (boards.BoardError, FirstFlashError) as error:
        print(f"first flash: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
