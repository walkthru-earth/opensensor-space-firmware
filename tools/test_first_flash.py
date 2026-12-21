"""Host test for tools/first_flash.py (#45). No SDK, board or serial port is used.

For every registry board it builds a fake ESP-IDF output from the committed
partitions.csv, merges it with the pinned esptool and parses the .hex back.
It then proves that each broken image, build and backup is refused with its
own reason, and that `write` calls esptool only after every check passed, on
a fake esptool.
"""

from __future__ import annotations

from collections.abc import Callable
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

from intelhex import IntelHex

import boards
import check_idf_target as target
import first_flash as ff
import release_identity as identity

ROOT = Path(__file__).resolve().parents[1]
KINDS = {"app": 0, "data": 1}
SUBTYPES = {"nvs": 2, "ota": 0, "ota_0": 0x10, "ota_1": 0x11, "coredump": 3, "spiffs": 0x82}
PLAN = {ff.BOOTLOADER: "bootloader/bootloader.bin", ff.TABLE: "partition_table/partition-table.bin",
        ff.OTADATA: "ota_data_initial.bin", ff.APP: "app.bin"}


def csv_table(board: boards.Board) -> bytes:
    """partition-table.bin of the board's committed partitions.csv, as gen_esp32part.py writes it."""
    table = b""
    for line in (ROOT / board.app / "partitions.csv").read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            name, kind, subtype, offset, size, flags = (field.strip() for field in line.split(","))
            assert not flags, line
            table += struct.pack("<2sBBII16sI", b"\xaa\x50", KINDS[kind], SUBTYPES[subtype], int(offset, 0),
                                 int(size, 0), name.encode(), 0)
    table += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table).digest()
    return table.ljust(ff.TABLE_BYTES, b"\xff")


def esp_image(payload: bytes, flash_bytes: int, chip: int = ff.CHIP_ID_ESP32S3) -> bytes:
    """One valid image with a checksum and an appended SHA-256."""
    payload = payload.ljust((len(payload) + 3) & ~3, b"\0")
    header = bytearray(ff.IMAGE_HEADER)
    header[0:4] = bytes([identity.IMAGE_MAGIC, 1, 2, ff.FLASH_SIZE_CODE[flash_bytes] << 4 | 0xF])
    struct.pack_into("<H", header, 12, chip)
    header[23] = 1
    data = bytes(header) + struct.pack("<II", 0x3C000020, len(payload)) + payload
    checksum = 0xEF
    for byte in payload:
        checksum ^= byte
    data = data.ljust(((len(data) + 16) & ~15) - 1, b"\0") + bytes([checksum])
    return data + hashlib.sha256(data).digest()


def app_image(board: boards.Board, extra: bytes = b"", firmware: str = "", chip: int = ff.CHIP_ID_ESP32S3) -> bytes:
    firmware = firmware or identity.board_firmware(board, ROOT)
    description = struct.pack("<I", identity.DESC_MAGIC).ljust(identity.DESC_BYTES, b"\0")
    return esp_image(description + b"\0" + firmware.encode() + b"\0" + extra, board.flash_bytes, chip)


def good_parts(board: boards.Board) -> dict[int, bytes]:
    return {ff.BOOTLOADER: esp_image(b"bootloader", board.flash_bytes), ff.TABLE: csv_table(board),
            ff.OTADATA: b"\xff" * ff.OTADATA_BYTES, ff.APP: app_image(board)}


def write_build(build: Path, parts: dict[int, bytes]) -> Path:
    for offset, data in parts.items():
        path = build / PLAN[offset]
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    (build / "flasher_args.json").write_text(json.dumps(
        {"flash_files": {hex(offset): PLAN[offset] for offset in parts}}))
    return build


def write_hex(path: Path, parts: dict[int, bytes]) -> Path:
    image = IntelHex()
    for offset, data in parts.items():
        image.puts(offset, data)
    image.write_hex_file(str(path))
    return path


def refused(fragment: str, action: Callable[[], object]) -> None:
    try:
        action()
    except ff.FirstFlashError as error:
        assert fragment in str(error), (fragment, str(error))
    else:
        raise AssertionError(f"accepted a case that should fail with {fragment!r}")


def check_images(board: boards.Board, scratch: Path) -> Path:
    """The merged image matches the board, and every broken one is refused."""
    parts = good_parts(board)
    layout = target.layout(board)
    assert target.partitions(parts[ff.TABLE]) == layout, "partitions.csv differs from check_idf_target.py"
    build = write_build(scratch / "build", parts)
    out = scratch / f"{board.alias}{ff.SUFFIX}"
    with contextlib.redirect_stdout(io.StringIO()):
        digest = ff.make(board, build, out)
    assert Path(f"{out}.sha256").read_text() == f"{digest}  {out.name}\n"
    assert ff.check_image(out, board) == parts

    # Read back without the tool's own parser. Nothing outside the four parts,
    # so no byte for NVS, app1, the core dump or the flash archive.
    raw = IntelHex(str(out))
    assert raw.minaddr() == 0 and raw.maxaddr() == ff.APP + len(parts[ff.APP]) - 1
    held = set(raw.addresses())
    for name, _, _, start, size, _ in layout:
        assert (name in ("otadata", "app0")) == any(start <= address < start + size for address in held), name

    app, boot, table = parts[ff.APP], parts[ff.BOOTLOADER], parts[ff.TABLE]
    region = {name: start for name, _, _, start, _, _ in layout}
    other = next(b for b in boards.boards() if b.alias != board.alias)
    small = board.flash_bytes == boards.FLASH_SIZES[0]
    other_size = boards.FLASH_SIZES[1 if small else 0]
    # Split, so tools/check_secrets.py does not read this file as a key.
    secrets = (b"-----BEGIN RSA " + b"PRIVATE KEY-----\n" + b"A" * 64, b"sck_" + b"a1" * 16, b"AKIA" + b"A" * 16,
               b"https://x/?sv=1&sig=" + b"a" * 40, b"/Users/someone/src/main.cpp", b"/home/runner/work/main.cpp",
               str(ROOT).encode())
    flipped = bytearray(app)
    flipped[ff.IMAGE_HEADER + 100] ^= 1
    moved = bytearray(table)
    moved[4 + 32 * 2 + 1] ^= 0x10
    cases = [
        ("the image writes over nvs", {region["nvs"] - 0x400: b"x" * 0x500}),
        ("image runs start at", {region["nvs"] + 0x1000: b"settings"}),
        ("image runs start at", {region["app1"]: b"x"}),
        ("image runs start at", {region["coredump"]: b"x"}),
        ("image runs start at", {region["spiffs"]: b"x"}),
        ("image runs start at", {ff.TABLE: None}),
        ("image runs start at", {ff.BOOTLOADER: None}),
        ("bootloader is not an ESP image", {ff.BOOTLOADER: b"\0" * 64}),
        ("bootloader is not built for ESP32-S3", {ff.BOOTLOADER: esp_image(b"b", board.flash_bytes, chip=5)}),
        ("the bootloader is not built for", {ff.BOOTLOADER: esp_image(b"b", other_size)}),
        ("bytes follow the bootloader", {ff.BOOTLOADER: boot + b"hidden"}),
        ("partition table", {ff.TABLE: bytes(moved)}),
        ("the partition table is not 0xc00 bytes", {ff.TABLE: table[:-1]}),
        ("otadata is not blank", {ff.OTADATA: b"\0" + b"\xff" * (ff.OTADATA_BYTES - 1)}),
        ("app checksum", {ff.APP: bytes(flipped)}),
        ("app SHA-256", {ff.APP: app[:-1] + bytes([app[-1] ^ 1])}),
        ("app is cut short", {ff.APP: app[:-40]}),
        ("bytes follow the app", {ff.APP: app + b"hidden"}),
        ("the image has no app description", {ff.APP: esp_image(b"\0" * 300, board.flash_bytes)}),
        (f"not for {board.alias}", {ff.APP: app_image(other)}),
        *(("the image holds", {ff.APP: app_image(board, secret)}) for secret in secrets),
    ]
    for number, (fragment, change) in enumerate(cases):
        broken = {offset: data for offset, data in {**parts, **change}.items() if data is not None}
        path = write_hex(scratch / f"broken-{number}{ff.SUFFIX}", broken)
        refused(fragment, lambda path=path: ff.check_image(path, board))

    raw_image = scratch / "padded.bin"
    raw_image.write_bytes(raw.tobinstr())
    refused("is not Intel HEX", lambda: ff.check_image(raw_image, board))
    copy = scratch / f"copy{ff.SUFFIX}"
    copy.write_bytes(out.read_bytes())
    Path(f"{copy}.sha256").write_text(f"{'0' * 64}  {copy.name}\n")
    refused("download it again", lambda: ff.check_image(copy, board))

    # A build that fails leaves nothing under the release name.
    bad = scratch / f"bad{ff.SUFFIX}"
    with contextlib.redirect_stdout(io.StringIO()):
        leaky = {**parts, ff.APP: app_image(board, secrets[0])}
        refused("the image holds", lambda: ff.make(board, write_build(scratch / "leaky", leaky), bad))
        nvs = write_build(scratch / "nvs", parts)
        plan = json.loads((nvs / "flasher_args.json").read_text())
        plan["flash_files"]["0x9000"] = PLAN[ff.APP]
        (nvs / "flasher_args.json").write_text(json.dumps(plan))
        refused("the flash plan must hold only", lambda: ff.make(board, nvs, bad))
    refused("must end in", lambda: ff.make(board, build, scratch / "image.bin"))
    assert not list(scratch.glob("bad*")) and not list(scratch.glob(".first-flash-*"))
    return out


def factory_flash(board: boards.Board, namespace: bytes = b"uiflow", tail: bytes = b"") -> bytes:
    """A foreign image with a 0x6000 byte NVS partition, as the factory CoreS3 has."""
    table = struct.pack("<2sBBII16sI", b"\xaa\x50", 1, 2, 0x9000, 0x6000, b"nvs", 0)
    slot = b"\x00\x01\x01\xff" + b"\0" * 4 + namespace.ljust(16, b"\0") + b"\x01" + b"\xff" * 7
    flash = b"factory bootloader".ljust(ff.TABLE, b"\xff") + table.ljust(0x1000, b"\xff")
    return (flash + b"\xff" * 64 + slot + tail).ljust(board.flash_bytes, b"\xff")


FAKE_ESPTOOL = """import json, os, sys
with open(os.environ["OS_FAKE_LOG"], "a") as log:
    log.write(json.dumps(sys.argv[1:]) + "\\n")
sys.exit(2 if os.environ["OS_FAKE_FAIL"] in sys.argv else 0)
"""


def check_write(board: boards.Board, image: Path, scratch: Path) -> None:
    """esptool erases only a board whose backup is foreign and matches the port."""
    stem = f"{board.backup_prefix}-flash-"
    backup = scratch / f"{stem}20261222T000000Z.bin"
    log, fake, port = scratch / "log", scratch / "fake.py", Path("/dev/null")
    fake.write_text(FAKE_ESPTOOL)
    real = ff.ESPTOOL
    ff.ESPTOOL = [sys.executable, str(fake), "--chip", "esp32s3"]

    def attempt(fail: str = "", path: Path = backup, to: Path = port, hex_file: Path = image) -> list[list[str]]:
        log.write_text("")
        with contextlib.redirect_stdout(io.StringIO()) as printed, \
                contextlib.redirect_stderr(io.StringIO()) as errors, \
                environment(OS_FAKE_LOG=str(log), OS_FAKE_FAIL=fail or "nothing"):
            code = ff.main(["write", "--board", board.alias, "--port", str(to), "--backup", str(path),
                            "--image", str(hex_file)])
        assert (code == 0) == (not errors.getvalue()), errors.getvalue()
        attempt.said = printed.getvalue() + errors.getvalue()
        return [json.loads(line) for line in log.read_text().splitlines()]

    try:
        for flash in (factory_flash(board), b"\xff" * board.flash_bytes):
            backup.write_bytes(flash)
            calls = attempt()
            assert len(calls) == 2 and "verify-flash" in calls[0], calls
            assert calls[1][-4:] == ["write-flash", "--erase-all", "0x0", str(image)], calls
            assert "replaces the factory firmware" in attempt.said and "pixi run restore" in attempt.said
        # Another board on the port, or no connection, stops before the erase.
        calls = attempt(fail="verify-flash")
        assert len(calls) == 1 and "Nothing was written" in attempt.said, (calls, attempt.said)
        assert len(attempt(fail="write-flash")) == 2 and "Restore the backup" in attempt.said

        ours = identity.board_firmware(board, ROOT).encode()
        for flash in (factory_flash(board, b"parquet"), factory_flash(board, b"oscfg"),
                      factory_flash(board, tail=b"\0" + ours + b"\0")):
            backup.write_bytes(flash)
            assert attempt() == [] and "already ran OpenSensor" in attempt.said, attempt.said
        backup.write_bytes(factory_flash(board)[:-1])
        assert attempt() == [] and "must be exactly" in attempt.said
        damaged = bytearray(factory_flash(board))
        damaged[ff.TABLE] = 0
        backup.write_bytes(damaged)
        assert attempt() == [] and "partition table" in attempt.said
        backup.write_bytes(factory_flash(board))
        misnamed = scratch / "other-flash-1.bin"
        misnamed.write_bytes(b"")
        assert attempt(path=misnamed) == [] and "must be named" in attempt.said
        assert attempt(path=scratch / f"{stem}absent.bin") == [] and "cannot read the backup" in attempt.said
        assert attempt(to=scratch / "log") == [] and "not a serial device" in attempt.said
        assert attempt(hex_file=scratch / "padded.bin") == [] and "not Intel HEX" in attempt.said
    finally:
        ff.ESPTOOL = real


def check_docs(board: boards.Board) -> None:
    """The first flash page has one command per board with its real backup and file names."""
    page = (ROOT / "docs/shared/first-flash.md").read_text(encoding="utf-8")
    command = (f"pixi run first-flash --board {board.alias} --port <port> \\\n"
               f"  --backup backup/{board.backup_prefix}-flash-<stamp>.bin \\\n"
               f"  --image opensensor_{board.alias}-{board.telemetry_variant}-<tag>{ff.SUFFIX}\n")
    assert page.count(command) == 1, f"docs/shared/first-flash.md needs this command once\n{command}"
    assert page.count(f"| `{board.alias}` |") == 1, f"docs/shared/first-flash.md has no status row for {board.alias}"


@contextlib.contextmanager
def environment(**values: str):
    before = {name: os.environ.get(name) for name in values}
    os.environ.update(values)
    try:
        yield
    finally:
        for name, value in before.items():
            os.environ.pop(name) if value is None else os.environ.update({name: value})


def main() -> int:
    every = boards.boards()
    for board in every:
        check_docs(board)
        with tempfile.TemporaryDirectory(prefix="os-first-flash-") as raw:
            scratch = Path(raw)
            image = check_images(board, scratch)
            check_write(board, image, scratch)
    print(f"first flash tests passed for {', '.join(board.alias for board in every)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
