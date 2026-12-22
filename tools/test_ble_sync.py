"""Frame-level tests for tools/ble_sync.py against docs/shared/ble-sync-protocol.md v3.

Run: pixi run python tools/test_ble_sync.py
A fake client answers control writes with scripted response frames; nothing
touches a radio. This proves the host parser's reading of the contract, not
the firmware.
"""
import argparse
import asyncio
import contextlib
import getpass
import hashlib
import io
import json
import binascii
import os
from pathlib import Path
import struct
import sys
import tempfile
import warnings
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

import ble_sync as ble

NAME = "thing=abc/unsynced/boot=def/data_unsynced_def_0-1-0.parquet"
FILE = b"PAR1" + bytes(range(256)) * 3 + struct.pack("<I", 40) + b"PAR1"
CONFIG = (b'{"ble":{"pair":"random","pin_set":1,"pin_default":0,"bonds":1,"display":1},'
          b'"wifi":{"on":0,"ssid":"","psk_set":0,"state":"off","ip":"","rssi":0,"mac":"aa"},'
          b'"lan":{"on":1,"port":47390,"host":"os-6b40","clients":0}}')
TOKEN = bytes(range(32))
LOG = b"PARQUET BEGIN x\n" + b"BLE CONNECT peer=y\n" * 20
INFO = b'{"proto":3,"max_read":16384,"thing":"abc","dev":"0123456789ab"}'
STATUS = b'{"part":3,"qf":7,"qb":123456,"open":0,"open_rg":0}'
# Protocol 3 goldens, byte for byte from docs/shared/ble-sync-protocol.md.
GOLDEN_LIST_END = bytes.fromhex("117011010001000066ed0000040000")
GOLDEN_LIST_END_V2 = bytes.fromhex("11" + "7011" + "0100" + "0066ed00" + "00040000")  # 13-byte u16 count
GOLDEN_EVENT = bytes.fromhex("78000000070000000302ffff00000200")
GOLDEN_DIAG = bytes.fromhex("4c0200" + "0000" + "0500" + "0000" + "0100" + "0000" * 13 + "01") + GOLDEN_EVENT
GOLDEN_BYE = bytes.fromhex("4b0104030201f5ff0300100e0000")
# GET_DESCRIPTOR offset 512 length 1024, and the header of the 0x4f chunk
# that answers it on a 1300 byte template, byte for byte from the protocol doc.
GOLDEN_GET_DESCRIPTOR = bytes.fromhex("11" "00020000" "0004")
GOLDEN_DESCRIPTOR_CHUNK_HEADER = bytes.fromhex("4f" "14050000" "00020000")
DESCRIPTOR = b'{"type":"Feature","id":"template","x":"' + b"a" * 1259 + b'"}'
GOLDEN_ABORTED_IDLE = bytes.fromhex("4d00")
GOLDEN_ABORTED_READ = bytes.fromhex("4d03")
# LIST_SINCE request and LIST_SINCE_END, byte for byte from the protocol doc.
GOLDEN_LIST_SINCE = bytes.fromhex("10d4c3b2a1db25350100112233445566778899aabbccddeeff0700000000000000")
GOLDEN_LIST_SINCE_END = bytes.fromhex("4e020000000000e80300000a00000002d4c3b2a1dc253501"
                                      "00112233445566778899aabbccddeeff2a00000000000000")


# GET_CONFIG page 6, the owner description, with two byte UTF-8 characters.
PAGE6 = ('{"owner":{"description":"Air near the Nile, '
         '\u0627\u0644\u0642\u0627\u0647\u0631\u0629"}}').encode()
# GET_CONFIG page 7, the board keys, as a CrowPanel reports them.
PAGE7 = b'{"panel":{"theme":"dark","refresh_s":"60"},"sen6x":{"co2_asc":true}}'


class FakeClient:
    """Scripted device: LIST of two files, one openable file served in chunks."""

    def __init__(self, chunk=100, drop_frame=False, list_end=None, auth_refused=False, att_error=None,
                 list_since=True):
        self.chunk = chunk
        # False answers LIST_SINCE with ERROR 11, as firmware without it does.
        self.list_since = list_since
        self.since_requests = []
        # Raise this from every Control write, as a backend does when NimBLE
        # rejects an unpaired write at the ATT layer. The normal BLE case.
        self.att_error = att_error
        # Answer every Control write with ERROR 14. Over LAN a bad token, over
        # BLE only the firmware fallback if its check and ATT ever diverge.
        self.auth_refused = auth_refused
        self.writes = 0
        self.list_end = list_end
        self.reading = False
        self.callback = None
        self.handle = 0
        self.drop_frame = drop_frame
        # OPENED declares this size instead of the real one, and READ sends
        # this many extra bytes in its last CHUNK, as a hostile device would.
        self.open_size = None
        self.overrun = 0
        self.closed = []
        self.mtu_size = 517
        # GET_DESCRIPTOR: served bytes (None answers ERROR 17), the frame
        # budget, offsets whose first reply is lost (or every reply when
        # descriptor_drop_always), and a stale chunk sent ahead of the reply.
        self.descriptor = DESCRIPTOR
        self.descriptor_budget = 512
        self.descriptor_drop = set()
        self.descriptor_drop_always = False
        # Templates swapped in, one per request at a nonzero offset, as a
        # reflash between chunks would.
        self.descriptor_next = []
        self.descriptor_stale = False
        self.descriptor_requests = []
        # CONFIG replies as BLE CONFIG_CHUNK frames of this slice size, as the
        # firmware sends them when the JSON does not fit the ATT payload.
        # config_drop names the chunk index never sent, config_skew changes the
        # total from that chunk index on, config_short lowers the total of
        # every chunk so the last slice runs past it.
        self.config_chunk = None
        self.config_drop = None
        self.config_skew = None
        self.config_short = 0
        # config_body replaces every CONFIG body, to send malformed JSON.
        self.config_body = None
        # The page byte of every GET_CONFIG, 0 for an empty body.
        self.config_pages = []

    def emit_config(self, flags: int, text: bytes):
        if self.config_body is not None:
            text = self.config_body
        if self.config_chunk is None:
            self.emit(bytes([ble.F_CONFIG, flags]) + text)
            return
        for index, offset in enumerate(range(0, len(text), self.config_chunk)):
            if index == self.config_drop:
                continue
            total = len(text) - self.config_short
            total += 1 if self.config_skew is not None and index >= self.config_skew else 0
            self.emit(bytes([ble.F_CONFIG_CHUNK, flags]) + struct.pack("<HH", total, offset)
                      + text[offset:offset + self.config_chunk])

    async def start_notify(self, _uuid, callback):
        self.callback = callback

    def emit(self, frame: bytes):
        self.callback(None, bytearray(frame))

    async def read_gatt_char(self, uuid):
        if uuid == ble.INFO:
            return bytearray(INFO)
        return bytearray(STATUS if uuid == ble.STATUS else b'{"buf":1}')

    async def write_gatt_char(self, _uuid, data, response=True):
        op = data[0]
        self.writes += 1
        if self.att_error is not None:
            raise self.att_error
        if self.auth_refused:
            self.emit(bytes([ble.F_ERROR, op, 14]) + b"auth")
            return
        if op == ble.OP_LIST_SINCE:
            self.since_requests.append(bytes(data))
            if not self.list_since:
                self.emit(bytes([ble.F_ERROR, op, 11]))
                return
            self.emit(bytes([ble.F_FILE]) + struct.pack("<I", len(FILE)) + NAME.encode())
            self.emit(bytes([ble.F_FILE]) + struct.pack("<I", 7) + b"legacy-parquet/x.parquet")
            self.emit(GOLDEN_LIST_SINCE_END)
        elif op == ble.OP_LIST:
            self.emit(bytes([ble.F_FILE]) + struct.pack("<I", len(FILE)) + NAME.encode())
            self.emit(bytes([ble.F_FILE]) + struct.pack("<I", 7) + b"legacy-parquet/x.parquet")
            self.emit(self.list_end or bytes([ble.F_LIST_END]) + struct.pack("<IHII", 2, 0, 1000, 10))
        elif op == ble.OP_OPEN:
            name = data[1:].decode()
            if name != NAME:
                self.emit(bytes([ble.F_ERROR, op, 3]) + b"not finalized")
                return
            self.handle += 1
            crc = binascii.crc32(FILE) & 0xFFFFFFFF
            size = len(FILE) if self.open_size is None else self.open_size
            self.emit(bytes([ble.F_OPENED]) + struct.pack("<HII", self.handle, size, crc) + name.encode())
        elif op == ble.OP_READ:
            handle, offset, length = struct.unpack_from("<HII", data, 1)
            end = min(len(FILE), offset + length)
            first = True
            for position in range(offset, end, self.chunk):
                if self.drop_frame and first:
                    first = False
                    continue  # simulate a lost notification: parser must reject
                extra = b"x" * self.overrun if position + self.chunk >= end else b""
                self.emit(bytes([ble.F_CHUNK]) + struct.pack("<HI", handle, position)
                          + FILE[position:min(end, position + self.chunk)] + extra)
            self.emit(bytes([ble.F_READ_END]) + struct.pack("<HIB", handle, end + self.overrun, 0))
        elif op == ble.OP_CLOSE:
            (handle,) = struct.unpack_from("<H", data, 1)
            self.closed.append(handle)
            self.emit(bytes([ble.F_CLOSED]) + struct.pack("<H", handle))
        elif op == ble.OP_SET_TIME:
            (epoch,) = struct.unpack_from("<q", data, 1)
            self.emit(bytes([ble.F_TIME_SET]) + struct.pack("<qq", epoch, 123456))
        elif op == ble.OP_FLUSH:
            self.emit(bytes([ble.F_ERROR, op, 10]) + b"empty")
        elif op == ble.OP_STATUS:
            self.emit(bytes([ble.F_STATUS]) + STATUS)
        elif op == ble.OP_GET_CONFIG:
            assert len(data) in (1, 2)
            page = data[1] if len(data) == 2 else 0
            self.config_pages.append(page)
            if page == 1:
                self.emit_config(0, b'{"location":{"cell":"","resolution":8,"cell_resolution":null,"lat":null,"lon":null,"country":""}}')
            elif page == 5:
                self.emit_config(0, b'{"owner":{"title":"","provider":"","url":""},"thing":{"deployment_id":"cairo-07"}}')
            elif page == 6:
                self.emit_config(0, PAGE6)
            elif page == 7:
                self.emit_config(0, PAGE7)
            else:
                self.emit_config(0, CONFIG)
        elif op == ble.OP_SET_CONFIG:
            lines = data[1:].decode().split("\n")
            if any(line.startswith("ble.pin=") and len(line) != len("ble.pin=") + 6 for line in lines):
                self.emit(bytes([ble.F_ERROR, op, 12]) + b"ble.pin")
                return
            self.emit_config(1, CONFIG.replace(b'"random"', b'"fixed"'))
        elif op == ble.OP_WIFI_SCAN:
            self.emit(bytes([ble.F_WIFI_AP]) + struct.pack("<bBB", -58, 3, 6) + b"home")
            self.emit(bytes([ble.F_WIFI_AP]) + struct.pack("<bBB", -80, 0, 11) + b"cafe")
            self.emit(bytes([ble.F_WIFI_SCAN_END]) + struct.pack("<HB", 2, 0))
        elif op == ble.OP_GET_TOKEN:
            self.emit(bytes([ble.F_TOKEN]) + struct.pack("<H", 47390) + TOKEN)
        elif op == ble.OP_LOG_TAIL:
            (max_bytes,) = struct.unpack_from("<H", data, 1)
            text = LOG[-max_bytes:]
            for position in range(0, len(text), 50):
                self.emit(bytes([ble.F_LOG]) + text[position:position + 50])
            self.emit(bytes([ble.F_LOG_END]) + struct.pack("<IH", len(LOG), len(text)))
        elif op == ble.OP_REBOOT:
            self.emit(bytes([ble.F_REBOOTING]) + struct.pack("<H", 500))
        elif op == ble.OP_GET_DIAG:
            assert len(data) == 1, data
            self.emit(GOLDEN_DIAG)
        elif op == ble.OP_GET_DESCRIPTOR:
            # Mirrors firmware encode_descriptor_chunk, error for error.
            self.descriptor_requests.append(bytes(data))
            if self.descriptor_next and len(data) == 7 and struct.unpack_from("<I", data, 1)[0]:
                self.descriptor = self.descriptor_next.pop(0)
            if len(data) != 7:
                self.emit(bytes([ble.F_ERROR, op, 1]) + b"descriptor")
                return
            if self.descriptor is None:
                self.emit(bytes([ble.F_ERROR, op, 17]))
                return
            offset, length = struct.unpack_from("<IH", data, 1)
            total = len(self.descriptor)
            if length == 0 or offset >= total:
                self.emit(bytes([ble.F_ERROR, op, 1 if length == 0 else 6]))
                return
            if offset in self.descriptor_drop:
                if not self.descriptor_drop_always:
                    self.descriptor_drop.discard(offset)
                return
            if self.descriptor_stale and offset:
                self.emit(bytes([ble.F_DESCRIPTOR_CHUNK]) + struct.pack("<II", total, 0) + self.descriptor[:4])
            count = min(length, total - offset, self.descriptor_budget - ble.DESCRIPTOR_HEADER)
            self.emit(bytes([ble.F_DESCRIPTOR_CHUNK]) + struct.pack("<II", total, offset)
                      + self.descriptor[offset:offset + count])
        elif op == ble.OP_ABORT:
            assert len(data) == 1, data
            if self.reading:  # a stopped READ ends with ERROR 16, then ABORTED names it
                self.emit(bytes([ble.F_CHUNK]) + struct.pack("<HI", 1, 0) + b"PAR1")
                self.emit(bytes([ble.F_ERROR, ble.OP_READ, 16]) + b"aborted")
                self.emit(GOLDEN_ABORTED_READ)
            else:
                self.emit(GOLDEN_ABORTED_IDLE)


async def run_list_since():
    """LIST_SINCE request, LIST_SINCE_END, cursor file and the ERROR 11 fallback."""
    cursor = {"mount_epoch": 0xA1B2C3D4, "day": 20260315, "boot": "00112233445566778899aabbccddeeff", "seq": 7}
    assert bytes([ble.OP_LIST_SINCE]) + ble.encode_cursor(cursor) == GOLDEN_LIST_SINCE
    end = ble.decode_list_since_end(GOLDEN_LIST_SINCE_END)
    assert end == {"count": 2, "partials": 0, "sd_kib": 1000, "sd_used_kib": 10, "full": False,
                   "unsynced_full": True,
                   "cursor": {"mount_epoch": 0xA1B2C3D4, "day": 20260316,
                              "boot": "00112233445566778899aabbccddeeff", "seq": 42}}, end
    # LIST_END is its first 15 bytes.
    assert ble.decode_list_end(bytes([ble.F_LIST_END]) + GOLDEN_LIST_SINCE_END[1:15])["count"] == 2
    for frame in (GOLDEN_LIST_SINCE_END[:47], GOLDEN_LIST_SINCE_END + b"\0"):
        expect_protocol_error(lambda frame=frame: ble.decode_list_since_end(frame), "must be 48 bytes")
    client = FakeClient()
    session = ble.Session(client)
    await session.start()
    listed, end = await session.list_since(cursor)
    assert client.since_requests == [GOLDEN_LIST_SINCE]
    assert listed == {NAME: len(FILE), "legacy-parquet/x.parquet": 7} and end["cursor"]["seq"] == 42
    old = ble.Session(FakeClient(list_since=False))
    await old.start()
    try:
        await old.list_since(ble.ZERO_CURSOR)
    except ble.ListSinceUnsupported:
        pass
    else:
        raise AssertionError("ERROR 11 must raise ListSinceUnsupported")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "cursors.json"
        assert ble.load_cursor(path, "abc") == ble.ZERO_CURSOR
        ble.save_cursor(path, "abc", end["cursor"])
        ble.save_cursor(path, "other", cursor)
        assert ble.load_cursor(path, "abc") == end["cursor"]
        assert ble.load_cursor(path, "other") == cursor
        assert ble.load_cursor(path, "new") == ble.ZERO_CURSOR
        # A corrupt file or entry warns and falls back to a full listing.
        for text in ("{not json", "[1, 2]", '{"abc": {"boot": "zz"}}', '{"abc": 7}', "\udcff"):
            path.write_text(text, errors="surrogateescape")
            warnings = io.StringIO()
            with contextlib.redirect_stderr(warnings):
                assert ble.load_cursor(path, "abc") == ble.ZERO_CURSOR, text
            assert "warning: ignoring" in warnings.getvalue(), text
        # Saving over a corrupt file replaces it with a valid one.
        path.write_text("{not json")
        with contextlib.redirect_stderr(io.StringIO()):
            ble.save_cursor(path, "abc", end["cursor"])
        assert ble.load_cursor(path, "abc") == end["cursor"]
    print("PASS ble_sync LIST_SINCE: request and end goldens, cursor per thing, corrupt cursor fallback, ERROR 11 fallback signal")


async def run_fetch_bounds():
    """#258. A device declared size over the serial path's 32 MiB cap is
    refused before any READ, and a CHUNK past the requested window is
    refused before it is kept."""
    assert ble.device.MAX_FILE_BYTES == 32 * 1024 * 1024
    for size in (ble.device.MAX_FILE_BYTES + 1, 0xFFFFFFFF):
        client = FakeClient()
        client.open_size = size
        session = ble.Session(client)
        await session.start()
        writes = client.writes
        try:
            await session.fetch(NAME, 250)
        except ble.ProtocolError as error:
            assert "over the 33554432 byte host cap" in str(error), error
        else:
            raise AssertionError(f"declared size {size} must be refused")
        # OPEN then CLOSE, no READ was sent.
        assert client.writes == writes + 2 and client.closed == [client.handle], (client.writes, client.closed)
    # The cap itself is allowed through to the reads, which then follow the
    # real file and fail on the short READ_END, not on the size.
    client = FakeClient()
    client.open_size = ble.device.MAX_FILE_BYTES
    session = ble.Session(client)
    await session.start()
    try:
        await session.fetch(NAME, 250)
    except ble.ProtocolError as error:
        assert "host cap" not in str(error), error
    else:
        raise AssertionError("a size the file does not hold must fail")
    for overrun in (1, 4096):
        client = FakeClient()
        client.overrun = overrun
        session = ble.Session(client)
        await session.start()
        try:
            await session.fetch(NAME, 250)
        except ble.ProtocolError as error:
            assert "runs past the 250 byte window" in str(error), error
        else:
            raise AssertionError("a CHUNK past the window must fail")
    print("PASS ble_sync fetch bounds: declared size over 32 MiB refused before READ, no bytes kept past a window")


async def run_token_handling():
    """#258. The LAN token never reaches argv or stdout, and --save writes it
    0600 into a regular file with one link."""
    import os
    import stat

    secret = TOKEN.hex()
    # No --token argument, so the secret cannot sit in argv for `ps`.
    # Not as an abbreviation of --token-file either, which would read the
    # secret as a path.
    forms = [["--token", secret, "info"], ["--tok", secret, "info"], [f"--token={secret}", "info"],
             ["info", "--token", secret], ["info", f"--token={secret}"], ["info", secret.upper()]]
    for form in forms:
        flag = form[0]
        argv = ["ble_sync.py", "--lan", "h", *form]
        with patch.object(ble, "connect", AsyncMock(side_effect=AssertionError("must not connect"))), \
                patch.object(sys, "argv", argv), contextlib.redirect_stderr(io.StringIO()) as err:
            try:
                await asyncio.to_thread(ble.main)
            except SystemExit as error:
                assert error.code == 2, error
            else:
                raise AssertionError(f"{flag} must be refused")
        assert "error:" in err.getvalue(), err.getvalue()
        # argparse names the bad word in its message, and that word is the
        # token, so the message is redacted (#262).
        assert secret not in err.getvalue().lower() and "<redacted>" in err.getvalue(), err.getvalue()

    async def token_command(save):
        client = FakeClient()
        client.disconnect = AsyncMock()
        session = ble.Session(client)
        await session.start()
        with patch.object(ble, "connect", AsyncMock(return_value=(client, session))), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            await ble.cmd_token(SimpleNamespace(save=save))
        assert client.disconnect.await_count == 1
        return out.getvalue()

    printed = await token_command(None)
    assert secret not in printed and "token=<masked> sha256=" in printed, printed
    assert hashlib.sha256(TOKEN).hexdigest()[:8] in printed, printed
    with tempfile.TemporaryDirectory() as raw:
        root = Path(raw)
        target = root / "new" / "lan-token.txt"
        printed = await token_command(target)
        assert secret not in printed and "mode=0600" in printed, printed
        assert target.read_text() == secret + "\n"
        assert stat.S_IMODE(target.stat().st_mode) == 0o600, oct(target.stat().st_mode)
        assert stat.S_IMODE(target.parent.stat().st_mode) & 0o077 == 0, oct(target.parent.stat().st_mode)
        # An existing wider file is narrowed to 0600 and replaced whole.
        wide = root / "wide.txt"
        wide.write_text("x" * 200)
        wide.chmod(0o644)
        await token_command(wide)
        assert wide.read_text() == secret + "\n" and stat.S_IMODE(wide.stat().st_mode) == 0o600
        # A symlink and a second hard link are refused and their targets kept.
        outside = root / "outside.txt"
        outside.write_text("keep\n")
        link = root / "link.txt"
        link.symlink_to(outside)
        hard = root / "hard.txt"
        os.link(outside, hard)
        # A folder on the way that is a link is refused, never followed, and
        # nothing is written in the folder it points at (#262).
        linked_folder = root / "linked"
        linked_folder.symlink_to(root / "real", target_is_directory=True)
        (root / "real").mkdir()
        for path in (link, hard, linked_folder / "token.txt", linked_folder / "deeper" / "token.txt"):
            try:
                await token_command(path)
            except SystemExit as error:
                assert secret not in str(error), error
            else:
                raise AssertionError(f"{path.name} must be refused")
        assert outside.read_text() == "keep\n"
        assert list((root / "real").iterdir()) == [], list((root / "real").iterdir())
        # A FIFO is refused without blocking on the open.
        fifo = root / "fifo.txt"
        os.mkfifo(fifo)
        try:
            await token_command(fifo)
        except SystemExit as error:
            assert "not a regular file" in str(error) or "cannot write" in str(error), error
        else:
            raise AssertionError("a FIFO must be refused")
        # Relative and absolute names both walk, nested folders are made.
        cwd = os.getcwd()
        os.chdir(root)
        try:
            await token_command(Path("rel") / "a" / "token.txt")
        finally:
            os.chdir(cwd)
        assert (root / "rel" / "a" / "token.txt").read_text() == secret + "\n"

        # load_token reads the file, refuses bad content without echoing it,
        # and warns when the file is open to group or others.
        assert ble.load_token(SimpleNamespace(token_file=str(target))) == TOKEN
        for args in (SimpleNamespace(), SimpleNamespace(token_file=None)):
            try:
                ble.load_token(args)
            except SystemExit as error:
                assert "--token-file" in str(error), error
            else:
                raise AssertionError("--lan without a token file must fail")
        bad = root / "bad.txt"
        for body in ("zz" * 32, secret[:-2], secret + "00", "SECRETBODY"):
            bad.write_text(body)
            bad.chmod(0o600)
            try:
                ble.load_token(SimpleNamespace(token_file=str(bad)))
            except SystemExit as error:
                assert body not in str(error) and "64 hex" in str(error), error
            else:
                raise AssertionError(f"{body!r} must be refused")
        for missing in (str(root / "missing.txt"), secret):
            try:
                ble.load_token(SimpleNamespace(token_file=missing))
            except SystemExit as error:
                assert "cannot read" in str(error) and secret not in str(error), error
            else:
                raise AssertionError("a missing token file must fail")
        target.chmod(0o644)
        with contextlib.redirect_stderr(io.StringIO()) as err:
            assert ble.load_token(SimpleNamespace(token_file=str(target))) == TOKEN
        assert "chmod 600" in err.getvalue() and secret not in err.getvalue(), err.getvalue()
        target.chmod(0o600)
        with contextlib.redirect_stderr(io.StringIO()) as err:
            ble.load_token(SimpleNamespace(token_file=str(target)))
        assert err.getvalue() == "", err.getvalue()
    print("PASS ble_sync token: no --token argument, masked print, --save 0600 with link refusal, file checks")


# A dated Hive folder and file stems as a CoreS3 lists them since #143.
SIDECAR_THING = "7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46"
SIDECAR_BOOT = "5e9d0c7b31a84f62b8d47a10c3e6f295"
SIDECAR_DAY = f"thing={SIDECAR_THING}/year=2026/month=10/day=24"
# The pinned File Item of that Thing. Only the values that describe the
# Parquet bytes change below.
EXAMPLE_ITEM = (Path(__file__).parent / "fixtures/stac/examples" / SIDECAR_DAY
                / f"data_0815_{SIDECAR_BOOT}_412-487-0.json")


def sidecar_for(parquet_name: str, parquet: bytes, rows: int, **asset) -> bytes:
    """The canonical one line File Item a board writes beside `parquet_name`."""
    item = json.loads(EXAMPLE_ITEM.read_text())
    stem = parquet_name.rsplit("/", 1)[1].removesuffix(".parquet")
    item["id"] = stem
    item["assets"]["data"] |= {"href": f"./{stem}.parquet", "file:size": len(parquet),
                               "file:checksum": "1220" + hashlib.sha256(parquet).hexdigest(),
                               "table:row_count": rows} | asset
    return json.dumps(item, separators=(",", ":")).encode()


def board_archive() -> dict[str, bytes]:
    """Two dated Parquet files with sidecars, one dated without and one
    undated, in the order LIST sends them."""
    import pyarrow as pa
    import pyarrow.parquet as pq

    files: dict[str, bytes] = {}
    for index, name in enumerate((f"{SIDECAR_DAY}/data_0815_{SIDECAR_BOOT}_1-3-0.parquet",
                                  f"{SIDECAR_DAY}/data_0830_{SIDECAR_BOOT}_4-6-0.parquet",
                                  f"{SIDECAR_DAY}/data_0845_{SIDECAR_BOOT}_7-9-0.parquet",
                                  f"thing={SIDECAR_THING}/unsynced/boot={SIDECAR_BOOT}/data_unsynced_1-3-0.parquet")):
        sink = pa.BufferOutputStream()
        pq.write_table(pa.table({"sequence": [index * 3 + 1, index * 3 + 2, index * 3 + 3]}), sink)
        files[name] = sink.getvalue().to_pybytes()
        if index < 2:
            files[name.removesuffix(".parquet") + ".json"] = sidecar_for(name, files[name], 3)
    return files


class ArchiveClient:
    """Serves `files` in dict order, as LIST, LIST_SINCE, OPEN and READ do."""

    def __init__(self, files: dict[str, bytes], *, open_errors=None, read_errors=(), read_status=(),
                 crc_skew=(), size_skew=(), lost_link=None, close_errors=()):
        self.files = files
        self.opened: list[str] = []
        # Faults by name. OPEN answers this ERROR code, READ answers ERROR 5,
        # READ_END carries status 4, OPENED declares a wrong CRC, LIST
        # declares one byte more, and the exception that ends the link.
        self.open_errors, self.read_errors, self.read_status = open_errors or {}, read_errors, read_status
        self.close_errors = close_errors  # CLOSE answers ERROR 5
        self.crc_skew, self.size_skew, self.lost_link = crc_skew, size_skew, lost_link or {}

    async def start_notify(self, _uuid, callback):
        self.callback = callback

    async def read_gatt_char(self, _uuid):
        return bytearray(INFO)

    async def disconnect(self):
        pass

    def emit(self, frame: bytes):
        self.callback(None, bytearray(frame))

    async def write_gatt_char(self, _uuid, data, response=True):
        op = data[0]
        if op in (ble.OP_LIST, ble.OP_LIST_SINCE):
            for name, payload in self.files.items():
                self.emit(bytes([ble.F_FILE]) + struct.pack("<I", len(payload) + (name in self.size_skew))
                          + name.encode())
            end = struct.pack("<IHII", len(self.files), 0, 1000, 10)
            self.emit(bytes([ble.F_LIST_END]) + end if op == ble.OP_LIST else
                      bytes([ble.F_LIST_SINCE_END]) + end + GOLDEN_LIST_SINCE_END[15:])
        elif op == ble.OP_OPEN:
            name = data[1:].decode()
            if name in self.lost_link:
                raise self.lost_link[name]
            self.opened.append(name)
            payload = self.files[name]
            if name in self.open_errors:
                self.emit(bytes([ble.F_ERROR, op, self.open_errors[name]]) + name.encode())
                return
            self.emit(bytes([ble.F_OPENED])
                      + struct.pack("<HII", len(self.opened), len(payload),
                                    binascii.crc32(payload) ^ (name in self.crc_skew)) + name.encode())
        elif op == ble.OP_READ:
            handle, offset, length = struct.unpack_from("<HII", data, 1)
            if self.opened[-1] in self.read_errors:
                self.emit(bytes([ble.F_ERROR, op, 5]) + b"handle")
                return
            if self.opened[-1] in self.read_status:
                self.emit(bytes([ble.F_READ_END]) + struct.pack("<HIB", handle, offset, 4))
                return
            part = self.files[self.opened[-1]][offset:offset + length]
            for at in range(0, len(part), 500):
                self.emit(bytes([ble.F_CHUNK]) + struct.pack("<HI", handle, offset + at) + part[at:at + 500])
            self.emit(bytes([ble.F_READ_END]) + struct.pack("<HIB", handle, offset + len(part), 0))
        elif op == ble.OP_CLOSE:
            if self.opened[-1] in self.close_errors:
                self.emit(bytes([ble.F_ERROR, op, 5]) + b"handle")
                return
            self.emit(bytes([ble.F_CLOSED]) + bytes(data[1:3]))
        else:
            raise AssertionError(f"unexpected op 0x{op:02x}")


async def archive_command(command, files, faults=None, **args) -> tuple[ArchiveClient, str, BaseException | None]:
    """Runs one CLI command against `files`. Returns client, stdout and error."""
    client = ArchiveClient(files, **(faults or {}))
    session = ble.Session(client)
    await session.start()
    printed, failure = io.StringIO(), None
    with patch.object(ble, "connect", AsyncMock(return_value=(client, session))), \
            contextlib.redirect_stdout(printed), contextlib.redirect_stderr(io.StringIO()):
        try:
            await command(SimpleNamespace(lan=None, **args))
        except (ble.ProtocolError, ValueError, OSError, SystemExit) as error:
            failure = error
    return client, printed.getvalue(), failure


async def run_sidecars():
    """LIST, fetch and sync on a board that sends STAC sidecars (#143)."""
    import bench_lan_concurrency
    import parquet_device as device

    files = board_archive()
    names = list(files)
    parquet, sidecar = names[:2]
    pairs = [name for name in names if name.endswith(".json")]

    _, text, failure = await archive_command(ble.cmd_list, files, since=None)
    assert failure is None, failure
    shown = [line.split()[2].removeprefix("name=") for line in text.splitlines() if line.startswith("BLE FILE")]
    assert sorted(shown) == sorted(names) and "count=6" in text, text
    for name in pairs:  # the Parquet first, then its sidecar
        assert shown.index(name) == shown.index(name.removesuffix(".json") + ".parquet") + 1, shown
    session = ble.Session(ArchiveClient(files))
    await session.start()
    since, _ = await patched_since(session, len(files))
    assert list(since) == names, since

    # Only the sidecar of a dated Parquet is a name. Everything else that ends
    # in .json, and every other suffix or unsafe path, stays refused.
    for name in names:
        assert device.safe_archive_name(name) == name
    stem = parquet.removesuffix(".parquet")
    for bad in (stem + ".json.partial", stem + ".jsonl", stem + ".txt", stem + ".JSON", stem + ".parquet.json",
                "/" + sidecar, "../" + sidecar, sidecar.replace("/year", "/../year"), sidecar.replace("/year", "//year"),
                sidecar + "\n", sidecar.replace("2026", "\u0662026"), "output/" + sidecar, "flash-conflict/" + sidecar,
                "quarantine/" + sidecar, "legacy-parquet/x.json", "manifest.json", "x.json", ".json",
                names[-1].removesuffix(".parquet") + ".json", sidecar.replace(SIDECAR_BOOT, SIDECAR_BOOT.upper()),
                sidecar.replace(SIDECAR_THING, "a" * 129), sidecar.replace("_1-3-0", "_1-3"),
                sidecar.replace("_1-3-0", "_1-3-" + "0" * 400)):
        try:
            device.safe_archive_name(bad)
        except ValueError:
            continue
        raise AssertionError(f"accepted {bad!r}")
    try:
        device.safe_name(sidecar)  # the serial paths carry Parquet only
    except ValueError:
        pass
    else:
        raise AssertionError("safe_name must stay Parquet only")
    # A sidecar follows its Parquet, so one without it breaks the contract.
    for order in ([sidecar], [sidecar, parquet]):
        _, _, failure = await archive_command(ble.cmd_list, {name: files[name] for name in order}, since=None)
        assert isinstance(failure, ble.ProtocolError) and "before its Parquet" in str(failure), failure

    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        out = root / "all"
        client, text, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
        assert failure is None, failure
        assert sorted(client.opened) == sorted(names)
        for name in pairs:
            assert client.opened.index(name) == client.opened.index(name.removesuffix(".json") + ".parquet") + 1
        for name, payload in files.items():
            assert (out / "output" / name).read_bytes() == payload
        manifest = json.loads((out / "manifest.json").read_text())
        assert (manifest["total_files"], manifest["parquet_files"], manifest["sidecar_files"]) == (6, 4, 2), manifest
        assert manifest["total_rows"] == 12 and manifest["sidecar_failures"] == [], manifest
        # --limit cuts the same order, so a sidecar never comes without its Parquet.
        client, _, failure = await archive_command(ble.cmd_sync, files, out=root / "some", limit=3)
        assert failure is None and client.opened == [names[-1], parquet, sidecar], (client.opened, failure)

        # A single sidecar needs its Parquet in the same archive folder.
        single = root / "single"
        client, _, failure = await archive_command(ble.cmd_fetch, files, file=sidecar, out=single)
        assert isinstance(failure, SystemExit) and parquet in str(failure) and not client.opened, failure
        for name in (parquet, sidecar, sidecar):  # the same bytes again are accepted
            _, text, failure = await archive_command(ble.cmd_fetch, files, file=name, out=single)
            assert failure is None, failure
            assert json.loads(text)["sha256"] == hashlib.sha256(files[name]).hexdigest()
        _, _, failure = await archive_command(
            ble.cmd_fetch, files | {sidecar: files[sidecar].replace(b'"moving"', b'"static"')}, file=sidecar, out=single)
        assert isinstance(failure, device.SidecarError) and "different bytes" in str(failure), failure

        # A transfer that is no whole JSON object is discarded.
        for bad in (b"[]", b"{}\n", b"{", b"{" + b" " * device.MAX_SIDECAR_BYTES + b"}"):
            _, _, failure = await archive_command(ble.cmd_fetch, files | {sidecar: bad}, file=sidecar, out=single)
            assert isinstance(failure, ble.ProtocolError), (bad[:9], failure)
        # A Parquet still needs its magic, whatever a sidecar may look like.
        _, _, failure = await archive_command(ble.cmd_fetch, files | {parquet: b"{" + b" " * 20 + b"}"},
                                              file=parquet, out=single)
        assert isinstance(failure, ble.ProtocolError) and "PAR1" in str(failure), failure

        # A sidecar that does not describe its Parquet is never stored. The
        # rest of the archive still arrives, and the command fails at the end.
        good, item = files[parquet], json.loads(files[sidecar])
        wrong = {
            "JSON": b"{not json}",
            "deep": b'{"a":' + b"[" * 200000 + b"]" * 200000 + b"}",
            "utf8": b'{"a":"\xff"}',
            "constant": files[sidecar].replace(b'"moving"', b"NaN"),
            "type": json.dumps(item | {"type": "Catalog"}).encode(),
            "id": json.dumps(item | {"id": "data_other"}).encode(),
            "long id": json.dumps(item | {"id": "x" * 400000}).encode(),
            "collection": json.dumps(item | {"collection": "other"}).encode(),
            "assets": json.dumps(item | {"assets": []}).encode(),
            "href": sidecar_for(parquet, good, 3, href="./other.parquet"),
            "file:size": sidecar_for(parquet, good, 3, **{"file:size": len(good) + 1}),
            "file:checksum": sidecar_for(parquet, good + b"x", 3, **{"file:size": len(good)}),
            "table:row_count": sidecar_for(parquet, good, 4),
        }
        for index, (what, payload) in enumerate(wrong.items()):
            out = root / f"wrong-{index}"
            _, text, failure = await archive_command(ble.cmd_sync, files | {sidecar: payload}, out=out, limit=0)
            assert isinstance(failure, ble.ProtocolError) and "1 sidecar" in str(failure), (what, failure)
            assert "PASS" not in text, text
            assert not (out / "output" / sidecar).exists(), what
            assert all((out / "output" / name).is_file() for name in names if name != sidecar), what
            assert not [path for path in out.rglob(".*")], "temporary files are removed"
            failures = json.loads((out / "manifest.json").read_text())["sidecar_failures"]
            assert [entry["name"] for entry in failures] == [sidecar], failures
            assert len(failures[0]["error"]) < 400, "a long device value is cut"
            if what in ("JSON", "deep", "utf8", "constant"):
                assert "not valid JSON" in failures[0]["error"], (what, failures)

        # Whatever is wrong with one sidecar alone, every Parquet still arrives,
        # and a rerun into the same folder works, bad again or repaired.
        bad_files = {
            "open 3": ({}, {"open_errors": {sidecar: 3}}),
            "open 4": ({}, {"open_errors": {sidecar: 4}}),
            "read error": ({}, {"read_errors": {sidecar}}),
            "read status": ({}, {"read_status": {sidecar}}),
            "first brace": ({sidecar: b"[" + files[sidecar][1:]}, {}),
            "last brace": ({sidecar: files[sidecar] + b"\n"}, {}),
            "over the cap": ({sidecar: b"{" + b" " * device.MAX_SIDECAR_BYTES + b"}"}, {}),
            "crc": ({}, {"crc_skew": {sidecar}}),
            "listed size": ({}, {"size_skew": {sidecar}}),
        }
        for index, (what, (changed, faults)) in enumerate(bad_files.items()):
            out = root / f"bad-{index}"
            for attempt in range(2):
                _, text, failure = await archive_command(ble.cmd_sync, files | changed, faults, out=out, limit=0)
                assert isinstance(failure, ble.ProtocolError) and "1 sidecar" in str(failure), (what, attempt, failure)
                assert "PASS" not in text and not (out / "output" / sidecar).exists(), what
                assert all((out / "output" / name).read_bytes() == files[name] for name in names if name != sidecar)
                manifest = json.loads((out / "manifest.json").read_text())
                assert [entry["name"] for entry in manifest["sidecar_failures"]] == [sidecar], (what, manifest)
            _, text, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
            assert failure is None and "PASS 6 files" in text, (what, failure)
            assert (out / "output" / sidecar).read_bytes() == files[sidecar], what
            assert json.loads((out / "manifest.json").read_text())["sidecar_failures"] == [], what
            # Both earlier reports are kept, and a complete archive is closed.
            assert sorted(path.name for path in out.glob("manifest*")) == [
                "manifest-1.json", "manifest-2.json", "manifest.json"], what
            assert json.loads((out / "manifest-1.json").read_text())["sidecar_failures"], what
            client, _, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
            assert isinstance(failure, SystemExit) and not client.opened, (what, failure)

        # Something else already under the sidecar name is kept as it is.
        for what in ("other bytes", "link", "folder"):
            out = root / f"taken-{what}"
            (out / "output" / SIDECAR_DAY).mkdir(parents=True)
            taken = out / "output" / sidecar
            if what == "other bytes":
                taken.write_bytes(b"{}")
            elif what == "link":
                taken.symlink_to(root / "elsewhere.json")
            else:
                taken.mkdir()
            _, _, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
            assert isinstance(failure, ble.ProtocolError) and "1 sidecar" in str(failure), (what, failure)
            assert all((out / "output" / name).is_file() for name in names if name != sidecar), what
            assert not (root / "elsewhere.json").exists()
            assert what != "other bytes" or taken.read_bytes() == b"{}"

        # An unfinished archive of another Thing, or a report that cannot be
        # read, is never continued.
        out = root / "bad-other"
        await archive_command(ble.cmd_sync, files, {"open_errors": {sidecar: 3}}, out=out, limit=0)
        report = json.loads((out / "manifest.json").read_text())
        for text in (json.dumps(report | {"device": report["device"] | {"thing": "other"}}), "{", "[]",
                     json.dumps(report | {"sidecar_failures": []}), json.dumps(report | {"sidecar_failures": ["x"]}),
                     json.dumps(report | {"sidecar_failures": 1})):
            (out / "manifest.json").write_text(text)
            client, _, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
            assert isinstance(failure, SystemExit) and not client.opened, failure
            assert (out / "manifest.json").read_text() == text

        # A lost link is not a bad file. It stops the sync, on a sidecar too,
        # writes no report, and the same folder can be used again.
        for index, (name, error) in enumerate((
                (sidecar, ble.LinkClosedByDevice(ble.wire.decode_bye(GOLDEN_BYE))),
                (sidecar, ble.ProtocolError("no response frame within deadline")),
                (sidecar, ble.BleakError("Not connected")), (sidecar, ConnectionResetError("reset")),
                (sidecar, TimeoutError("write timed out")), (parquet, TimeoutError()),
                (parquet, ble.BleakError("Not connected")))):
            out = root / f"lost-{index}"
            client, text, failure = await archive_command(ble.cmd_sync, files, {"lost_link": {name: error}},
                                                          out=out, limit=0)
            assert isinstance(failure, ble.ProtocolError) and "sync stopped" in str(failure), failure
            assert str(error) in str(failure) and name in str(failure), failure
            assert not isinstance(error, TimeoutError) or "did not complete" in str(failure), failure
            assert "PASS" not in text and not (out / "manifest.json").exists()
            assert names[2] not in client.opened, "nothing is asked for after the link is lost"
            _, _, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
            assert failure is None, failure
        # Only an ERROR for OPEN or READ is about the file. Any other one stops.
        _, _, failure = await archive_command(ble.cmd_sync, files, {"close_errors": {sidecar}},
                                              out=root / "close", limit=0)
        assert isinstance(failure, ble.ProtocolError) and "sync stopped" in str(failure), failure

        # A rerun with --limit that does not reach a failed sidecar keeps it on
        # the report, so the folder stays open until the sidecar is stored.
        out, second = root / "limited", pairs[1]
        await archive_command(ble.cmd_sync, files, {"open_errors": {second: 3}}, out=out, limit=0)
        first_report = json.loads((out / "manifest.json").read_text())["sidecar_failures"]
        for limit in (1, 4):
            client, text, failure = await archive_command(ble.cmd_sync, files, out=out, limit=limit)
            assert second not in client.opened and len(client.opened) == limit
            assert isinstance(failure, ble.ProtocolError) and "1 sidecar" in str(failure), (limit, failure)
            assert "PASS" not in text and not (out / "output" / second).exists()
            assert json.loads((out / "manifest.json").read_text())["sidecar_failures"] == first_report, limit
        _, text, failure = await archive_command(ble.cmd_sync, files, out=out, limit=5)
        assert failure is None and (out / "output" / second).is_file(), failure
        assert json.loads((out / "manifest.json").read_text())["sidecar_failures"] == []

        # A Parquet fault still stops the sync and stores nothing under that name.
        out = root / "parquet-taken"
        (out / "output" / SIDECAR_DAY).mkdir(parents=True)
        (out / "output" / parquet).write_bytes(b"other")
        _, _, failure = await archive_command(ble.cmd_sync, files, out=out, limit=0)
        assert isinstance(failure, ble.ProtocolError) and "different bytes" in str(failure), failure
        assert (out / "output" / parquet).read_bytes() == b"other"
        for faults in ({"open_errors": {parquet: 3}}, {"crc_skew": {parquet}}, {"size_skew": {parquet}}):
            out = root / f"parquet-{next(iter(faults))}"
            _, _, failure = await archive_command(ble.cmd_sync, files, faults, out=out, limit=0)
            assert isinstance(failure, ble.ProtocolError) and "sync stopped" in str(failure), failure
            assert not (out / "output" / parquet).exists() and not (out / "manifest.json").exists(), faults

        # Neither a symbolic link destination nor a different file is touched.
        (root / "link" / "output" / SIDECAR_DAY).mkdir(parents=True)
        (root / "link/output" / parquet).write_bytes(good)
        (root / "link/output" / sidecar).symlink_to(root / "elsewhere.json")
        _, _, failure = await archive_command(ble.cmd_fetch, files, file=sidecar, out=root / "link")
        assert isinstance(failure, ValueError) and not (root / "elsewhere.json").exists(), failure

    # The LAN bench picks a Parquet to read back, even when a json is larger.
    assert bench_lan_concurrency.largest_parquet({parquet: 900, sidecar: 5000, names[2]: 800}) == parquet
    assert bench_lan_concurrency.largest_parquet({parquet: 11}) is None
    print("PASS ble_sync STAC sidecars: listed after their Parquet, fetched second, matched by size, SHA-256 and rows, "
          "unsafe names refused, a mismatch is never stored")


def run_arguments():
    """No sub command argument may take the place of a global one, as the file
    name of `fetch` once replaced --name and made every scan by name fail."""
    parser = ble.build_parser()
    (commands,) = [action for action in parser._actions if isinstance(action, argparse._SubParsersAction)]
    given = {"name": "OS-6b40", "address": "aa:bb", "timeout": 7.0, "lan": "host:1", "token_file": "token.txt"}
    shared = {action.dest for action in parser._actions if action.dest != "help"}
    assert shared == {*given, "command"}, f"add the new global option to this test: {shared}"
    needs = {"fetch": ["a/b.parquet", "--out", "o"], "sync": ["--out", "o"], "set": ["wifi.on=1"],
             "descriptor": ["--out", "o"], "ota": ["app.bin"]}
    assert needs.keys() <= commands.choices.keys()
    front = [part for dest, value in given.items() for part in ("--" + dest.replace("_", "-"), str(value))]
    for command, sub in commands.choices.items():
        dests = [action.dest for action in sub._actions if action.dest != "help"]
        assert len(dests) == len(set(dests)), f"{command} uses one dest twice: {dests}"
        assert not {*dests} & {*shared, "run"}, f"{command} hides a global argument: {dests}"
        args = vars(parser.parse_args([*front, command, *needs.get(command, [])]))
        assert {dest: args[dest] for dest in given} == given and args["command"] == command, (command, args)
        assert callable(args["run"]), command
    args = parser.parse_args([*front, "fetch", *needs["fetch"]])
    assert (args.name, args.file) == ("OS-6b40", "a/b.parquet")
    print(f"PASS ble_sync arguments: {len(commands.choices)} sub commands parsed, no argument hides a global one")


async def patched_since(session, count):
    end = {"count": count}
    with patch.object(ble, "decode_list_since_end", return_value=end):
        return await session.list_since(dict(ble.ZERO_CURSOR))


async def run():
    await run_fetch_bounds()
    await run_token_handling()
    await run_list_since()
    await run_sidecars()
    run_arguments()
    await run_discovery()
    await run_read_deadlines()
    client = FakeClient()
    session = ble.Session(client)
    await session.start()
    status = await session.status()
    assert status["qf"] == 7 and status["qb"] == 123456 and status["part"] == 3, status
    listed, end = await session.list_files()
    assert listed == {NAME: len(FILE), "legacy-parquet/x.parquet": 7}, listed
    assert end["count"] == 2 and end["sd_kib"] == 1000
    payload, transfer = await session.fetch(NAME, 250)
    assert payload == FILE
    assert transfer["windows"] == -(-len(FILE) // 250), transfer
    result = await session.set_time(1_800_000_000)
    assert result == {"epoch_s": 1_800_000_000, "monotonic_us": 123456}
    try:
        await session.flush()
    except ble.ProtocolError as error:
        assert "code=10" in str(error) and "nothing-to-flush" in str(error), error
    else:
        raise AssertionError("ERROR frame must raise")
    try:
        await session.open("thing=abc/other.parquet")
    except ble.ProtocolError as error:
        assert "code=3" in str(error)
    else:
        raise AssertionError("OPEN of unknown file must raise")
    # A lost CHUNK must be detected by the absolute offset check, never patched over.
    lossy = ble.Session(FakeClient(drop_frame=True))
    await lossy.start()
    try:
        await lossy.fetch(NAME, 250)
    except ble.ProtocolError as error:
        assert "CHUNK offset" in str(error), error
    else:
        raise AssertionError("missing chunk must fail")
    # v2: configuration, scan, token, log, reboot.
    config = await session.get_config()
    assert config["ble"]["pair"] == "random" and config["reboot_required"] is False, config
    location = await session.get_config(1)
    assert location["location"]["cell"] == "" and location["location"]["lat"] is None
    owner = await session.get_config(5)
    assert owner["thing"]["deployment_id"] == "cairo-07", owner
    assert ble.LAST_CONFIG_PAGE == 12
    description = await session.get_config(6)
    assert description == json.loads(PAGE6) | {"reboot_required": False}, description
    writes = client.writes
    # The upload pages (#144) read through the same frame path as 0..7.
    for page in range(8, ble.LAST_CONFIG_PAGE + 1):
        assert await session.get_config(page), page
    assert client.writes == writes + 5, "each upload page is one request"
    assert client.config_pages[-5:] == [8, 9, 10, 11, 12], client.config_pages
    for page in (13, -1):
        try:
            await session.get_config(page)
        except ValueError:
            pass
        else:
            raise AssertionError(f"configuration page {page} must fail before transmission")
    assert client.writes == writes + 5, "an invalid page is never sent"
    changed = await session.set_config(["ble.pair=fixed", "ble.pin=654321"])
    assert changed["ble"]["pair"] == "fixed" and changed["reboot_required"] is True, changed
    try:
        await session.set_config(["ble.pin=12"])
    except ble.ProtocolError as error:
        assert "code=12" in str(error) and "ble.pin" in str(error), error
    else:
        raise AssertionError("invalid config must raise")
    networks = await session.wifi_scan()
    assert [n["ssid"] for n in networks] == ["home", "cafe"] and networks[0]["auth"] == "WPA2", networks
    port, token = await session.get_token()
    assert port == 47390 and token == TOKEN
    text, meta = await session.log_tail(100)
    assert text.encode() == LOG[-100:] and meta["total_bytes_since_boot"] == len(LOG), meta
    assert await session.reboot() == {"delay_ms": 500}
    print("PASS ble_sync frame codec: list, fetch, time, error, lost-chunk detection, config, scan, token, log, reboot")
    await run_auth_refused()
    await run_protocol3()
    await run_lan()
    await run_lan_snapshot_deadlines()
    await run_lan_bye()
    await run_descriptor()
    await run_config_chunks()
    run_secret_values()
    await run_ota()


async def run_config_chunks():
    """BLE CONFIG_CHUNK replies (#151): assembled before decoding, a UTF-8
    character split across chunks, and a gap, a changed total or a missing
    last chunk fail instead of returning partial JSON."""
    slice_bytes = 7
    split = [offset for offset in range(slice_bytes, len(PAGE6), slice_bytes)
             if PAGE6[offset] & 0xC0 == 0x80]
    assert split, "a chunk boundary falls inside a UTF-8 character"
    client = FakeClient()
    client.config_chunk = slice_bytes
    session = ble.Session(client)
    await session.start()
    assert await session.get_config(6) == json.loads(PAGE6) | {"reboot_required": False}
    legacy = await session.get_config()
    assert legacy["ble"]["pair"] == "random" and legacy["reboot_required"] is False, legacy
    changed = await session.set_config(["ble.pair=fixed", "ble.pin=654321"])
    assert changed["ble"]["pair"] == "fixed" and changed["reboot_required"] is True, changed

    async def refused(**fake):
        client = FakeClient()
        client.config_chunk = slice_bytes
        for key, value in fake.items():
            setattr(client, key, value)
        session = ble.Session(client)
        session.frame_timeout = 0.05
        await session.start()
        try:
            await session.get_config(6)
        except ble.ProtocolError as error:
            return str(error)
        raise AssertionError(f"{fake} must not decode")

    assert "CONFIG_CHUNK offset 14, expected 7" in await refused(config_drop=1)
    last = -(-len(PAGE6) // slice_bytes) - 1
    assert "no response frame within deadline" in await refused(config_drop=last)
    assert "flags or total changed" in await refused(config_skew=2)
    # Every chunk names the same short total, so only the last slice runs
    # past it. That fails at once instead of waiting for the deadline.
    short = 2
    assert 0 < short < len(PAGE6) - last * slice_bytes, "the overshoot is in the last slice"
    overshoot = f"slice of {len(PAGE6) - last * slice_bytes} bytes at {last * slice_bytes}"
    assert overshoot + f" does not fit total {len(PAGE6) - short}" in await refused(config_short=short)
    # A body that is not UTF-8 JSON or not an object is a ProtocolError, in
    # one CONFIG frame or assembled from chunks, so the CLI prints FAIL.
    malformed = {b'{"a":"\xff"}': "not valid UTF-8 JSON", '{"a":1}'.encode("utf-16"): "not valid UTF-8 JSON",
                 b'{"owner":': "not valid UTF-8 JSON",
                 b"[1,2]": "CONFIG JSON is list, not an object", b'"x"': "CONFIG JSON is str, not an object"}
    for body, expected in malformed.items():
        for chunk in (None, 2):
            assert expected in await refused(config_body=body, config_chunk=chunk), (body, chunk)

    async def malformed_connect(_args):
        client = FakeClient()
        client.config_body = b"[]"
        client.disconnect = AsyncMock()
        session = ble.Session(client)
        await session.start()
        return client, session

    with patch.object(ble, "connect", malformed_connect), \
            patch.object(sys, "argv", ["ble_sync.py", "config", "--page", "6"]), \
            contextlib.redirect_stderr(io.StringIO()) as err:
        try:
            await asyncio.to_thread(ble.main)
        except SystemExit as error:
            assert error.code == 1, error
        else:
            raise AssertionError("a list CONFIG must fail the CLI")
    assert err.getvalue() == "FAIL CONFIG JSON is list, not an object\n", err.getvalue()

    # The CLI accepts pages 6 and 7, sends them and prints the assembled JSON.
    seen = []

    async def record(args):
        seen.append(args.page)

    for argv in (["ble_sync.py", "config", "--page", "6"], ["ble_sync.py", "config", "--page", "7"],
                 ["ble_sync.py", "config", "--page", "11"], ["ble_sync.py", "config"]):
        with patch.object(ble, "cmd_config", record), patch.object(sys, "argv", argv):
            await asyncio.to_thread(ble.main)
    assert seen == [6, 7, 11, 0], seen
    with patch.object(sys, "argv", ["ble_sync.py", "config", "--page", "13"]), \
            contextlib.redirect_stderr(io.StringIO()):
        try:
            await asyncio.to_thread(ble.main)
        except SystemExit as error:
            assert error.code == 2, error
        else:
            raise AssertionError("--page 13 must be refused")
    client = FakeClient()
    client.config_chunk = slice_bytes
    client.disconnect = AsyncMock()
    session = ble.Session(client)
    await session.start()
    with patch.object(ble, "connect", AsyncMock(return_value=(client, session))), \
            contextlib.redirect_stdout(io.StringIO()) as out:
        await ble.cmd_config(SimpleNamespace(page=6))
    assert json.loads(out.getvalue()) == json.loads(PAGE6) | {"reboot_required": False}, out.getvalue()
    assert client.disconnect.await_count == 1
    # The real handler behind `config --page 7` sends page byte 7 and prints
    # the board keys.
    client = FakeClient()
    client.disconnect = AsyncMock()
    session = ble.Session(client)
    await session.start()
    with patch.object(ble, "connect", AsyncMock(return_value=(client, session))), \
            patch.object(sys, "argv", ["ble_sync.py", "config", "--page", "7"]), \
            contextlib.redirect_stdout(io.StringIO()) as out:
        await asyncio.to_thread(ble.main)
    assert client.config_pages == [7], client.config_pages
    assert json.loads(out.getvalue()) == json.loads(PAGE7) | {"reboot_required": False}, out.getvalue()
    assert client.disconnect.await_count == 1
    print("PASS ble_sync CONFIG_CHUNK: page 6 and legacy replies assembled, UTF-8 split across chunks, "
          "gap, changed total, slice past total, missing last chunk and malformed JSON refused, "
          "CLI --page 6, 7 and 11 accepted, 13 refused, page 7 sent and printed, bad JSON prints FAIL")


# A made up source.coop shaped key, base62 like a real one, so it also
# matches the shape of a variable name.
FAKE_SC_KEY = "sck_FAKEfake0123456789abcdefghij0A1b2C"


def run_secret_values():
    """Secret `set` values (#297 finding 4): @prompt, @env and @env:NAME are
    expanded off argv for the secret keys, a missing variable or a line break
    fails naming it without the value, and any other key or value passes
    through unchanged."""
    env = {"OS_UP_SC_KEY": "secret-from-env", "OS_UP_AZ_SAS_ADD": "tail-part",
           "OS_AZ_KEY": "named-secret", "OS_SAS": "sr=c&sig=EXAMPLEsig"}
    with patch.dict(os.environ, env):
        assert ble.expand_secret_values(["up.sc.key=@env", "up.on=1"]) == \
            ["up.sc.key=secret-from-env", "up.on=1"]
        assert ble.expand_secret_values(["up.az.sas.add=@env"]) == ["up.az.sas.add=tail-part"]
        assert ble.expand_secret_values(["up.az.sas=@env:OS_AZ_KEY"]) == ["up.az.sas=named-secret"]
        # A SAS value keeps its own = signs behind the first one.
        assert ble.expand_secret_values(["up.az.sas=@env:OS_SAS"]) == ["up.az.sas=sr=c&sig=EXAMPLEsig"]
        # Any other key, or a value that is not a directive, passes through.
        assert ble.expand_secret_values(["wifi.ssid=@env", "up.prefix=dev/x"]) == \
            ["wifi.ssid=@env", "up.prefix=dev/x"]
        assert ble.expand_secret_values(["up.s3.key_id=literal@env"]) == ["up.s3.key_id=literal@env"]
    with patch("getpass.getpass", return_value="typed-secret"):
        assert ble.expand_secret_values(["up.sc.key=@prompt"]) == ["up.sc.key=typed-secret"]
    # A terminal that cannot hide input makes the real getpass warn with
    # GetPassWarning and then return the line it read with echo on. The fake
    # does the same, warn and then return, so only the guard that turns the
    # warning into an error makes @prompt refuse the visible secret.
    def echoing_getpass(prompt=""):
        warnings.warn("Can not control echo on the terminal.", getpass.GetPassWarning,
                      stacklevel=2)
        return "echoed-secret"
    with patch("getpass.getpass", side_effect=echoing_getpass):
        try:
            result = ble.expand_secret_values(["up.sc.key=@prompt"])
        except SystemExit as error:
            assert "up.sc.key" in str(error) and "@env" in str(error), error
            assert "echoed-secret" not in str(error), error
        else:
            raise AssertionError(f"a terminal that cannot hide input must refuse @prompt, got {result}")
    # The device PIN is a secret too (AGENTS.md), so ble.pin takes the same
    # directives, @env reads OS_BLE_PIN, and a literal PIN still passes.
    with patch.dict(os.environ, {"OS_BLE_PIN": "<dev pin>", "OS_PIN_NAMED": "<dev pin 2>"}):
        assert ble.expand_secret_values(["ble.pair=fixed", "ble.pin=@env"]) == \
            ["ble.pair=fixed", "ble.pin=<dev pin>"]
        assert ble.expand_secret_values(["ble.pin=@env:OS_PIN_NAMED"]) == ["ble.pin=<dev pin 2>"]
        assert ble.expand_secret_values(["ble.pin=654321"]) == ["ble.pin=654321"]
    with patch("getpass.getpass", return_value="<dev pin>"):
        assert ble.expand_secret_values(["ble.pin=@prompt"]) == ["ble.pin=<dev pin>"]
    # An empty secret, an empty variable or Enter at the prompt, is refused
    # naming the key.
    with patch.dict(os.environ, {"OS_UP_SC_KEY": "", "OS_BLE_PIN": ""}):
        for argv, key in ((["up.sc.key=@env"], "up.sc.key"), (["ble.pin=@env"], "ble.pin")):
            try:
                ble.expand_secret_values(argv)
            except SystemExit as error:
                assert key in str(error) and "empty" in str(error), error
            else:
                raise AssertionError(f"an empty {key} must fail")
    with patch("getpass.getpass", return_value=""):
        try:
            ble.expand_secret_values(["wifi.psk=@prompt"])
        except SystemExit as error:
            assert "wifi.psk" in str(error) and "empty" in str(error), error
        else:
            raise AssertionError("Enter at the prompt must not set an empty secret")
    # A name after @env: that is not a variable name may be the secret pasted
    # by mistake, so it is refused and never repeated in the message.
    for bad in ("sr=c&sig=EXAMPLEsig", "FAKEsecretFAKE/K7fake+FAKEsecretFAKE00",
                "123456", "", "OS-KEY"):
        try:
            ble.expand_secret_values([f"up.sc.key=@env:{bad}"])
        except SystemExit as error:
            assert "up.sc.key" in str(error) and "not an environment variable name" in str(error), error
            assert not bad or bad not in str(error), error
        else:
            raise AssertionError(f"@env: with a non variable name must fail ({len(bad)} chars)")
    # The missing variable cases must hold with or without the operator's
    # own exports, so the names are removed here and patch.dict restores
    # them after.
    with patch.dict(os.environ):
        os.environ.pop("OS_UP_SC_KEY", None)
        os.environ.pop("OS_MISSING", None)
        # The default name is built from the key and is shown. A name given
        # after @env: is never repeated, it may be a pasted secret.
        try:
            ble.expand_secret_values(["up.sc.key=@env"])
        except SystemExit as error:
            assert "OS_UP_SC_KEY" in str(error) and "secret-from-env" not in str(error), error
        else:
            raise AssertionError("a missing secret variable must fail")
        for argv, hidden in ((["up.az.sas=@env:OS_MISSING"], "OS_MISSING"),
                             ([f"up.sc.key=@env:{FAKE_SC_KEY}"], FAKE_SC_KEY)):
            os.environ.pop(hidden, None)
            try:
                ble.expand_secret_values(argv)
            except SystemExit as error:
                assert "not set" in str(error) and hidden not in str(error), error
            else:
                raise AssertionError("a missing secret variable must fail")
    with patch.dict(os.environ, {"OS_UP_SC_KEY": "two\nlines"}):
        try:
            ble.expand_secret_values(["up.sc.key=@env"])
        except SystemExit as error:
            assert "up.sc.key" in str(error) and "two" not in str(error), error
        else:
            raise AssertionError("a secret with a line break must fail")
    print("PASS ble_sync secret set values: @prompt, @env and @env:NAME expanded off argv, "
          "ble.pin included, pass-through for other keys and values, missing variable, "
          "line break, empty value, a non variable @env: name unechoed and an echoing "
          "terminal refused")


def descriptor_offsets(client):
    return [struct.unpack_from("<I", request, 1)[0] for request in client.descriptor_requests]


async def run_descriptor():
    """GET_DESCRIPTOR chunking, re-request, stale drop, hash check and ERROR 17."""
    assert len(DESCRIPTOR) == 1300
    assert struct.pack("<BIH", ble.OP_GET_DESCRIPTOR, 512, 1024) == GOLDEN_GET_DESCRIPTOR
    assert struct.pack("<BII", ble.F_DESCRIPTOR_CHUNK, 1300, 512) == GOLDEN_DESCRIPTOR_CHUNK_HEADER
    digest = hashlib.sha256(DESCRIPTOR).hexdigest()
    info = {"desc": digest[:16]}
    for budget in (512, 1024):
        client = FakeClient()
        client.descriptor_budget = budget
        session = ble.Session(client)
        await session.start()
        data = await session.descriptor()
        assert data == DESCRIPTOR, (budget, len(data))
        step = budget - ble.DESCRIPTOR_HEADER
        assert descriptor_offsets(client) == list(range(0, len(DESCRIPTOR), step)), descriptor_offsets(client)
        assert ble.check_descriptor(data, info, digest.upper()) == digest

    # A lost reply costs one re-request of the same offset, a stale chunk is dropped.
    client = FakeClient()
    client.descriptor_budget = 1024
    client.descriptor_drop = {600}
    client.descriptor_stale = True
    session = ble.Session(client)
    session.frame_timeout = 0.05
    await session.start()
    assert await session.descriptor(length=600) == DESCRIPTOR
    assert descriptor_offsets(client) == [0, 600, 600, 1200], descriptor_offsets(client)

    # A changed total drops the bytes and restarts from offset 0 once.
    other = DESCRIPTOR[:-2] + b'bb"}'
    client = FakeClient()
    client.descriptor_next = [other]
    session = ble.Session(client)
    await session.start()
    assert await session.descriptor() == other
    assert descriptor_offsets(client) == [0, 503, 0, 503, 1006], descriptor_offsets(client)
    # A second change after the restart fails the download.
    client = FakeClient()
    client.descriptor_next = [other, DESCRIPTOR]
    session = ble.Session(client)
    await session.start()
    try:
        await session.descriptor()
    except ble.ProtocolError as error:
        assert "again after a restart" in str(error), error
    else:
        raise AssertionError("a second total change must raise")
    assert descriptor_offsets(client) == [0, 503, 0, 503], descriptor_offsets(client)

    # A reply lost every time gives up after DESCRIPTOR_TRIES requests.
    client = FakeClient()
    client.descriptor_drop = {0}
    client.descriptor_drop_always = True
    session = ble.Session(client)
    session.frame_timeout = 0.05
    await session.start()
    try:
        await session.descriptor()
    except ble.ProtocolError as error:
        assert "deadline" in str(error), error
    else:
        raise AssertionError("a reply lost every time must raise")
    assert descriptor_offsets(client) == [0] * ble.DESCRIPTOR_TRIES

    # An unconfigured board answers ERROR 17, never a retry.
    client = FakeClient()
    client.descriptor = None
    session = ble.Session(client)
    await session.start()
    try:
        await session.descriptor()
    except ble.ProtocolError as error:
        assert "no-descriptor" in str(error), error
    else:
        raise AssertionError("ERROR 17 must raise")
    assert len(client.descriptor_requests) == 1

    # The command writes the exact device bytes after the info desc check.
    client = FakeClient()
    client.disconnect = AsyncMock()
    session = ble.Session(client)
    await session.start()
    session.info = AsyncMock(return_value=info)
    with tempfile.TemporaryDirectory() as tmp, \
            patch.object(ble, "connect", AsyncMock(return_value=(client, session))), \
            contextlib.redirect_stdout(io.StringIO()) as out:
        target = Path(tmp) / "nested" / "template.json"
        await ble.cmd_descriptor(SimpleNamespace(out=target, expect=digest))
        assert target.read_bytes() == DESCRIPTOR
    assert f"sha256={digest}" in out.getvalue() and client.disconnect.await_count == 1, out.getvalue()

    expect_protocol_error(lambda: ble.check_descriptor(DESCRIPTOR + b" ", info), "does not start with")
    expect_protocol_error(lambda: ble.check_descriptor(DESCRIPTOR, {}), "no 16 hex desc")
    expect_protocol_error(lambda: ble.check_descriptor(DESCRIPTOR, info, "0" * 64), "expected")
    print("PASS ble_sync GET_DESCRIPTOR: golden request and header, 512 and 1024 budgets, "
          "re-request after a lost reply, stale chunk dropped, one restart on a changed total, retry limit, "
          "ERROR 17, hash check")


async def run_auth_refused():
    """An unpaired refusal fails at once with a pairing hint and is never retried.

    Over BLE the real case is the ATT error checked second. ERROR 14 is the
    LAN answer and the BLE firmware fallback."""
    client = FakeClient(auth_refused=True)
    session = ble.Session(client)
    await session.start()
    started = asyncio.get_running_loop().time()
    try:
        await session.list_files()
    except ble.ProtocolError as error:
        text = str(error)
        assert "op=0x01 code=14 (auth-failed)" in text and "detail='auth'" in text, text
        assert "Pair the device again" in text and "busy" not in text, text
    else:
        raise AssertionError("ERROR 14 must raise")
    assert client.writes == 1, client.writes
    assert asyncio.get_running_loop().time() - started < 0.5
    print("PASS ble_sync auth refusal: ERROR 14 raises at once with a pairing hint, one write, no busy retry")
    # NimBLE rejects an unencrypted Control write at the ATT layer, so the
    # backend raises before any ERROR frame. Same hint, still one write.
    for wording in ("Insufficient Authentication", "Authentication is insufficient.",
                    "Protocol Error 0x05: Insufficient Authentication",
                    "Protocol Error 0x0C: Insufficient Encryption Key Size",
                    "Protocol Error 0x0F: Insufficient Encryption",
                    "Insufficient encryption", "Not paired"):
        client = FakeClient(att_error=RuntimeError(wording))
        session = ble.Session(client)
        await session.start()
        try:
            await session.list_files()
        except ble.ProtocolError as error:
            assert "refused by ATT" in str(error) and "Pair the device again" in str(error), error
        else:
            raise AssertionError("ATT auth refusal must raise")
        assert client.writes == 1, client.writes
    # Any other backend failure passes through unchanged.
    for other in (OSError("adapter gone"),
                  RuntimeError("Protocol Error 0x08: Insufficient Authorization"),
                  RuntimeError("[org.bluez.Error.NotAuthorized] Not authorized")):
        client = FakeClient(att_error=other)
        session = ble.Session(client)
        await session.start()
        try:
            await session.list_files()
        except ble.ProtocolError:
            raise AssertionError(f"{other!r} must not be mapped")
        except (OSError, RuntimeError):
            pass
    print("PASS ble_sync ATT auth refusal: mapped to the pairing hint, other write errors untouched")


def expect_protocol_error(call, needle):
    try:
        call()
    except ble.ProtocolError as error:
        assert needle in str(error), error
    else:
        raise AssertionError(f"expected ProtocolError containing {needle!r}")


async def run_protocol3():
    """LIST_END width, DIAG, ABORTED and BYE goldens from the protocol 3 contract."""
    assert len(GOLDEN_LIST_END) == 15 and len(GOLDEN_LIST_END_V2) == 13
    assert ble.decode_list_end(GOLDEN_LIST_END) == {"count": 70000, "partials": 1,
                                                    "sd_kib": 15558144, "sd_used_kib": 1024}
    for frame in (GOLDEN_LIST_END_V2, GOLDEN_LIST_END[:14], GOLDEN_LIST_END + b"\0"):
        expect_protocol_error(lambda frame=frame: ble.decode_list_end(frame), "LIST_END must be 15 bytes")
    # A proto 2 device's 13-byte LIST_END fails the listing, never commits it.
    old = ble.Session(FakeClient(list_end=bytes([ble.F_LIST_END]) + struct.pack("<HHII", 2, 0, 1000, 10)))
    await old.start()
    try:
        await old.list_files()
    except ble.ProtocolError as error:
        assert "LIST_END must be 15 bytes, got 13" in str(error), error
    else:
        raise AssertionError("13-byte LIST_END must raise")

    event = ble.decode_event(GOLDEN_EVENT)
    assert event == {"uptime_s": 120, "generation": 7, "reason": "auth-failed", "reason_code": 3,
                     "link": 2, "link_name": "lan2", "err": -1, "queued_frames": 0, "boot_seq": 2}, event
    assert len(GOLDEN_DIAG) == 54
    diag = ble.decode_diag(GOLDEN_DIAG)
    assert diag["boot_seq"] == 2 and len(diag["counts"]) == 17, diag
    assert diag["counts"][1] == 5 and diag["counts"][3] == 1 and sum(diag["counts"]) == 6, diag
    assert diag["events"] == [event], diag
    expect_protocol_error(lambda: ble.decode_diag(GOLDEN_DIAG[:-1]), "DIAG length")
    expect_protocol_error(lambda: ble.decode_diag(GOLDEN_DIAG[:37]), "DIAG length")

    assert ble.decode_aborted(GOLDEN_ABORTED_IDLE) == {"op": 0}
    assert ble.decode_aborted(GOLDEN_ABORTED_READ) == {"op": ble.OP_READ}
    expect_protocol_error(lambda: ble.decode_aborted(b"\x4d"), "ABORTED must be 2 bytes")

    bye = ble.decode_bye(GOLDEN_BYE)
    assert bye == {"reason": "idle-timeout", "reason_code": 1, "generation": 0x01020304,
                   "err": -11, "queued_frames": 3, "uptime_s": 3600}, bye
    expect_protocol_error(lambda: ble.decode_bye(GOLDEN_BYE[:13]), "BYE must be 14 bytes")
    # Codes from a newer device are shown as unknown, never rejected.
    assert ble.decode_bye(bytes([ble.F_BYE, 200]) + GOLDEN_BYE[2:])["reason"] == "unknown"
    assert ble.DISCONNECT_REASONS[16] == "keepalive-failed" and len(ble.DISCONNECT_REASONS) == 17

    client = FakeClient()
    session = ble.Session(client)
    await session.start()
    assert (await session.get_diag())["events"][0]["reason"] == "auth-failed"
    assert await session.abort() == {"op": 0, "error_aborted_op": None}
    client.reading = True
    assert await session.abort() == {"op": ble.OP_READ, "error_aborted_op": ble.OP_READ}
    print("PASS ble_sync protocol 3: 15-byte LIST_END (13 rejected), DIAG, ABORTED, BYE goldens, GET_DIAG and ABORT")


async def run_discovery():
    """Connect discovery accepts ADV service data without the SCAN_RSP UUIDs."""
    candidate = SimpleNamespace(name=None, address="test-device")
    unrelated = SimpleNamespace(service_uuids=[], service_data={"other": b"x"},
                                local_name="OS-6b40")
    adv_only = SimpleNamespace(service_uuids=[],
                               service_data={ble.SERVICE.upper(): b"\x01\x04"},
                               local_name="OS-6b40")
    legacy = SimpleNamespace(service_uuids=[ble.SERVICE.upper()],
                             service_data={}, local_name=None)
    assert not ble.advertises_sync_service(unrelated)
    assert ble.advertises_sync_service(adv_only)
    assert ble.advertises_sync_service(legacy)

    class Scanner:
        @staticmethod
        async def find_device_by_filter(predicate, timeout):
            assert timeout == 5
            assert not predicate(candidate, unrelated)
            assert not predicate(SimpleNamespace(name="OS-other"),
                                 SimpleNamespace(service_uuids=[ble.SERVICE],
                                                 service_data={}, local_name="OS-other"))
            assert predicate(SimpleNamespace(name="OS-6b40"), legacy)
            return candidate if predicate(candidate, adv_only) else None

    original = ble.BleakScanner
    ble.BleakScanner = Scanner
    try:
        assert await ble.find(SimpleNamespace(name="OS-6b40", timeout=5)) is candidate
        assert await ble.find(SimpleNamespace(address="known-device")) == "known-device"
    finally:
        ble.BleakScanner = original
    print("PASS ble_sync discovery: ADV-only service data, scan-response UUIDs and name matching")


async def run_read_deadlines():
    """The pairing read can outlast one backend timeout, but never its deadline."""
    client = FakeClient()
    client.connect = AsyncMock()
    args = SimpleNamespace(address="known-device", timeout=90)
    with patch.object(ble, "BleakClient", return_value=client) as constructor:
        connected, session = await ble.connect(args)
    constructor.assert_called_once_with("known-device", timeout=90)
    assert connected is client and session.read_timeout == 90
    assert (await session.info())["proto"] == 3
    assert (await session.status())["qf"] == 7

    # Simulate the CoreBluetooth delegate's timeout while pairing, followed by
    # success once the user has answered. No backend-specific kwargs are needed.
    read = AsyncMock(side_effect=[TimeoutError(), bytearray(INFO)])
    session = ble.Session(SimpleNamespace(read_gatt_char=read), read_timeout=0.4)
    assert (await session.info())["proto"] == 3
    assert read.await_count == 2
    assert all(call.args == (ble.INFO,) and not call.kwargs for call in read.await_args_list)

    # INFO, STATUS and the initial LIVE read all cancel a stalled backend at
    # the session deadline, rather than waiting for a backend's own timeout.
    for uuid in (ble.INFO, ble.STATUS, ble.LIVE):
        cancelled = asyncio.Event()

        async def stalled(_uuid):
            try:
                await asyncio.Future()
            finally:
                cancelled.set()

        session = ble.Session(SimpleNamespace(read_gatt_char=stalled), read_timeout=0.02)
        started = asyncio.get_running_loop().time()
        try:
            if uuid == ble.INFO:
                await session.info()
            elif uuid == ble.STATUS:
                await session.status()
            else:
                await session.read_char(uuid)
        except ble.ProtocolError as error:
            assert uuid in str(error) and "0.02s" in str(error), error
        else:
            raise AssertionError("stalled characteristic read must fail")
        assert cancelled.is_set()
        assert asyncio.get_running_loop().time() - started < 0.5

    # Repeated backend timeouts cannot reset the outer deadline or spin freely.
    read = AsyncMock(side_effect=TimeoutError)
    session = ble.Session(SimpleNamespace(read_gatt_char=read), read_timeout=0.15)
    started = asyncio.get_running_loop().time()
    try:
        await session.info()
    except ble.ProtocolError:
        pass
    else:
        raise AssertionError("backend timeouts must exhaust the fixed deadline")
    assert 1 <= read.await_count <= 2
    assert asyncio.get_running_loop().time() - started < 0.5

    # ATT/connection failures and explicit caller cancellation must not retry.
    for failure in (RuntimeError("ATT read refused"), asyncio.CancelledError()):
        read = AsyncMock(side_effect=failure)
        session = ble.Session(SimpleNamespace(read_gatt_char=read), read_timeout=0.4)
        try:
            await session.status()
        except type(failure) as error:
            assert error is failure
        else:
            raise AssertionError("non-timeout failure must propagate")
        assert read.await_count == 1

    # The LIVE command must use Session too, not bypass the configured deadline.
    client.is_connected = True
    client.disconnect = AsyncMock()
    live_session = SimpleNamespace(read_char=AsyncMock(return_value=bytearray(b'{"buf":1}')))
    with patch.object(ble, "connect", AsyncMock(return_value=(client, live_session))):
        await ble.cmd_live(SimpleNamespace(seconds=0))
    live_session.read_char.assert_awaited_once_with(ble.LIVE)
    client.disconnect.assert_awaited_once()
    print("PASS ble_sync read deadlines: configured pairing retries, INFO/STATUS/LIVE bounds, cancellation and errors")


async def run_lan():
    """A scripted TCP device: handshake, HELLO, framed requests, pushes between CHUNKs."""
    fake = FakeClient(chunk=200)
    pushed = []

    async def serve(reader, writer):
        head = await reader.readexactly(36)
        if head != b"OSS1" + TOKEN:
            writer.write(struct.pack("<H", 3) + bytes([ble.F_ERROR, 0, 14]))
            await writer.drain()
            writer.close()
            return
        hello = bytes([ble.F_HELLO, 3]) + struct.pack("<H", 1024) + INFO
        writer.write(struct.pack("<H", len(hello)) + hello)
        emitted = []
        fake.callback = lambda _c, data: emitted.append(bytes(data))
        while True:
            try:
                (length,) = struct.unpack("<H", await reader.readexactly(2))
                request = await reader.readexactly(length)
            except asyncio.IncompleteReadError:
                return
            emitted.clear()
            await fake.write_gatt_char(None, request)
            for index, frame in enumerate(emitted):
                writer.write(struct.pack("<H", len(frame)) + frame)
                if index == 0 and request[0] == ble.OP_READ:
                    live = bytes([ble.F_LIVE]) + b'{"seq":1}'
                    writer.write(struct.pack("<H", len(live)) + live)  # push mid-transfer
            await writer.drain()

    server = await asyncio.start_server(serve, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    link = ble.LanLink("127.0.0.1", TOKEN, port)
    await link.connect()
    assert link.payload_max == 1024 and link.mtu_size - 3 == 1024
    await link.start_notify(ble.LIVE, lambda _c, data: pushed.append(bytes(data)))
    session = ble.Session(link)
    await session.start()
    assert (await session.info())["proto"] == 3
    assert (await session.status())["qf"] == 7
    listed, _ = await session.list_files()
    payload, transfer = await session.fetch(NAME, 1000)
    assert payload == FILE and transfer["windows"] == 1, transfer
    assert pushed == [b'{"seq":1}'], pushed
    assert await session.read_char(ble.LIVE) == bytearray(b'{"seq":1}')
    assert (await session.get_diag())["counts"][1] == 5
    assert await session.abort() == {"op": 0, "error_aborted_op": None}
    await link.disconnect()
    bad = ble.LanLink("127.0.0.1", bytes(32), port)
    try:
        await bad.connect()
    except ble.ProtocolError as error:
        assert "code=14" in str(error), error
    else:
        raise AssertionError("wrong token must be refused")
    server.close()
    await server.wait_closed()
    print("PASS ble_sync LAN link: handshake, HELLO, framed fetch with LIVE push interleaved, auth refusal")


async def run_lan_snapshot_deadlines():
    """A fresh authenticated socket may receive its first STATUS after 2 s."""
    requests = []

    async def serve(reader, writer):
        async def emit(frame):
            writer.write(struct.pack("<H", len(frame)) + frame)
            await writer.drain()

        try:
            assert await reader.readexactly(36) == b"OSS1" + TOKEN
            await emit(bytes([ble.F_HELLO, 3]) + struct.pack("<H", 1024) + INFO)
            while True:
                (length,) = struct.unpack("<H", await reader.readexactly(2))
                request = await reader.readexactly(length)
                assert request == bytes([ble.OP_STATUS]), request
                requests.append(request)
                if len(requests) == 1:
                    await emit(bytes([ble.F_STATUS]) + b"{}")
                    await asyncio.sleep(2.15)
                    await emit(bytes([ble.F_STATUS]) + STATUS)
                elif len(requests) == 2:
                    await emit(bytes([ble.F_STATUS]) + STATUS.replace(b'"qf":7', b'"qf":8'))
                # Later requests deliberately receive no STATUS or LIVE.
        except asyncio.IncompleteReadError:
            pass
        finally:
            writer.close()
            await writer.wait_closed()

    server = await asyncio.start_server(serve, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    link = ble.LanLink("127.0.0.1", TOKEN, port, timeout=3)
    try:
        await link.connect()
        session = ble.Session(link, read_timeout=3)
        await session.start()
        started = asyncio.get_running_loop().time()
        assert (await session.info())["proto"] == 3
        assert asyncio.get_running_loop().time() - started < 0.5
        started = asyncio.get_running_loop().time()
        assert (await session.status())["qf"] == 7
        assert asyncio.get_running_loop().time() - started >= 2
        assert (await session.status())["qf"] == 8  # fresh, not the cached 7
        assert len(requests) == 2

        session.read_timeout = 0.02
        for uuid in (ble.STATUS, ble.LIVE):
            try:
                await session.read_char(uuid)
            except ble.ProtocolError as error:
                assert uuid in str(error) and "0.02s" in str(error), error
            else:
                raise AssertionError("missing LAN snapshot must fail at the session deadline")
        # Direct LanLink callers are also bounded by the link timeout.
        link.timeout = 0.02
        try:
            await link.read_gatt_char(ble.LIVE)
        except TimeoutError:
            pass
        else:
            raise AssertionError("direct LAN read must not wait indefinitely")
    finally:
        await link.disconnect()
        server.close()
        await server.wait_closed()
    print("PASS ble_sync LAN snapshots: fresh OP_STATUS, >2 s response, empty push rejection and deadline cancellation")


async def run_lan_bye():
    """BYE on the LAN read path raises the typed close, and later reads fail at once."""
    async def serve(reader, writer):
        try:
            assert await reader.readexactly(36) == b"OSS1" + TOKEN
            hello = bytes([ble.F_HELLO, 3]) + struct.pack("<H", 1024) + INFO
            writer.write(struct.pack("<H", len(hello)) + hello)
            await writer.drain()
            (length,) = struct.unpack("<H", await reader.readexactly(2))
            assert await reader.readexactly(length) == bytes([ble.OP_GET_DIAG])
            wire = struct.pack("<H", len(GOLDEN_BYE)) + GOLDEN_BYE
            assert wire[:2] == bytes.fromhex("0e00") and len(wire) == 16
            writer.write(wire)
            await writer.drain()
            await asyncio.sleep(0.05)
        finally:
            writer.close()
            await writer.wait_closed()

    server = await asyncio.start_server(serve, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    link = ble.LanLink("127.0.0.1", TOKEN, port, timeout=3)
    try:
        await link.connect()
        session = ble.Session(link)
        await session.start()
        try:
            await session.get_diag()
        except ble.LinkClosedByDevice as error:
            assert error.reason == "idle-timeout" and error.generation == 0x01020304, error
            assert error.err == -11 and error.queued_frames == 3 and error.uptime_s == 3600, error
            assert isinstance(error, ble.ProtocolError) and "reason=idle-timeout" in str(error)
            first = error
        else:
            raise AssertionError("BYE must raise LinkClosedByDevice")
        assert not link.is_connected
        started = asyncio.get_running_loop().time()
        for later in (session.frame(timeout=5), session.list_files()):
            try:
                await later
            except ble.LinkClosedByDevice as error:
                assert error is first
            else:
                raise AssertionError("reads after BYE must raise the same close")
        assert asyncio.get_running_loop().time() - started < 0.5
    finally:
        await link.disconnect()
        server.close()
        await server.wait_closed()

    # REBOOT over LAN waits for BYE reboot instead of hanging up first.
    bye_received = asyncio.Event()

    async def rebooting(reader, writer):
        try:
            await reader.readexactly(36)
            hello = bytes([ble.F_HELLO, 2]) + struct.pack("<H", 1024) + INFO
            writer.write(struct.pack("<H", len(hello)) + hello)
            await writer.drain()
            (length,) = struct.unpack("<H", await reader.readexactly(2))
            assert await reader.readexactly(length) == bytes([ble.OP_REBOOT])
            for frame in (bytes([ble.F_REBOOTING]) + struct.pack("<H", 500),
                          bytes([ble.F_BYE, ble.DISCONNECT_REASONS.index("reboot")]) + GOLDEN_BYE[2:]):
                await asyncio.sleep(0.05)
                writer.write(struct.pack("<H", len(frame)) + frame)
                await writer.drain()
            # The client is still connected when BYE is written.
            if not reader.at_eof():
                bye_received.set()
        finally:
            writer.close()
            await writer.wait_closed()

    server = await asyncio.start_server(rebooting, "127.0.0.1", 0)
    link = ble.LanLink("127.0.0.1", TOKEN, server.sockets[0].getsockname()[1], timeout=3)
    try:
        await link.connect()
        session = ble.Session(link)
        await session.start()
        assert await session.reboot() == {"delay_ms": 500, "bye": "reboot"}
        assert bye_received.is_set()
    finally:
        await link.disconnect()
        server.close()
        await server.wait_closed()

    # EOF without BYE is reason unknown and also fails at once.
    async def drop(reader, writer):
        await reader.readexactly(36)
        hello = bytes([ble.F_HELLO, 3]) + struct.pack("<H", 1024) + INFO
        writer.write(struct.pack("<H", len(hello)) + hello)
        await writer.drain()
        writer.close()

    server = await asyncio.start_server(drop, "127.0.0.1", 0)
    link = ble.LanLink("127.0.0.1", TOKEN, server.sockets[0].getsockname()[1], timeout=3)
    try:
        await link.connect()
        session = ble.Session(link)
        await session.start()
        started = asyncio.get_running_loop().time()
        try:
            await session.frame(timeout=5)
        except ble.LinkClosedByDevice:
            raise AssertionError("EOF without BYE is not a typed close") from None
        except ble.ProtocolError as error:
            assert "without BYE" in str(error) and "unknown" in str(error), error
        else:
            raise AssertionError("EOF must raise")
        assert asyncio.get_running_loop().time() - started < 0.5
    finally:
        await link.disconnect()
        server.close()
        await server.wait_closed()
    print("PASS ble_sync LAN BYE: typed close with reason, no hang after BYE, reboot waits for BYE, EOF without BYE is unknown")


# OTA_STATE golden from docs/shared/ble-sync-protocol.md, section LAN OTA.
GOLDEN_OTA_STATE = bytes.fromhex("50" "01" "04030201" "0d0c0b0a" "00006000" "fb01")


def ota_image(size=1300, project=b"opensensor_cores3", version=b"v1.2.0"):
    image = bytearray(size)
    image[0] = 0xE9
    struct.pack_into("<I", image, 32, 0xABCD5432)
    image[48:48 + len(version)] = version
    image[80:80 + len(project)] = project
    for i in range(112, size):
        image[i] = i % 251
    return bytes(image)


class OtaFake:
    """Scripted OTA device. Keeps next and size like opensensor::ota::Transfer."""

    def __init__(self, max_chunk=507, reject_at=None, skew=False, end_error=None):
        self.callback = None
        self.max_chunk, self.reject_at, self.skew, self.end_error = max_chunk, reject_at, skew, end_error
        self.phase, self.next, self.size, self.digest = 0, 0, 0, b""
        self.received = bytearray()
        self.requests = []

    async def start_notify(self, _uuid, callback):
        self.callback = callback

    def state(self, nxt=None):
        return struct.pack("<BBIIIH", ble.F_OTA_STATE, self.phase,
                           self.next if nxt is None else nxt, self.size, 0x600000, self.max_chunk)

    def error(self, op, code, detail):
        self.phase, self.next, self.size = 0, 0, 0
        return bytes([ble.F_ERROR, op, code]) + detail

    async def write_gatt_char(self, _uuid, data, response=True):
        data = bytes(data)
        op = data[0]
        self.requests.append(op)
        if op == ble.OP_OTA_BEGIN:
            (self.size,) = struct.unpack_from("<I", data, 1)
            self.digest, self.phase, self.next = data[5:37], 1, 0
            self.received.clear()
            reply = self.state()
        elif op == ble.OP_OTA_WRITE:
            (offset,) = struct.unpack_from("<I", data, 1)
            chunk = data[5:]
            assert len(data) <= 512 and len(chunk) <= self.max_chunk
            if offset != self.next:
                reply = self.error(op, 6, b"offset")
            elif self.reject_at is not None and offset >= self.reject_at:
                reply = self.error(op, 18, b"project")
            else:
                self.received += chunk
                self.next += len(chunk)
                reply = self.state(self.next + 1 if self.skew else None)
        elif op == ble.OP_OTA_END:
            if self.end_error:
                reply = self.error(op, 18, self.end_error)
            elif self.next == self.size and hashlib.sha256(self.received).digest() == self.digest:
                self.phase = 2
                reply = self.state()
            else:
                reply = self.error(op, 18, b"sha256")
        elif op == ble.OP_OTA_CANCEL:
            self.phase, self.next, self.size = 0, 0, 0
            reply = self.state()
        else:
            raise AssertionError(f"unexpected op 0x{op:02x}")
        self.callback(None, bytearray(reply))


async def run_ota():
    assert ble.decode_ota_state(GOLDEN_OTA_STATE) == {
        "phase": "receiving", "next": 0x01020304, "size": 0x0A0B0C0D,
        "slot_bytes": 0x600000, "max_chunk": 507}
    expect_protocol_error(lambda: ble.decode_ota_state(GOLDEN_OTA_STATE[:-1]), "bad OTA_STATE")
    assert ble.ERRORS[18] == "image-rejected"
    image = ota_image()
    assert ble.check_ota_image(image) == "opensensor_cores3"
    expect_protocol_error(lambda: ble.check_ota_image(image[:111]), "not an ESP-IDF app image")
    expect_protocol_error(lambda: ble.check_ota_image(b"\x00" + image[1:]), "not an ESP-IDF app image")
    broken = bytearray(image)
    broken[32] ^= 1
    expect_protocol_error(lambda: ble.check_ota_image(bytes(broken)), "app description missing")

    # Happy path. BEGIN carries size and SHA-256, chunks are contiguous and
    # at most max_chunk, END is the last request and nothing reboots.
    fake = OtaFake(max_chunk=300)
    session = ble.Session(fake)
    await session.start()
    seen = []
    result = await session.ota_push(image, lambda done, total: seen.append(done))
    assert result["phase"] == "ready" and result["size"] == len(image)
    assert result["sha256"] == hashlib.sha256(image).hexdigest()
    assert result["project"] == "opensensor_cores3" and result["version"] == "v1.2.0"
    assert ble.ota_image_version(ota_image(version=b"v1.2.0-3-gabc1234-dirty")) == "v1.2.0-3-gabc1234-dirty"
    assert bytes(fake.received) == image
    assert fake.requests == [ble.OP_OTA_BEGIN] + [ble.OP_OTA_WRITE] * 5 + [ble.OP_OTA_END]
    assert seen == [300, 600, 900, 1200, 1300]
    assert ble.OP_REBOOT not in fake.requests

    # A device ERROR has already aborted the upload, so no CANCEL follows.
    fake = OtaFake(reject_at=0)
    session = ble.Session(fake)
    await session.start()
    try:
        await session.ota_push(image)
    except ble.ProtocolError as error:
        assert "code=18 (image-rejected)" in str(error), error
    else:
        raise AssertionError("rejected image must fail")
    assert fake.requests == [ble.OP_OTA_BEGIN, ble.OP_OTA_WRITE]

    # A device that reports the wrong offset is cancelled, never trusted.
    fake = OtaFake(skew=True)
    session = ble.Session(fake)
    await session.start()
    try:
        await session.ota_push(image)
    except ble.ProtocolError as error:
        assert "expected 507" in str(error), error
    else:
        raise AssertionError("skewed state must fail")
    assert fake.requests[-1] == ble.OP_OTA_CANCEL and fake.phase == 0

    fake = OtaFake(end_error=b"digest")
    session = ble.Session(fake)
    await session.start()
    try:
        await session.ota_push(image)
    except ble.ProtocolError as error:
        assert "detail='digest'" in str(error), error
    else:
        raise AssertionError("digest mismatch must fail")
    assert fake.requests[-1] == ble.OP_OTA_END

    fake = OtaFake()
    session = ble.Session(fake)
    await session.start()
    assert (await session.ota_cancel())["phase"] == "idle"
    try:
        ble.lan_only(SimpleNamespace(lan=None), "ota")
    except SystemExit as error:
        assert "LAN only" in str(error)
    else:
        raise AssertionError("ota must refuse BLE")
    print("PASS ble_sync OTA: STATE golden, local image checks, contiguous chunks, no auto reboot, "
          "device errors end the push, skew is cancelled")


if __name__ == "__main__":
    asyncio.run(run())
