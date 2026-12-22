"""Host test for tools/first_flash.py (#45). No SDK, board or serial port is used.

For every registry board it builds a fake ESP-IDF output from the committed
partitions.csv, merges it with the pinned esptool and parses the .hex back.
It then proves that each broken image, build and backup is refused with its
own reason. `write` runs on a fake esptool with a real flash image, a MAC and
a port per board, so a check that reads the wrong bytes or port fails here.
"""

from __future__ import annotations

from collections.abc import Callable
import contextlib
import hashlib
import inspect
import io
import json
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

from esptool import cmds as REAL_FLASHER
from esptool.targets import CHIP_DEFS
from esptool.util import FatalError
from intelhex import IntelHex
from serial import SerialException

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
        local = scratch / "local"
        path_leak = {**parts, ff.APP: app_image(board, str(local.resolve()).encode())}
        refused("the image holds a build path", lambda: ff.make(board, write_build(local, path_leak), bad))
        real = ff.check_image
        ff.check_image = lambda path, on: {**real(path, on), ff.APP: app_image(board, b"other")}
        try:
            refused("the image differs from", lambda: ff.make(board, build, bad))
        finally:
            ff.check_image = real
    refused("must end in", lambda: ff.make(board, build, scratch / "image.bin"))
    assert not list(scratch.glob("bad*")) and not list(scratch.glob(".first-flash-*"))
    return out


def nvs_slot(namespace: bytes) -> bytes:
    return b"\x00\x01\x01\xff" + b"\0" * 4 + namespace.ljust(16, b"\0") + b"\x01" + b"\xff" * 7


def flash_with(board: boards.Board, *patches: tuple[int, bytes], table: list[tuple] | None = None) -> bytes:
    """A foreign flash with two NVS partitions, an app and files, plus patches."""
    end = board.flash_bytes
    rows = table if table is not None else [
        (b"nvs", 1, 2, 0x9000, 0x6000), (b"factory", 0, 0, 0x10000, 0x200000),
        (b"nvs2", 1, 2, 0x210000, 0x4000), (b"ota_1", 0, 0x11, 0x220000, 0x200000),
        (b"vfs", 1, 0x81, 0x420000, end - 0x420000)]
    flash = bytearray(b"\xff" * end)
    packed = b"".join(struct.pack("<2sBBII16sI", b"\xaa\x50", kind, sub, start, size, name, 0)
                      for name, kind, sub, start, size in rows)
    for start, data in ((0, b"factory bootloader"), (ff.TABLE, packed), (0x9040, nvs_slot(b"uiflow")),
                        (0x10000, b"\xe9 factory app"), (end - 64, b"last factory file"), *patches):
        flash[start:start + len(data)] = data
    return bytes(flash)


class Chip:
    """One board with a MAC and a real flash image."""

    def __init__(self, flash: bytes, mac: int = 1):
        self.flash, self.mac, self.boots = bytearray(flash), (2, 0, 0, 0, 0xAB, mac), 0
        self.name, self.size, self.secure, self.encrypted = "ESP32-S3", f"{len(flash) // target.MIB}MB", 0, 0


class Loader:
    """The part of ESPLoader the tool uses, bound to the chip that was on the port when it opened."""

    WRITE_FLASH_ATTEMPTS = 2
    IS_STUB = secure_download_mode = False

    def __init__(self, bench: Bench, port: str):
        self.bench, self.port, self.chip, self._port = bench, port, bench.ports[port], self
        self.CHIP_NAME = self.chip.name

    def close(self) -> None:
        self.bench.event("close", self)

    def read_flash(self, offset: int, length: int, progress_fn=None) -> bytes:
        self.bench.event("read", self)
        assert self.IS_STUB
        return bytes(self.chip.flash[offset:offset + length])

    def flash_md5sum(self, addr: int, size: int) -> str:
        self.bench.event("md5", self)
        assert self.IS_STUB
        return hashlib.md5(self.chip.flash[addr:addr + size]).hexdigest()

    def read_mac(self, mac_type: str = "BASE_MAC") -> tuple[int, ...]:
        self.bench.event("mac", self)
        assert mac_type == "BASE_MAC"
        return self.chip.mac

    def get_secure_boot_enabled(self) -> int:
        return self.chip.secure

    def get_flash_encryption_enabled(self) -> int:
        return self.chip.encrypted


class Bench:
    """A fake esptool.cmds with boards on ports. hook(name, count, loader) may fail or swap a board."""

    def __init__(self, **ports: Chip):
        self.ports = {f"/dev/{name}": chip for name, chip in ports.items()}
        self.events: list[str] = []
        self.hook: Callable[[str, int, Loader], None] = lambda name, count, loader: None

    def event(self, name: str, loader: Loader) -> None:
        self.events.append(name)
        self.hook(name, self.events.count(name), loader)

    def detect_chip(self, port: str, baud: int, connect_mode: str) -> Loader:
        assert (baud, connect_mode) == (115200, "default-reset")
        loader = Loader(self, port)
        self.event("connect", loader)
        return loader

    def run_stub(self, esp: Loader) -> Loader:
        self.event("stub", esp)
        esp.IS_STUB = True
        return esp

    def attach_flash(self, esp: Loader) -> None:
        self.event("attach", esp)

    def detect_flash_size(self, esp: Loader) -> str:
        return esp.chip.size

    def write_flash(self, esp: Loader, addr_data: list[tuple[int, bytes]], erase_all: bool = False) -> None:
        """As esptool 5.7.0 does it, a lost connection reopens the port by name while attempts are left."""
        self.event("write", esp)
        if erase_all:
            esp.chip.flash[:] = b"\xff" * len(esp.chip.flash)
        for offset, data in addr_data:
            for attempt in range(1, esp.WRITE_FLASH_ATTEMPTS + 1):
                try:
                    self.event("part", esp)
                    break
                except SerialException:
                    if attempt == esp.WRITE_FLASH_ATTEMPTS:
                        raise
                    esp.chip = self.ports[esp.port]
            esp.chip.flash[offset:offset + len(data)] = data

    def reset_chip(self, esp: Loader, reset_mode: str) -> None:
        assert reset_mode == "hard-reset"
        self.event("reset", esp)
        esp.chip.boots += 1


def check_fake() -> None:
    """The fake has the call shapes of the pinned esptool, so a changed API fails here."""
    for name, args, extra in (("detect_chip", ("p", 115200, "default-reset"), {}), ("run_stub", (0,), {}),
                              ("attach_flash", (0,), {}), ("detect_flash_size", (0,), {}),
                              ("write_flash", (0, []), {"erase_all": True}), ("reset_chip", (0, "hard-reset"), {})):
        inspect.signature(getattr(REAL_FLASHER, name)).bind(*args, **extra)
        assert callable(getattr(Bench, name))
    stub = CHIP_DEFS["esp32s3"].STUB_CLASS
    for name in ("read_flash", "flash_md5sum", "read_mac", "get_secure_boot_enabled", "get_flash_encryption_enabled"):
        assert callable(getattr(stub, name)), name
    assert stub.WRITE_FLASH_ATTEMPTS == Loader.WRITE_FLASH_ATTEMPTS
    assert "range(1, esp.WRITE_FLASH_ATTEMPTS + 1)" in inspect.getsource(REAL_FLASHER.write_flash)


def check_write(board: boards.Board, image: Path, scratch: Path) -> None:
    """Only a factory board whose every byte is in a backup is erased, in one session."""
    factory = flash_with(board)
    parts = good_parts(board)
    stem = f"{board.backup_prefix}-flash-"
    folder = scratch / "backup"
    wrote = {"write", "part"}

    def attempt(bench: Bench, given: bytes | Path | None = None, port: Path = SerialPort("/dev/a"),
                file: Path = image) -> tuple[int, str]:
        shutil.rmtree(folder, ignore_errors=True)
        backup = given
        if isinstance(given, bytes):
            backup = scratch / f"{stem}given.bin"
            backup.write_bytes(given)
        ff.flasher = bench
        try:
            with contextlib.redirect_stdout(io.StringIO()) as said:
                ff.write(board, port, backup, file, folder)
        except ff.FirstFlashError as error:
            return 1, said.getvalue() + str(error)
        finally:
            ff.flasher = REAL_FLASHER
        return 0, said.getvalue()

    def stays(fragment: str, chip: Chip, given: bytes | Path | None = None, hook=None, **kwargs) -> Bench:
        before, bench = bytes(chip.flash), Bench(a=chip)
        if hook:
            bench.hook = hook
        code, said = attempt(bench, given, **kwargs)
        assert code == 1 and fragment in said, (fragment, code, said[-600:])
        assert not wrote & set(bench.events) and bytes(chip.flash) == before, (fragment, bench.events)
        assert not bench.events or "Nothing was written" in said, said
        return bench

    # The good case, with a backup taken in the session and with one given.
    for given in (None, factory):
        chip, other = Chip(factory), Chip(flash_with(board, (0x9080, nvs_slot(b"parquet"))), mac=2)
        untouched = bytes(other.flash)
        bench = Bench(a=chip, b=other)
        code, said = attempt(bench, given)
        assert code == 0 and "replaces the factory firmware" in said, said
        want = bytearray(b"\xff" * board.flash_bytes)
        for offset, data in parts.items():
            want[offset:offset + len(data)] = data
        assert chip.flash == want and chip.boots == 1 and bytes(other.flash) == untouched
        assert bench.events.count("connect") == bench.events.count("reset") == bench.events.count("close") == 1
        order = [name for name in bench.events if name not in ("read", "md5")]
        assert order == ["connect", "stub", "attach", "mac", "mac", "write", *["part"] * len(parts), "reset",
                         "close"], order
        saved = list(folder.glob("*"))
        if given is None:
            assert len(saved) == 1 and saved[0].name.startswith(stem) and saved[0].read_bytes() == factory
            assert saved[0].stat().st_mode & 0o777 == 0o600
        else:
            assert not saved
    # A blank chip has no table and is fine.
    blank = b"\xff" * board.flash_bytes
    assert attempt(Bench(a=Chip(blank)))[0] == 0

    # Review simulation 1. Our app alone was written after the backup, the
    # bootloader and table did not change.
    ours = "already ran OpenSensor"
    description = bytearray(identity.DESC_BYTES)
    struct.pack_into("<I", description, 0, identity.DESC_MAGIC)
    description[48:48 + 17] = b"opensensor_board\0"
    header = bytes(identity.DESC_OFFSET) + bytes(description)
    name = b"\0" + identity.board_firmware(board, ROOT).encode() + b"\0"
    for patches, where in (
            (((0x9080, nvs_slot(b"parquet")), (0x10000, header + name)), "the NVS on the board"),
            (((0x9080, nvs_slot(b"oscfg")),), "the NVS on the board"),
            (((0xEFE0, nvs_slot(b"parquet")),), "the NVS on the board"),       # last slot, past 0xE000
            (((0x213FE0, nvs_slot(b"parquet")),), "the NVS on the board"),     # second NVS partition
            (((0x10000, header),), "the app on the board"),
            (((0x220000, header),), "the app on the board")):                  # second app partition
        stays(where + " shows", Chip(flash_with(board, *patches)), factory)
        bench = stays(ours, Chip(flash_with(board, *patches)))
        assert not list(folder.glob("*")), "refused after a long backup"
    # An old Arduino image of ours with no settings left has only its identity.
    arduino = flash_with(board, (0x230000, b"\0cores3-parquet-v6.5\0"))
    stays("differs from the backup", Chip(arduino), factory)
    stays("the backup shows", Chip(arduino))
    stays("the backup shows", Chip(arduino), arduino)
    # Our namespace outside every NVS partition of the table.
    hidden = flash_with(board, (0x500000, nvs_slot(b"parquet")))
    stays("the backup shows", Chip(hidden))
    stays("the backup shows", Chip(flash_with(board, (0x4FF000, b"parquet" + b"\0" * 9),
                                              (0x500000, nvs_slot(b"parquet")))))
    # The text alone, not an NVS slot, does not refuse a factory board.
    assert attempt(Bench(a=Chip(flash_with(board, (0x500008, b"parquet" + b"\0" * 9)))))[0] == 0
    # Our own full install, with a backup from before it.
    installed = bytearray(blank)
    for offset, data in parts.items():
        installed[offset:offset + len(data)] = data
    stays("differs from the backup", Chip(bytes(installed)), factory)
    stays("the backup shows", Chip(bytes(installed)))

    # Review simulation 2. The backup is of another unit, stale or lost its
    # tail. One changed byte anywhere is enough, the last one included.
    lost = factory[:-0x1000] + b"\xff" * 0x1000
    stays("differs from the backup", Chip(factory), lost)
    for offset in (1, 0x20, ff.TABLE + 0xC10, 0x9100, 0xF000, 0x10020, 0x3FFFFF, 0x480000, board.flash_bytes - 1):
        changed = bytearray(factory)
        changed[offset] ^= 1
        stays("differs from the backup", Chip(bytes(changed)), factory)

    # Review simulation 3. The board is swapped, or the port moves, after the check.
    runs_ours = Chip(flash_with(board, (0x9080, nvs_slot(b"parquet"))), mac=2)
    kept = bytes(runs_ours.flash)

    def swap_on(event: str, count: int) -> Callable[[str, int, Loader], None]:
        def hook(name: str, seen: int, loader: Loader) -> None:
            if (name, seen) == (event, count):
                loader.bench.ports["/dev/a"] = loader.chip = runs_ours
        return hook

    stays("the board on the port changed", Chip(factory), factory, swap_on("mac", 2))
    stays("the board on the port changed", Chip(factory), factory, swap_on("md5", 3))
    # The connection drops in the write and another board takes the port. The
    # tool must not follow the port name to it.
    chip = Chip(factory)

    def drop(name: str, seen: int, loader: Loader) -> None:
        if (name, seen) == ("part", 2):
            loader.bench.ports["/dev/a"] = runs_ours
            raise SerialException("device disconnected")

    bench = Bench(a=chip)
    bench.hook = drop
    code, said = attempt(bench)
    assert code == 1 and bytes(runs_ours.flash) == kept and "device disconnected" in said, said
    assert "flash may be empty" in said and "Nothing was written" not in said and chip.boots == 0, said

    # The printed command really brings the factory flash back.
    assert bytes(chip.flash) != factory
    mac = "02:00:00:00:ab:01"
    assert f"The MAC of this board is {mac}" in said and "pixi run mac --port /dev/a" in said, said
    assert "pixi run ports" in said and "Another board may have this port name now" in said, said
    command = shlex.split(said.rpartition("factory firmware back\n")[2].splitlines()[0])
    assert command[:9] == ["pixi", "run", "restore", "--board", board.alias, "--port", "/dev/a", "--mac", mac], command
    assert Path(command[9]).is_absolute() and len(command) == 10, command
    check_restore(board, command[3:], chip, runs_ours, factory, scratch)
    assert attempt(Bench(a=chip))[0] == 0

    # Every failed or unclear step before the erase is a refusal.
    def fail_on(event: str, count: int, error: BaseException) -> Callable[[str, int, Loader], None]:
        def hook(name: str, seen: int, loader: Loader) -> None:
            if (name, seen) == (event, count):
                raise error
        return hook

    for event, count in (("connect", 1), ("stub", 1), ("attach", 1), ("mac", 1), ("mac", 2), ("read", 1),
                         ("read", 2), ("read", 7), ("md5", 1), ("md5", 8)):
        stays("lost", Chip(factory), None, fail_on(event, count, FatalError("lost")))
        assert not list(folder.glob(".*")), "a partial backup stayed behind"
    stays("KeyboardInterrupt", Chip(factory), None, fail_on("md5", 2, KeyboardInterrupt()))
    for change, fragment in (({"name": "ESP32-C3"}, "not ESP32-S3"), ({"size": "4MB"}, "the board has 4MB flash"),
                             ({"secure": 1}, "secure boot"), ({"encrypted": 1}, "secure boot, flash encryption")):
        chip = Chip(factory)
        vars(chip).update(change)
        stays(fragment, chip, factory)
    stays("partition table", Chip(flash_with(board, (ff.TABLE, b"\0"))))
    stays("does not fit the flash", Chip(flash_with(board, table=[(b"nvs", 1, 2, 0x9000, board.flash_bytes)])))
    stays("the backup must be exactly", Chip(factory), factory[:-1])
    stays("partition table", Chip(factory), flash_with(board, (ff.TABLE, b"\0")))
    link = scratch / f"{stem}link.bin"
    (scratch / f"{stem}real.bin").write_bytes(factory)
    link.symlink_to(scratch / f"{stem}real.bin")
    stays("symbolic link", Chip(factory), link)
    misnamed = scratch / "other-flash-1.bin"
    misnamed.write_bytes(factory)
    stays("must be named", Chip(factory), misnamed)
    stays("cannot read the backup", Chip(factory), scratch / f"{stem}absent.bin")
    stays("not a serial device", Chip(factory), port=scratch / "build")
    stays("not Intel HEX", Chip(factory), file=scratch / "padded.bin")

    # A board that wrote and verified but did not restart is still a success.
    for error in (SerialException("gone"), KeyboardInterrupt()):
        bench = Bench(a=Chip(factory))
        bench.hook = fail_on("reset", 1, error)
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            code, said = attempt(bench)
        assert code == 0 and "press reset" in errors.getvalue() and bench.events[-1] == "close"
    assert "cannot tell two board types" in said and f"is a {board.slug}, press Ctrl C" in said, said


def restore_script(arguments: list[str], scratch: Path) -> list[str]:
    """The python command tools/restore-flash.sh ends in, recorded by a fake python."""
    fake, out = scratch / "bin", scratch / "argv"
    fake.mkdir(exist_ok=True)
    (fake / "python").write_text(
        '#!/bin/sh\ncase "$1" in */tools/boards.py) exec "$OS_REAL_PYTHON" "$@" ;; esac\n'
        'printf "%s\\n" "$@" >"$OS_FAKE_OUT"\n')
    (fake / "python").chmod(0o755)
    env = dict(os.environ, PATH=f"{fake}{os.pathsep}{os.environ['PATH']}", OS_REAL_PYTHON=sys.executable,
               OS_FAKE_OUT=str(out))
    subprocess.run([str(ROOT / "tools/restore-flash.sh"), *arguments], env=env, cwd=scratch, check=True,
                   capture_output=True)
    return out.read_text().splitlines()


def check_restore(board: boards.Board, printed: list[str], chip: Chip, other: Chip, factory: bytes,
                  scratch: Path) -> None:
    """The restore writes only to the board with the MAC. Without --mac the script is as before."""
    port, path = printed[3], printed[-1]
    assert restore_script([*printed[:4], path], scratch) == [
        "-m", "esptool", "--chip", "esp32s3", "--port", port, "write-flash", "0", path]
    name = Path(path).name
    (scratch / name).write_bytes(factory)
    assert restore_script([*printed[:-1], name], scratch)[-1] == str(scratch.resolve() / name)

    def run(bench: Bench, arguments: list[str]) -> tuple[int, str]:
        argv = restore_script(arguments, scratch)
        assert argv[0] == str(ROOT / "tools/first_flash.py"), argv
        ff.flasher = bench
        try:
            with contextlib.redirect_stdout(io.StringIO()) as said, contextlib.redirect_stderr(said):
                return ff.main(argv[1:]), said.getvalue()
        finally:
            ff.flasher = REAL_FLASHER

    def fail(event: str, error: BaseException | None) -> Callable[[str, int, Loader], None]:
        def hook(name: str, seen: int, loader: Loader) -> None:
            if name == event:
                if error is None:
                    loader.chip.mac = ()
                else:
                    loader.bench.ports[port] = other
                    raise error
        return hook

    broken, kept, right = bytes(chip.flash), bytes(other.flash), chip.mac
    # Another board has the old port name, and a MAC of another board or no MAC.
    for bench, arguments, hook, fragment in (
            (Bench(a=other), printed, None, "has MAC 02:00:00:00:ab:02, not 02:00:00:00:ab:01"),
            (Bench(a=chip), [*printed[:5], "02:00:00:00:ab:03", path], None, "not 02:00:00:00:ab:03"),
            (Bench(a=chip), [*printed[:5], "", path], None, "--mac must look like"),
            (Bench(a=chip), printed, fail("mac", FatalError("no answer")), "no answer. Nothing was written"),
            (Bench(a=chip), printed, fail("mac", None), "has MAC , not"),
            (Bench(a=chip), printed, fail("connect", FatalError("no port")), "no port. Nothing was written")):
        if hook:
            bench.hook = hook
        code, said = run(bench, arguments)
        assert code == 1 and fragment in said, (fragment, code, said)
        assert "write" not in bench.events and bytes(chip.flash) == broken and bytes(other.flash) == kept, fragment
        chip.mac = right
    # Another board takes the port name during the restore.
    bench = Bench(a=chip)
    bench.hook = fail("part", SerialException("unplugged"))
    code, said = run(bench, printed)
    assert code == 1 and "did not finish, run it again" in said and bytes(other.flash) == kept, said
    assert "reset" not in bench.events and bench.events[-1] == "close"
    # The right board, in one session, with the MAC in capitals as well.
    for arguments in (printed, [*printed[:5], printed[5].upper(), path]):
        chip.flash[:] = broken
        bench = Bench(a=chip, b=other)
        code, said = run(bench, arguments)
        assert code == 0 and "is written to the board with MAC" in said, said
        assert bytes(chip.flash) == factory and bytes(other.flash) == kept
        assert bench.events == ["connect", "stub", "attach", "mac", "write", "part", "reset", "close"], bench.events


class SerialPort(type(Path())):
    """A path that passes the serial device check, /dev/a does not exist here."""

    def exists(self, **kwargs) -> bool:
        return True

    def stat(self, **kwargs) -> os.stat_result:
        return os.stat("/dev/null")


def check_cli(board: boards.Board, image: Path) -> None:
    """A file name typed in any folder of the repository works, pixi keeps that folder in INIT_CWD."""
    before = os.environ.get("INIT_CWD")
    os.environ["INIT_CWD"] = str(image.parent)
    try:
        with contextlib.redirect_stdout(io.StringIO()) as said:
            assert ff.main(["check", "--board", board.alias, image.name]) == 0
        assert board.slug in said.getvalue()
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            assert ff.main(["write", "--board", board.alias, "--port", "/dev/none", "--image", image.name]) == 1
        assert "not a serial device" in errors.getvalue()
    finally:
        os.environ.pop("INIT_CWD") if before is None else os.environ.update(INIT_CWD=before)


def check_docs(board: boards.Board) -> None:
    """The first flash page has one command per board with its real backup and file names."""
    page = (ROOT / "docs/shared/first-flash.md").read_text(encoding="utf-8")
    command = (f"pixi run first-flash --board {board.alias} --port <port> \\\n"
               f"  --image opensensor_{board.alias}-{board.telemetry_variant}-<tag>{ff.SUFFIX}\n")
    assert page.count(command) == 1, f"docs/shared/first-flash.md needs this command once\n{command}"
    assert page.count(f"| `{board.alias}` |") == 1, f"docs/shared/first-flash.md has no status row for {board.alias}"


def main() -> int:
    check_fake()
    every = boards.boards()
    for board in every:
        check_docs(board)
        with tempfile.TemporaryDirectory(prefix="os-first-flash-") as raw:
            scratch = Path(raw)
            image = check_images(board, scratch)
            check_write(board, image, scratch)
            check_cli(board, image)
    print(f"first flash tests passed for {', '.join(board.alias for board in every)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
