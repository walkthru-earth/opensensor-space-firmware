"""Host tests for tools/opensensor_client against a fake board on real TCP.

The fake takes every opcode, frame type and error code from the firmware
headers, never from the client, so the two cannot drift together. The last
step breaks the client one line at a time and needs the cases to notice.
Run with `pixi run client-test`.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import binascii
import contextlib
import dataclasses
import functools
import hashlib
import io
import json
import logging
import os
from pathlib import Path
import re
import runpy
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback
import zlib

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "tools/opensensor_client"
sys.path.insert(0, os.environ.get("OS_CLIENT_ROOT", str(ROOT / "tools")))

import opensensor_client as osc  # noqa: E402
from opensensor_client import client, discovery, wire  # noqa: E402

HEADER = (ROOT / "firmware/common/connectivity/src/ble_sync.h").read_text()


def header_numbers(prefix: str, text: str = HEADER) -> dict[str, int]:
    return {name: int(value, 0) for name, value in re.findall(rf"\b{prefix}(\w+) = (0x[0-9a-f]+|\d+)", text)}


OP, FRAME, ERR = header_numbers("kOp"), header_numbers("kFrame"), header_numbers("kErr")
REASON = header_numbers("", (ROOT / "firmware/common/connectivity/src/disconnect.h").read_text()
                        .split("enum class DisconnectReason", 1)[1].split("};", 1)[0])

TOKEN = bytes(range(100, 132))
THING = "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0"
STEM = f"thing={THING}/year=2026/month=12/day=22/data_1300"
PARQUET = b"PAR1" + bytes(i * 31 & 0xFF for i in range(40_000)) + b"PAR1"
# A file with no Item beside it.
BARE = f"thing={THING}/year=2026/month=12/day=22/data_1245_02.parquet"
PM25 = "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/"
CO2 = "http://vocab.nerc.ac.uk/standard_name/mole_fraction_of_carbon_dioxide_in_air/"
TEMPLATES = {path.parent.name: path.read_bytes()
             for path in (ROOT / "docs/shared/templates").glob("*/*.json")}


def item(data: bytes, **asset) -> bytes:
    return json.dumps({"type": "Feature", "assets": {"data": {
        "file:checksum": "1220" + hashlib.sha256(data).hexdigest(), **asset}}}).encode()


class FakeBoard:
    """Speaks the LAN transport of the contract. Attributes plant one fault each."""

    def __init__(self, board="m5stack-cores3", **faults) -> None:
        self.template = TEMPLATES[board]
        self.proto = 3
        self.info = {"proto": 3, "fw": "test", "thing": THING, "desc": hashlib.sha256(self.template).hexdigest()[:16],
                     "max_read": 16384, "a_newer_field": {"x": 1}}
        self.live = {"seq": 7, "pms": 4, "pm25": 12, "rh": None, "a_newer_key": 5}
        self.status = {"up_s": 90, "buf": 0, "utc_ms": None, "a_newer_key": [1]}
        self.files = {f"{STEM}.parquet": PARQUET, f"{STEM}.json": item(PARQUET), BARE: PARQUET[:4] + b"x" * 9 + b"PAR1"}
        self.refuse = None          # (error code, detail, reason) instead of HELLO
        self.answers = {}           # op -> frames sent instead of the real answer
        self.chunk = 1017
        self.short = 0              # every READ window ends this many bytes early
        self.drop_after = None      # hang up once this many file bytes were sent
        self.crc_xor = 0
        self.declare = None
        self.read_status = 0
        self.after_hello = b""
        self.silent = set()         # ops that get no answer
        self.trickle = None
        self.template_swap = []
        self.requests, self.ends = [], []
        self.sessions = 0
        self.__dict__.update(faults)

    async def __aenter__(self):
        self.server = await asyncio.start_server(self.serve, "127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]
        return self

    async def __aexit__(self, *_):
        self.server.close()

    def client(self, token=TOKEN, **options) -> osc.Board:
        return osc.Board("127.0.0.1", token, port=self.port, **{"timeout": 2, **options})

    @staticmethod
    def pack(kind: str, body: bytes = b"") -> bytes:
        frame = bytes([FRAME[kind]]) + body
        assert len(frame) <= 1024, "the fake broke the contract"
        return struct.pack("<H", len(frame)) + frame

    def push(self, kind: str) -> bytes:
        document = self.live if kind == "Live" else self.status
        return self.pack(kind, document if isinstance(document, bytes) else json.dumps(document).encode())

    async def serve(self, reader, writer):
        try:
            await self.session(reader, writer)
        except asyncio.IncompleteReadError:
            # A clean close still reads what the board had queued.
            with contextlib.suppress(OSError):
                for _ in range(3):
                    writer.write(self.push("Live"))
                    await writer.drain()
                    await asyncio.sleep(0.01)
                self.ends.append("closed")
        except OSError:
            self.ends.append("reset")
        finally:
            writer.close()

    async def session(self, reader, writer):
        head = await reader.readexactly(36)
        refuse = self.refuse
        if refuse is None and head != b"OSS1" + TOKEN:
            refuse = (ERR["Auth"], b"token", REASON["AuthFailed"])
        if refuse:
            code, detail, reason = refuse
            bye = self.pack("Bye", struct.pack("<BIhHI", reason, 0, 0, 0, 9))
            writer.write((self.pack("Error", bytes([0, code]) + detail) if code else b"") + bye)
            await writer.drain()
            return
        self.sessions += 1
        writer.write(self.pack("Hello", struct.pack("<BH", self.proto, 1024) + json.dumps(self.info).encode()))
        writer.write(self.push("Status") + self.push("Live") + self.after_hello)
        self.opened = None
        while True:
            (length,) = struct.unpack("<H", await reader.readexactly(2))
            assert 1 <= length <= 512
            request = await reader.readexactly(length)
            self.requests.append(request)
            op = request[0]
            if op in self.silent:
                continue
            answer = self.answers.get(op)
            for part in answer if answer is not None else self.answer(op, request[1:]):
                if part is None:
                    writer.close()
                    return
                writer.write(part)
                if self.trickle:
                    await asyncio.sleep(self.trickle)
            await writer.drain()

    def error(self, op: int, name: str, detail: bytes = b""):
        return self.pack("Error", bytes([op, ERR[name]]) + detail)

    def answer(self, op: int, body: bytes):
        if op == OP["Status"]:
            if isinstance(self.status, dict):
                self.status["up_s"] += 1
            yield self.push("Status")
        elif op == OP["List"]:
            for name, data in self.files.items():
                yield self.pack("File", struct.pack("<I", len(data)) + name.encode())
                yield self.push("Live")
            yield self.pack("ListEnd", struct.pack("<IHII", len(self.files), 1, 1000, 10))
        elif op == OP["Open"]:
            data = self.files.get(body.decode())
            if data is None:
                yield self.error(op, "NotFinalized", body[:64])
                return
            self.opened = data
            self.handle = len(self.requests)
            size = len(data) if self.declare is None else self.declare
            yield self.pack("Opened", struct.pack("<HII", self.handle, size, zlib.crc32(data) ^ self.crc_xor) + body)
        elif op == OP["Read"]:
            handle, offset, length = struct.unpack("<HII", body)
            assert self.opened is not None and handle == self.handle and length <= 16384
            end = min(offset + length, len(self.opened))
            if end - offset > self.short:
                end -= self.short
            while offset < end:
                part = self.opened[offset:min(offset + self.chunk, end)]
                if self.drop_after is not None and offset + len(part) > self.drop_after:
                    self.drop_after = None
                    yield None
                yield self.pack("Chunk", struct.pack("<HI", handle, offset) + part)
                yield self.push("Status")
                offset += len(part)
            yield self.pack("ReadEnd", struct.pack("<HIB", handle, offset, self.read_status))
        elif op == OP["Close"]:
            self.opened = None
            yield self.pack("Closed", body)
        elif op == OP["GetDescriptor"]:
            offset, length = struct.unpack("<IH", body)
            if offset and self.template_swap:
                self.template = self.template_swap.pop(0)
            yield self.pack("DescriptorChunk", struct.pack("<II", len(self.template), offset)
                            + self.template[offset:offset + min(length, 1015)])
        else:
            raise AssertionError(f"op 0x{op:02x} is not a read")


@contextlib.contextmanager
def raises(kind, needle=""):
    try:
        yield
    except kind as error:
        text = "".join(traceback.format_exception(error)) + repr(error)
        assert needle in str(error), f"{needle!r} not in {error!r}"
        assert TOKEN.hex() not in text and repr(TOKEN)[2:-1] not in text, "an error shows the token"
        return
    raise AssertionError(f"{kind.__name__} {needle!r} was not raised")


@contextlib.contextmanager
def limits(**values):
    saved = {name: getattr(client, name) for name in values}
    try:
        for name, value in values.items():
            setattr(client, name, value)
        yield
    finally:
        for name, value in saved.items():
            setattr(client, name, value)


async def first_status(board) -> None:
    """Wait for the STATUS and LIVE that a board pushes right after HELLO."""
    async with asyncio.timeout(2):
        while not (board._status[0] and board._live[0]) and board.connected:
            await asyncio.sleep(0.005)


CASES = []


def case(function):
    CASES.append(function)
    return function


@case
async def numbers_match_the_firmware():
    def camel(name):
        return "".join(part.capitalize() for part in name.split("_"))

    ops = {camel(name[3:]): value for name, value in vars(wire).items() if name.startswith("OP_")}
    frames = {camel(name[2:]): value for name, value in vars(wire).items() if re.fullmatch(r"F_\w+", name)}
    assert len(ops) == 6 and len(frames) == 12
    assert ops == {name: OP[name] for name in ops}, ops
    assert frames == {name: FRAME[name] for name in frames}, frames
    assert set(wire.ERRORS) == set(ERR.values())
    assert (wire.ERR_NOT_FINALIZED, wire.ERR_BUSY, wire.ERR_AUTH) == (ERR["NotFinalized"], ERR["Busy"], ERR["Auth"])
    names = [re.sub(r"(?<!^)(?=[A-Z])", "-", name).lower() for name in REASON]
    assert names == wire.DISCONNECT_REASONS and list(REASON.values()) == list(range(len(names)))
    codec = (ROOT / "firmware/common/src/sync_codec.h").read_text()
    config = (ROOT / "firmware/common/runtime/src/device_config.h").read_text()
    for text, value in ((f"kProtocolVersion = {wire.PROTOCOL_VERSION};", HEADER), (f"kMaxRead = {wire.MAX_READ};", HEADER),
                        (f"kMaxControlBytes = {wire.REQUEST_MAX};", HEADER), (f"kLanPort = {wire.LAN_PORT};", config),
                        (f"kMaxSidecarBytes = {wire.MAX_SIDECAR_BYTES};", codec),
                        (f"max_size = {wire.MAX_PARQUET_BYTES})", codec)):
        assert text in value, text
    writes = {OP[name] for name in OP} - client.READ_ONLY_OPS
    assert {OP["SetConfig"], OP["SetTime"], OP["Flush"], OP["Reboot"], OP["OtaBegin"], OP["GetConfig"]} <= writes


@case
async def reads_hello_status_live():
    async with FakeBoard() as fake, fake.client(TOKEN.hex().upper() + "\n") as board:
        assert board.info.thing == THING and board.info.proto == 3 and board.info.boot is None
        assert board.info.raw["a_newer_field"] == {"x": 1}
        assert osc.Status({"up_s": True}).uptime_s is None
        live = await board.live()
        assert live.values["pm25"] == 12 and live.values["a_newer_key"] == 5
        assert live.values["rh"] is None and "rh" in live.values and "co2" not in live.values
        first, second = await board.status(), await board.status()
        assert first.uptime_s == 91 and second.uptime_s == 92, (first, second)
        assert second.utc_ms is None and "utc_ms" in second.raw
        assert second.rows_dropped is None and "drop" not in second.raw and second.buffered_rows == 0
        assert TOKEN.hex() not in repr(board) + repr(vars(board)) + repr(board.info)
        assert repr(TOKEN)[2:-1] not in repr(vars(board))


@case
async def finds_pm25_on_every_board_by_property():
    samples = {"m5stack-cores3": ({"pms": 4, "pm25": 12}, [("pmsa003", 12, "ok")]),
               "elecrow-crowpanel-epaper-42": ({"sen": 4, "m25": 3.5}, [("sen63c", 3.5, "ok")]),
               "waveshare-esp32-s3-epaper-397": ({"sen": 1, "m25": None}, [("sen63c", None, "null")]),
               "waveshare-esp32-s3-sim7670g": ({"pms": 4, "pm25": 0, "sen": 1, "m25": 9, "sps": 4, "s25": 1.5},
                                               [("pms5003t", 0, "ok"), ("sen63c", None, "invalid"), ("sps30", 1.5, "ok")])}
    assert set(samples) == set(TEMPLATES), "a new board needs a sample here"
    for name, (values, expected) in samples.items():
        async with FakeBoard(name, live=values) as fake:
            async with fake.client() as board:
                full = hashlib.sha256(fake.template).hexdigest()
                template = await board.template(sha256=full)
                assert template.data == fake.template and template.sha256 == full
                readings = template.readings((await board.live()).values, PM25)
                assert [(r.field.sensor, r.value, r.state) for r in readings] == expected, readings
                assert all(r.field.unit == "ug/m3" for r in readings)
            with tempfile.TemporaryDirectory() as folder:
                token_file = Path(folder) / "token.txt"
                token_file.write_text(TOKEN.hex() + "\n")
                output = io.StringIO()
                example = runpy.run_path(str(ROOT / "tools/examples/read_pm25.py"))
                example["main"].__globals__["Board"] = lambda _host, token: fake.client(token)
                with contextlib.redirect_stdout(output):
                    await example["main"]("host", str(token_file))
                assert output.getvalue().count("PM2.5 from") == len(expected)
                assert ("no value" in output.getvalue()) == any(value is None for _, value, _ in expected)
                assert TOKEN.hex() not in output.getvalue()


@case
async def applies_every_value_rule():
    def template(rule=None, limits=None, live_keys=None):
        column = {"name": "a", "opensensor:property": "p"}
        if rule is not None:
            column["opensensor:valid_when"] = rule
        if limits is not None:
            column["opensensor:plausible_range"] = limits
        return osc.Template(json.dumps({"item_assets": {"data": {"table:columns": [column, {"name": "s"}, {"name": "f"}]}},
                                        "firmware": {"live_keys": live_keys or {"a": "A", "s": "S"}}}).encode())

    status = {"column": "s", "equals": 4}
    for built, live, expected in (
            (template(), {"A": 0}, (0, "ok")), (template(), {}, (None, "absent")), (template(), {"A": None}, (None, "null")),
            (template(), {"A": "7"}, (None, "invalid")), (template(), {"A": True}, (None, "invalid")),
            (template(), {"A": 10 ** 400}, (None, "invalid")), (template(), {"A": -(10 ** 400)}, (None, "invalid")),
            (template(), json.loads('{"A": 1e999}'), (None, "invalid")), (template(limits=[0, 10 ** 400]), {"A": 1}, (None, "unknown")),
            (template({"column": "s", "equals": None}), {"A": 1, "S": None}, (None, "invalid")),
            (template(status), {"A": 1, "S": 4}, (1, "ok")), (template(status), {"A": 1, "S": 3}, (None, "invalid")),
            (template(status), {"A": 1, "S": None}, (None, "invalid")), (template(status), {"A": 1}, (None, "unknown")),
            (template({"column": "f", "equals": 4}), {"A": 1}, (None, "unknown")),
            (template({"column": "a", "finite": True}), {"A": 1}, (1, "ok")),
            (template({"column": "a", "above": 3}), {"A": 1}, (None, "unknown")),
            (template(limits=[0, 10]), {"A": 10}, (10, "ok")), (template(limits=[0, 10]), {"A": 11}, (None, "range")),
            (template(limits=[0, 10]), {"A": -1}, (None, "range")), (template(limits=[0]), {"A": 1}, (None, "unknown"))):
        (reading,) = built.readings(live, "p")
        assert (reading.value, reading.state) == expected, (live, reading)
    assert template(live_keys={"s": "S"}).readings({"A": 1}, "p") == ()
    assert template(live_keys={"a": ["A"]}).readings({"A": 1}, "p") == ()
    for bad in (b'{"item_assets":{"data":{"table:columns":[{"name":[1]}]}},"firmware":{"live_keys":{}}}', b"[]", b"{}", b"\xff", b'{"a":NaN}', b'{"item_assets":{"data":{"table:columns":[1]}},"firmware":{"live_keys":{}}}'):
        with raises(osc.IntegrityError):
            osc.Template(bad)


@case
async def checks_the_template():
    for change in ({"desc": "0" * 16}, {"desc": None}, {"desc": ""}):
        async with FakeBoard() as fake:
            fake.info.update(change)
            async with fake.client() as board:
                with raises(osc.IntegrityError, "prefix"):
                    await board.template()
                assert board.connected
    other = TEMPLATES["elecrow-crowpanel-epaper-42"]
    async with FakeBoard() as fake, fake.client() as board:
        with raises(osc.IntegrityError, "not the expected"):
            await board.template(sha256="0" * 64)
        original = fake.template
        fake.info["desc"] = hashlib.sha256(other).hexdigest()[:16]
        fake.template_swap = [other]
        with raises(osc.IntegrityError, "prefix"):  # restarted once, then a whole other template
            await board.template()
        fake.template, fake.template_swap = original, [other, original, original]
        with raises(osc.IntegrityError, "twice"):
            fake.template_swap = [other, original]
            await board.template()
    for size, offset, data in ((client.MAX_TEMPLATE_BYTES + 1, 0, b"x"), (100, 5, b"x"), (3, 0, b"xxxx")):
        async with FakeBoard() as fake, fake.client() as board:
            fake.answers[OP["GetDescriptor"]] = [fake.pack("DescriptorChunk", struct.pack("<II", size, offset) + data)]
            with raises(osc.BadFrameError, "template chunk"):
                await board.template()
            assert len(fake.requests) == 1


@case
async def lists_and_fetches():
    async with FakeBoard() as fake, fake.client() as board:
        listing = await board.list()
        assert {f.name: f.size for f in listing.files} == {name: len(data) for name, data in fake.files.items()}
        assert (listing.partials, listing.sd_kib, listing.sd_used_kib) == (1, 1000, 10)
        saved = await board.fetch(listing.files[0])
        assert saved.data == PARQUET and saved.sha256 == hashlib.sha256(PARQUET).hexdigest() and saved.sha256_checked
        assert saved.crc32 == binascii.crc32(PARQUET) and fake.opened is None
        bare = await board.fetch(BARE)
        assert not bare.sha256_checked
        assert (await board.fetch(BARE, sha256=bare.sha256.upper())).sha256_checked
        assert (await board.fetch(f"{STEM}.json")).data == fake.files[f"{STEM}.json"]
        del fake.files[f"{STEM}.json"]
        assert not (await board.fetch(f"{STEM}.parquet")).sha256_checked
        both = await asyncio.gather(board.fetch(BARE), board.fetch(f"{STEM}.parquet"), board.status())
        assert both[1].data == PARQUET
        # Only a data_HHMM name of a 15 minute slot has an Item to ask for (0007).
        for tail in ("data_1310", "data_1359_02", "data_1300_01", "data_1300_0123456789abcdef0123456789abcdef_0-89-0"):
            name = STEM.removesuffix("data_1300") + tail
            fake.files |= {f"{name}.parquet": PARQUET, f"{name}.json": item(PARQUET)}
            assert not (await board.fetch(f"{name}.parquet")).sha256_checked, tail
        with raises(osc.DeviceError, "not-finalized"):
            await board.fetch("missing.parquet")
        for name in ("../x.parquet", "/x.parquet", "a//b.parquet", "a/./b.parquet", "A.parquet", "x.txt", "", "a\n.parquet"):
            with raises(ValueError):
                await board.fetch(name)
        with raises(ValueError):
            await board.fetch(BARE, sha256="12")
        assert board.connected and fake.sessions == 1
    assert {request[0] for request in fake.requests} <= client.READ_ONLY_OPS


@case
async def survives_short_reads():
    for chunk, short, window in ((1, 0, 700), (1017, 100, 16384), (333, 5000, 16384), (1017, 0, 10 ** 9), (1017, 0, None)):
        async with FakeBoard(chunk=chunk, short=short) as fake:
            fake.info["max_read"] = window
            fake.files = {BARE: PARQUET if window != 700 else PARQUET[:2000] + b"PAR1"}
            async with fake.client() as board:
                assert (await board.fetch(BARE)).data == fake.files[BARE]
    async with FakeBoard() as fake, fake.client() as board:
        handle = struct.pack("<HIB", 1, 0, 0)
        fake.answers[OP["Read"]] = [fake.pack("ReadEnd", handle)]
        with raises(osc.BadFrameError, "empty READ window"):
            async with asyncio.timeout(1):
                await board.fetch(BARE, sha256="0" * 64)


@case
async def refuses_damaged_files():
    wrong = item(b"other bytes")
    for faults, needle in (({"crc_xor": 1}, "CRC-32"), ({"files": {f"{STEM}.parquet": PARQUET, f"{STEM}.json": wrong}}, "SHA-256"),
                           ({"files": {f"{STEM}.parquet": b"PAR1" + b"x" * 40}}, "format"),
                           ({"files": {f"{STEM}.parquet": PARQUET, f"{STEM}.json": b"{not json}"}}, "JSON"),
                           ({"files": {f"{STEM}.parquet": PARQUET,
                                       f"{STEM}.json": item(PARQUET, **{"file:checksum": "1620" + hashlib.sha256(PARQUET).hexdigest()})}},
                            "states no SHA-256"),
                           ({"files": {f"{STEM}.parquet": PARQUET, f"{STEM}.json": b"{}"}}, "states no SHA-256"),
                           ({"files": {f"{STEM}.parquet": PARQUET,
                                       f"{STEM}.json": item(PARQUET, **{"file:checksum": "1114" + "0" * 40})}},
                            "states no SHA-256")):
        async with FakeBoard(**faults) as fake, fake.client() as board:
            partial = osc.Partial()
            with raises(osc.IntegrityError, needle):
                await board.fetch(f"{STEM}.parquet", partial=partial)
            assert not partial.data and board.connected and fake.opened is None
            assert (await board.status()).uptime_s
    async with FakeBoard() as fake, fake.client() as board:
        with raises(osc.IntegrityError, "SHA-256"):
            await board.fetch(BARE, sha256="0" * 64)
    for name, size in ((BARE, wire.MAX_PARQUET_BYTES + 1), (BARE, 0xFFFFFFFF), (BARE, 11), (f"{STEM}.json", wire.MAX_SIDECAR_BYTES + 1), (f"{STEM}.json", 1)):
        async with FakeBoard(declare=size) as fake, fake.client() as board:
            with raises(osc.IntegrityError, "declares"):
                await board.fetch(name, sha256="0" * 64)
            assert [r[0] for r in fake.requests] == [OP["Open"], OP["Close"]] and board.connected
    async with FakeBoard(read_status=ERR["OpenFailed"]) as fake, fake.client() as board:
        with raises(osc.DeviceError, "open-failed"):
            await board.fetch(BARE)
        assert fake.opened is None and board.connected


@case
async def resumes_after_a_lost_link():
    async with FakeBoard(drop_after=20_000) as fake:
        partial = osc.Partial()
        async with fake.client() as board:
            with raises(osc.ConnectionLostError):
                await board.fetch(f"{STEM}.parquet", partial=partial)
            assert not board.connected
            with raises(osc.ConnectionLostError):
                await board.status()
            kept = len(partial.data)
            assert 16_384 < kept <= 20_000
            await board.connect()  # the same object opens a new session
            fake.requests.clear()
            assert (await board.fetch(f"{STEM}.parquet", partial=partial)).data == PARQUET
            reads = [struct.unpack("<HII", r[1:]) for r in fake.requests if r[0] == OP["Read"]]
            assert reads[1][1] == kept, reads  # reads[0] is the Item
        # Other bytes under the same name start again from zero.
        fake.drop_after = 20_000
        partial = osc.Partial()
        async with fake.client() as board:
            with raises(osc.ConnectionLostError):
                await board.fetch(f"{STEM}.parquet", partial=partial)
        changed = b"PAR1!" + PARQUET[5:]
        fake.files = {f"{STEM}.parquet": changed}
        async with fake.client() as board:
            assert (await board.fetch(f"{STEM}.parquet", partial=partial)).data == changed


@case
async def keeps_the_token_secret():
    for bad in (b"short", "xyz", TOKEN.hex()[:-1], TOKEN + b"x", TOKEN.hex() + "00", None, 7):
        with raises(ValueError, "64 hex"):
            osc.Board("h", bad)
    async with FakeBoard() as fake:
        with raises(osc.AuthenticationError, "code=14"):
            await fake.client(bytes(32)).connect()
        echo = TOKEN.hex().encode()
        for refuse, kind in (((ERR["Auth"], echo, REASON["AuthFailed"]), osc.AuthenticationError),
                             ((ERR["Storage"], TOKEN, REASON["Reboot"]), osc.CannotConnectError),
                             ((0, b"", REASON["AuthFailed"]), osc.AuthenticationError),
                             ((0, b"", REASON["SessionsFull"]), osc.BusyError),
                             ((0, b"", REASON["LanDisabled"]), osc.LinkClosedByDevice)):
            fake.refuse = refuse
            with raises(kind):
                await fake.client().connect()
        port = fake.port
    with raises(osc.CannotConnectError, "cannot connect"):
        await osc.Board("127.0.0.1", TOKEN, port=port, timeout=2).connect()

    async def mute(_reader, writer):
        await asyncio.sleep(0.5)
        writer.close()
    async with await asyncio.start_server(mute, "127.0.0.1", 0) as server:
        with raises(osc.CannotConnectError, "within 0.1 s"):
            await osc.Board("127.0.0.1", TOKEN, port=server.sockets[0].getsockname()[1], timeout=0.1).connect()


@case
async def removes_the_token_from_board_text():
    """A board that repeats the token in every text it can send, in every form."""
    hexed, encoded = TOKEN.hex(), base64.b64encode(TOKEN).decode()

    def clean(value) -> None:
        text = str(value) + repr(value)
        for form in (hexed, hexed.upper(), encoded, repr(TOKEN)[2:-1], hexed[:12], hexed[20:32], encoded[4:16]):
            assert form not in text, f"{form!r} in {text!r}"

    for echo in (hexed, hexed.upper(), "x" * 40 + hexed, hexed[20:40] + "!", encoded, TOKEN.decode("latin-1")):
        async with FakeBoard() as fake:
            text = json.dumps(echo)  # latin-1 text goes out as JSON escapes
            fake.info.update({"desc": echo, "fw": echo, echo: [echo]})
            fake.status = fake.live = f'{{"up_s":1,"k":{text},{text}:{{"deep":[{text}]}}}}'.encode()
            async with fake.client() as board:
                clean(board.info)
                clean(board.info.firmware)
                clean(await board.status())
                clean(await board.live())
                try:
                    await board.template()
                except osc.IntegrityError as error:
                    clean(error)
                else:
                    raise AssertionError("a wrong prefix must raise")
                for detail in (echo.encode(), TOKEN):
                    fake.answers[OP["Open"]] = [fake.error(OP["Open"], "Storage", detail[:900])]
                    try:
                        await board.fetch(BARE)
                    except osc.DeviceError as error:
                        clean(error)
                        clean(error.detail)
                    else:
                        raise AssertionError("an ERROR must raise")
                assert board.connected
        # A template with a right hash that carries the token.
        document = json.loads(TEMPLATES["m5stack-cores3"])
        document["id"] = echo
        async with FakeBoard() as fake:
            fake.template = json.dumps(document).encode()
            fake.info["desc"] = hashlib.sha256(fake.template).hexdigest()[:16]
            async with fake.client() as board:
                try:
                    await board.template()
                except osc.IntegrityError as error:
                    assert "repeats" in str(error)
                    clean(error)
                else:
                    raise AssertionError("a template with the token must raise")
    async with FakeBoard(files={f"{hexed}.parquet": PARQUET}) as fake, fake.client() as board:
        with raises(osc.BadFrameError, "unsafe"):
            await board.list()
    async with FakeBoard() as fake, fake.client() as board:  # and nothing else is touched
        assert board.info.raw == fake.info and (await board.live()).values == fake.live


@case
async def limits_a_whole_transfer():
    # One byte per answer passes every bound of a frame and of a request.
    with limits(TRANSFER_S=0.2):
        async with FakeBoard(short=16_384, trickle=0.01) as fake:
            partial = osc.Partial()
            async with fake.client(min_speed=1e6) as board, asyncio.timeout(3):
                fake.chunk = 1
                with raises(osc.ReplyTimeoutError, "in time"):
                    await board.fetch(f"{STEM}.parquet", sha256=hashlib.sha256(PARQUET).hexdigest(), partial=partial)
                assert not board.connected and 0 < len(partial.data) < len(PARQUET)
        slow = [0]

        async with FakeBoard() as fake:
            real = fake.answer

            def crawl(op, body):
                if op == OP["GetDescriptor"]:
                    slow[0] += 1
                    body = body[:4] + struct.pack("<H", 1)
                yield from real(op, body)
            fake.answer, fake.trickle = crawl, 0.01
            async with fake.client(min_speed=1e6) as board, asyncio.timeout(3):
                with raises(osc.ReplyTimeoutError, "in time"):
                    await board.template()
            assert slow[0] > 2
        # The limit follows the size and the speed the caller asks for.
        async with FakeBoard(trickle=0.01) as fake, fake.client(min_speed=10_000) as board:
            assert (await board.fetch(f"{STEM}.parquet")).data == PARQUET
        # Waiting for another request of the same session costs nothing.
        async with FakeBoard() as fake, fake.client(min_speed=1e6) as board:
            async with board._lock:
                task = asyncio.create_task(board.fetch(BARE))
                await asyncio.sleep(0.4)
            assert (await task).data == fake.files[BARE]
    for speed in (0, -1, float("nan")):
        with raises(ValueError, "min_speed"):
            osc.Board("h", TOKEN, min_speed=speed)


@case
async def runs_every_block_of_the_guide():
    page = (ROOT / "docs/shared/client.md").read_text()
    blocks = re.findall(r"^```python\n(.*?)^```$", page, re.S | re.M)
    assert len(blocks) == 3 and page.count("```python") == 3
    assert "PYTHONPATH=tools pixi run python mine.py" in page

    async def found():
        return [osc.FoundBoard("OS-6b40", "192.0.2.9", 47390, "3", "7f346482", "test")]

    saved = osc.Board, osc.discover, os.getcwd(), os.environ.get("HOME")
    async with FakeBoard(drop_after=30_000) as fake:
        with tempfile.TemporaryDirectory() as folder:
            os.chdir(folder)
            os.environ["HOME"] = folder
            try:
                Path("lan-token.txt").write_text(TOKEN.hex() + "\n")
                osc.Board = functools.partial(osc.Board, port=fake.port)
                osc.discover = found
                # Each block alone, then the page pasted from start to end.
                for source in (*blocks, "\n".join(blocks)):
                    source = source.replace('HOST = "192.168.1.42"', 'HOST = "127.0.0.1"')
                    output = io.StringIO()
                    with contextlib.redirect_stdout(output):
                        await asyncio.to_thread(exec, compile(source, "client.md", "exec"), {"__name__": "__main__"})
                    assert output.getvalue() and TOKEN.hex() not in output.getvalue()
                assert "pmsa003 12 ug/m3 ok" in output.getvalue() and "192.0.2.9 47390 7f346482" in output.getvalue()
                assert Path(f"copies/{STEM}.parquet").read_bytes() == PARQUET
                assert not list(Path().rglob("*.part")) and f"{len(PARQUET)} True" in output.getvalue()
            finally:
                osc.Board, osc.discover = saved[:2]
                os.chdir(saved[2])
                os.environ.pop("HOME")
                if saved[3] is not None:
                    os.environ["HOME"] = saved[3]
        assert fake.drop_after is None and fake.sessions == 5, "the copy must resume once"
    # A new board has no finished file.
    copy = next(source for source in blocks if "Partial" in source).replace("192.168.1.42", "127.0.0.1")
    for files in ({},):
        async with FakeBoard(files=files) as fake:
            with tempfile.TemporaryDirectory() as folder:
                (Path(folder) / "lan-token.txt").write_text(TOKEN.hex())
                os.chdir(folder)
                os.environ["HOME"], osc.Board = folder, functools.partial(osc.Board, port=fake.port)
                output = io.StringIO()
                try:
                    with contextlib.redirect_stdout(output):
                        await asyncio.to_thread(exec, compile(copy, "client.md", "exec"), {"__name__": "__main__"})
                finally:
                    osc.Board = saved[0]
                    os.chdir(saved[2])
                    os.environ.pop("HOME")
                    if saved[3] is not None:
                        os.environ["HOME"] = saved[3]
                assert output.getvalue() == "The board has no finished file yet, try again later\n"


@case
async def checks_the_protocol():
    async with FakeBoard(proto=2) as fake:
        with raises(osc.UnsupportedProtocolError, "protocol 2"):
            await fake.client().connect()
    async with FakeBoard(proto=4) as fake, fake.client() as board:
        assert board.info.proto == 4 and (await board.status()).uptime_s


@case
async def ends_the_session_on_broken_frames():
    pack = FakeBoard.pack
    golden_bye = bytes.fromhex("0e004b0104030201f5ff0300100e0000")
    for wire_bytes, kind, needle in (
            (b"\xff\xff" + b"x" * 50, osc.BadFrameError, "65535 out of range"), (b"\x01\x04", osc.BadFrameError, "1025 out of range"),
            (b"\0\0", osc.BadFrameError, "length 0"), (pack("Live", b"[1]"), osc.BadFrameError, "LIVE"),
            (pack("Status", b'{"a":NaN}'), osc.BadFrameError, "STATUS"), (pack("Bye", b"\1"), osc.BadFrameError, "BYE must"),
            (golden_bye, osc.LinkClosedByDevice, "idle-timeout"), (pack("Closed", b"\0\0"), osc.BadFrameError, "without a request")):
        async with FakeBoard(after_hello=wire_bytes, silent={OP["Status"]}) as fake, fake.client() as board:
            await first_status(board)
            with raises(kind, needle):
                await board.status()
            assert not board.connected
            with raises(kind, needle):  # and at once from then on
                await board.list()
    read_end = struct.pack("<HIB", 1, 4, 0)
    for op, frames, needle in (
            ("Open", [pack("Error", bytes([OP["Read"], 7]))], "ERROR for op"), ("Open", [pack("Error", b"\2")], "unexpected"),
            ("Open", [pack("Opened", struct.pack("<HII", 1, 20, 0) + b"other")], "another file"), ("Open", [pack("Opened", b"1")], "unexpected"),
            ("Read", [pack("Chunk", struct.pack("<HI", 9, 0) + b"PAR1")], "handle 9"),
            ("Read", [pack("Chunk", struct.pack("<HI", 1, 3) + b"PAR1")], "at 3"),
            ("Read", [pack("Chunk", struct.pack("<HI", 1, 0) + b"x" * 18)], "runs past"),
            ("Read", [pack("Chunk", struct.pack("<HI", 1, 0) + b"PAR"), pack("ReadEnd", read_end)], "at 4"),
            ("List", [pack("ListEnd", struct.pack("<HHII", 0, 0, 0, 0))], "15 bytes"),
            ("List", [pack("ListEnd", struct.pack("<IHII", 1, 0, 0, 0))], "count 1 != 0"),
            ("List", [pack("File", b"\0\0\0\0../x.parquet")], "unsafe"), ("List", [pack("File", b"\0\0\0\0a.parquet")] * 2, "twice")):
        async with FakeBoard(answers={OP[op]: frames}) as fake, fake.client() as board:
            with raises(osc.BadFrameError, needle):
                # With a SHA-256 there is no Item to ask for first, so the handle is 1.
                await (board.list() if op == "List" else board.fetch(BARE, sha256="0" * 64))
            assert not board.connected


@case
async def bounds_every_wait():
    with limits(FIRST_FRAME_S=0.15, OPEN_FIRST_FRAME_S=0.15, LIVE_WAIT_S=0.15):
        for op, call in (("Status", lambda b: b.status()), ("List", lambda b: b.list()), ("Open", lambda b: b.fetch(BARE)),
                         ("Read", lambda b: b.fetch(BARE)), ("GetDescriptor", lambda b: b.template())):
            async with FakeBoard(silent={OP[op]}) as fake, fake.client() as board:
                await first_status(board)
                async with asyncio.timeout(1):
                    with raises(osc.ReplyTimeoutError):
                        await call(board)
                assert not board.connected
        async with FakeBoard(live=b"{}") as fake, fake.client() as board:
            async with asyncio.timeout(1):
                with raises(osc.ReplyTimeoutError, "LIVE"):
                    await board.live()
    with limits(REQUEST_S=0.2, LIST_S=0.2):  # a trickle never passes a frame bound, only the whole one
        async with FakeBoard(trickle=0.05, chunk=1) as fake:
            for call in (lambda b: b.fetch(BARE), lambda b: b.list()):
                fake.files = {f"f{i}.parquet": PARQUET for i in range(20)} | {BARE: fake.files[BARE]}
                async with fake.client() as board, asyncio.timeout(1.5):
                    with raises(osc.ReplyTimeoutError):
                        await call(board)
    async with FakeBoard(silent={OP["List"]}) as fake, fake.client() as board:
        with raises(TimeoutError):  # the caller's own limit cancels the request
            async with asyncio.timeout(0.1):
                await board.list()
        with raises(osc.ConnectionLostError, "stopped"):
            await board.status()
    with limits(MAX_LISTED_FILES=2):
        async with FakeBoard() as fake, fake.client() as board:
            with raises(osc.BadFrameError, "too many"):
                await board.list()


@case
async def respects_other_clients():
    for detail in (b"sessions-full", b"handshake-pending"):
        async with FakeBoard(refuse=(ERR["Busy"], detail, REASON["SessionsFull"])) as fake:
            with raises(osc.BusyError, detail.decode()):
                await fake.client().connect()
    async with FakeBoard() as fake, fake.client() as board:
        fake.answers[OP["List"]] = [fake.error(OP["List"], "Busy", b"list")]
        try:
            await board.list()
        except osc.DeviceError as error:
            assert (error.op, error.code, error.name, error.detail) == (1, 7, "busy", "list")
        else:
            raise AssertionError("a busy board must raise")
        assert board.connected and len(fake.requests) == 1, "never retried by itself"
        fake.answers[OP["Status"]] = [fake.error(OP["Status"], "Busy", b"queue-full")]
        with raises(osc.DeviceError, "queue-full"):
            await board.status()
        with raises(RuntimeError, "already"):
            await board.connect()
        # Parallel callers still send one request at a time.
        fake.answers.clear()
        fake.silent = {OP["Status"]}
        waiting = [asyncio.create_task(board.status()) for _ in range(3)]
        await asyncio.sleep(0.1)
        assert len(fake.requests) == 3, fake.requests
        await board.close()
        assert all(isinstance(e, osc.ConnectionLostError) for e in await asyncio.gather(*waiting, return_exceptions=True))


@case
async def closes_cleanly():
    async with FakeBoard() as fake:
        async with fake.client() as board:
            await board.fetch(BARE)
            tasks = asyncio.all_tasks()
        await asyncio.sleep(0.1)
        assert fake.ends == ["closed"], fake.ends
        assert fake.opened is None and not board.connected
        assert len(asyncio.all_tasks()) < len(tasks), "the reader task is still there"
        await board.close()  # twice is fine
        with raises(osc.ConnectionLostError):
            await board.live()
        with raises(osc.ConnectionLostError):
            await osc.Board("h", TOKEN).status()
    async with FakeBoard() as fake, fake.client() as board:
        await first_status(board)
        for name in ("SetConfig", "SetTime", "Flush", "Reboot", "GetToken", "OtaBegin", "GetConfig"):
            with raises(ValueError, "read only"):
                async with board._request(bytes([OP[name]])):
                    pass
        await board.status()
        assert [request[0] for request in fake.requests] == [OP["Status"]]


@case
async def watches_and_stays_alive():
    with limits(KEEP_ALIVE_S=0.05, LIVE_WAIT_S=1):
        async with FakeBoard() as fake, fake.client() as board:
            fake.answers[OP["Status"]] = [fake.push("Status"), fake.pack("Live", b'{"seq":8}')]
            seen = []
            async for live in board.watch():
                seen.append(live.values["seq"])
                if len(seen) == 3:
                    break
                await asyncio.sleep(0.1)
            assert seen == [7, 8, 8] and [r[0] for r in fake.requests] == [OP["Status"]] * 2
    with limits(LIVE_MAX_AGE_S=0.05, LIVE_WAIT_S=0.1):
        async with FakeBoard() as fake, fake.client() as board:
            await board.status()
            await asyncio.sleep(0.1)
            with raises(osc.ReplyTimeoutError):  # an old sample is not current
                await board.live()


def dns_answer(name="OS-6b40", port=47390, extra=b"") -> bytes:
    def labels(text):
        return b"".join(bytes([len(p)]) + p.encode() for p in text.split("."))

    service = labels("_ossync._tcp.local") + b"\0"  # at offset 12, records point to it
    record = struct.Struct(">HHIH")
    instance = labels(name) + b"\xc0\x0c"
    srv = struct.pack(">HHH", 0, 0, port) + labels(name.lower() + ".local") + b"\0"
    txt = b"".join(bytes([len(t)]) + t for t in (b"proto=3", b"thash=7f346482", b"fw=test", b"newer"))
    out = struct.pack(">6H", 0, 0x8400, 0, 4, 0, 0) + service + record.pack(12, 1, 120, len(instance)) + instance
    out += instance + record.pack(33, 1, 120, len(srv)) + srv + instance + record.pack(16, 1, 120, len(txt)) + txt
    return out + labels(name.lower() + ".local") + b"\0" + record.pack(1, 1, 120, 4) + bytes([192, 0, 2, 7]) + extra


@case
async def discovers_boards():
    # Goldens of the contract, checked on the firmware side by privacy-test.
    assert osc.thing_hash("fixture") == "bb8d19f2" and osc.thing_hash(THING) == "7f346482"
    expected = osc.FoundBoard("OS-6b40", "192.0.2.9", 47390, "3", "7f346482", "test")
    packet = dns_answer()
    assert discovery.parse_answer(packet, "192.0.2.9") == [expected]
    for size in range(len(packet)):  # every cut is harmless
        discovery.parse_answer(packet[:size], "x")
    for at in range(len(packet)):
        for value in (0, 0x3F, 0xC0, 0xFF):
            discovery.parse_answer(packet[:at] + bytes([value]) + packet[at + 1:], "x")
    loop = struct.pack(">6H", 0, 0x8400, 0, 1, 0, 0) + b"\xc0\x0c" + bytes(10)
    assert discovery.parse_answer(loop, "x") == [] and discovery.parse_answer(dns_answer(port=0), "x") == []

    async def ask(answer_from: int, seconds: float, gap: float = 0.05, **options):
        """discover() against a board that hears only question `answer_from` and later ones."""
        questions = []

        class Responder(asyncio.DatagramProtocol):
            def connection_made(self, transport):
                self.transport = transport

            def datagram_received(self, data, addr):
                questions.append((loop.time(), data))
                if len(questions) >= answer_from:
                    self.transport.sendto(b"junk", addr)
                    self.transport.sendto(packet, addr)

        transport, _ = await loop.create_datagram_endpoint(
            Responder, local_addr=("127.0.0.1", 0), family=socket.AF_INET)
        saved = discovery.MDNS_GROUP, discovery.MDNS_PORT, discovery.FIRST_GAP_S
        discovery.MDNS_GROUP, discovery.MDNS_PORT = transport.get_extra_info("sockname")
        discovery.FIRST_GAP_S = gap
        started = loop.time()
        try:
            return await osc.discover(seconds, **options), questions, loop.time() - started
        finally:
            discovery.MDNS_GROUP, discovery.MDNS_PORT, discovery.FIRST_GAP_S = saved
            transport.close()

    loop = asyncio.get_running_loop()
    # RFC 6762 section 5.2, with room for the answer to the sixth question.
    assert discovery.FIRST_GAP_S >= 1 and discovery.WAIT_S >= 31 * discovery.FIRST_GAP_S + 1
    # Questions at 0, 0.05, 0.15, 0.35 and 0.75 s here.
    third, fourth, silent = await ask(3, 0.6), await ask(4, 0.6), await ask(99, 0.6)
    one = await ask(3, 5, gap=0.25, first=True)
    assert silent[0] == []
    found, questions = third[0], [data for _, data in third[1]]
    assert fourth[0] == found and one[0] == found
    for _, asked, took in (third, fourth, silent):
        times = [at for at, _ in asked]
        gaps = [b - a for a, b in zip(times, times[1:], strict=False)]
        assert len(asked) == 4 and 0.55 < took < 2, (len(asked), took)
        assert all(gap > want * 0.8 for gap, want in zip(gaps, (0.05, 0.1, 0.2), strict=True)), gaps
    # The third question goes out after 0.75 s and the fourth would after 1.75 s.
    assert len(one[1]) == 3 and one[2] < 1.5, "first must return at the first answer"
    # The packet names 192.0.2.7, but only the real sender counts.
    assert found == [dataclasses.replace(expected, host="127.0.0.1")]
    assert questions[0] == bytes.fromhex("000000000001000000000000") + b"\x07_ossync\x04_tcp\x05local\0" + bytes([0, 12, 0, 1])


@case
async def imports_only_the_standard_library():
    # -I -S leaves out site-packages and this folder, so only the package and the library are there.
    code = (f"import sys; start = set(sys.modules); sys.path.insert(0, {str(Path(osc.__file__).parents[1])!r}); import threading; before = threading.active_count()\n"
            "import opensensor_client\nassert threading.active_count() == before\n"
            "assert {m.partition('.')[0] for m in sys.modules} - sys.stdlib_module_names <= start | {'opensensor_client', '_missing_stdlib_info'}")
    process = await asyncio.create_subprocess_exec(sys.executable, "-I", "-S", "-c", code)
    assert await process.wait() == 0
    assert (PACKAGE / "py.typed").is_file()


# (case, file, text, replacement). Each one must make that case fail.
MUTANTS = [
    ("numbers_match_the_firmware", "wire.py", "F_CHUNK, F_READ_END, F_CLOSED = 0x20, 0x21, 0x22", "F_CHUNK, F_READ_END, F_CLOSED = 0x20, 0x22, 0x21"),
    ("numbers_match_the_firmware", "wire.py", "OP_STATUS = 0x07", "OP_STATUS = 0x06"),
    ("ends_the_session_on_broken_frames", "wire.py", "<= LAN_PAYLOAD_MAX:\n        raise BadF", "<= 65535:\n        raise BadF"),
    ("ends_the_session_on_broken_frames", "wire.py", "if len(frame) != 15 or", "if len(frame) < 13 or"),
    ("keeps_the_token_secret", "wire.py", "if frame[3:] in _HANDSHAKE_DETAILS", "if frame[3:]"),
    ("keeps_the_token_secret", "wire.py", "    if code == ERR_AUTH:", "    if code == 99:"),
    ("respects_other_clients", "wire.py", "return BusyError(text) if code == ERR_BUSY else CannotConnectError(text)", "return CannotConnectError(text)"),
    ("reads_hello_status_live", "client.py", "return \"<LAN token>\"", "return repr(self.reveal())"),
    ("checks_the_protocol", "client.py", "if hello.proto < wire.PROTOCOL_VERSION", "if False"),
    ("closes_cleanly", "client.py", "if body[0] not in READ_ONLY_OPS", "if False"),
    ("numbers_match_the_firmware", "client.py", "wire.OP_STATUS, wire.OP_GET_DESCRIPTOR})", "wire.OP_STATUS, wire.OP_GET_DESCRIPTOR, 0x09})"),
    ("closes_cleanly", "client.py", "self._writer.write_eof()", "self._writer.transport.abort()"),
    ("ends_the_session_on_broken_frames", "client.py", "if not self._busy:", "if False:"),
    ("lists_and_fetches", "client.py", "        async with self._lock:\n            if self._ended is not None or", "        if True:\n            if self._ended is not None or"),
    ("bounds_every_wait", "client.py", "async with asyncio.timeout(allowed):", "async with asyncio.timeout(None):"),
    ("bounds_every_wait", "client.py", "        async with asyncio.timeout(timeout):\n            await self._wait(lambda: bool", "        async with asyncio.timeout(None):\n            await self._wait(lambda: bool"),
    ("ends_the_session_on_broken_frames", "client.py", "            if frame[1] != op:", "            if False:"),
    ("watches_and_stays_alive", "client.py", "self._now() - self._live[1] <= LIVE_MAX_AGE_S", "True"),
    ("watches_and_stays_alive", "client.py", "self._now() - self._sent > KEEP_ALIVE_S", "False"),
    ("reads_hello_status_live", "client.py", "self._status[0] > before)", "self._status[0] > 0)"),
    ("checks_the_template", "client.py", "or not digest.startswith(prefix)", "or False"),
    ("checks_the_template", "client.py", "sha256 is not None and digest != sha256.lower():\n            raise", "False:\n            raise"),
    ("checks_the_template", "client.py", "size > MAX_TEMPLATE_BYTES", "False"),
    ("ends_the_session_on_broken_frames", "client.py", "if end.count != len(files):", "if False:"),
    ("lists_and_fetches", "client.py", "or \"..\" in name", ""),
    ("ends_the_session_on_broken_frames", "client.py", "if name in files or", "if"),
    ("lists_and_fetches", "client.py", "async with self._file_lock:", "if True:"),
    ("lists_and_fetches", "client.py", "if sha256 is None and _DATED", "if False and _DATED"),
    ("lists_and_fetches", "client.py", "(?:00|15|30|45)(?:_", "[0-5][0-9](?:_"),
    ("lists_and_fetches", "client.py", "(?:_(?:0[2-9]|[1-9][0-9]))?\\.parquet", "(?:_[0-9a-z_-]+)?\\.parquet"),
    ("refuses_damaged_files", "client.py", "if not low <= size <= high:", "if False:"),
    ("refuses_damaged_files", "client.py", "if binascii.crc32(data) != crc32", "if False"),
    ("refuses_damaged_files", "client.py", "if sha256 is not None and digest != sha256.lower() else None", "if False else None"),
    ("refuses_damaged_files", "client.py", "data.startswith(head) and data.endswith(tail)", "data.startswith(head)"),
    ("lists_and_fetches", "client.py", "return FetchedFile(name, data, crc32, digest, sha256 is not None)", "return FetchedFile(name, data, crc32, digest, True)"),
    ("resumes_after_a_lost_link", "client.py", "(name, size, crc32) or len", "(name, size, self.crc32) or len"),
    ("ends_the_session_on_broken_frames", "client.py", "or offset != len(partial.data):", "or False:"),
    ("ends_the_session_on_broken_frames", "client.py", "if got_handle != handle or", "if"),
    ("survives_short_reads", "client.py", "if offset == start:", "if False:"),
    ("ends_the_session_on_broken_frames", "client.py", "> start + length:", "> 2 ** 32:"),
    ("refuses_damaged_files", "client.py", "                    if frame[7]:", "                    if False:"),
    ("lists_and_fetches", "client.py", "            if self.connected:\n                await self._close_file(handle)", "            pass"),
    ("survives_short_reads", "client.py", "wire.MAX_READ, size", "size"),
    ("finds_pm25_on_every_board_by_property", "template.py", "if value is None:\n            return Reading(field, None, \"null\")", "if value is None:\n            return Reading(field, 0, \"ok\")"),
    ("finds_pm25_on_every_board_by_property", "template.py", "live[key] == rule[\"equals\"]", "True"),
    ("applies_every_value_rule", "template.py", "limits[0] <= value <= limits[1]", "limits[0] <= value"),
    ("applies_every_value_rule", "template.py", "if key is None or key not in live:\n            return \"unknown\"", "if key is None or key not in live:\n            return \"ok\""),
    ("ends_the_session_on_broken_frames", "template.py", ", parse_constant=refuse_constant", ""),
    ("finds_pm25_on_every_board_by_property", "template.py", "field.property == property_uri", "\"pm25\" in field.column"),
    ("discovers_boards", "discovery.py", "b\"opensensor-mdns-thing-v1\"", "b\"\""),
    ("removes_the_token_from_board_text", "client.py", "if found else value", "if False else value"),
    ("removes_the_token_from_board_text", "client.py", "self._token.clean(frame[3:].decode(\"utf-8\", \"replace\"))[:64]",
     "frame[3:].decode(\"utf-8\", \"replace\")[:64]"),
    ("removes_the_token_from_board_text", "client.py", "self._token.clean(parse_object(data, what))", "parse_object(data, what)"),
    ("removes_the_token_from_board_text", "client.py", "self.clean(key): self", "key: self"),
    ("removes_the_token_from_board_text", "client.py", "self._token.clean(document) != document", "False"),
    ("removes_the_token_from_board_text", "client.py", "check_name(self._token.clean(frame[5:].decode(\"ascii\")))",
     "check_name(frame[5:].decode(\"ascii\"))"),
    ("limits_a_whole_transfer", "client.py", "budget.left -= self._now() - started", "pass"),
    ("limits_a_whole_transfer", "client.py", "self._request(request, budget=budget)", "self._request(request)"),
    ("limits_a_whole_transfer", "client.py", "length), budget=budget)", "length))"),
    ("limits_a_whole_transfer", "client.py", "TRANSFER_S + size / self.min_speed", "TRANSFER_S"),
    ("applies_every_value_rule", "template.py", "except OverflowError:\n        return False", "except OverflowError:\n        return True"),
    ("discovers_boards", "discovery.py", "host=sender", "host=name"),
    ("discovers_boards", "discovery.py", "gap *= 2", "gap *= 1"),
    ("discovers_boards", "discovery.py", "FIRST_GAP_S = 1.0", "FIRST_GAP_S = 0.5"),
    ("discovers_boards", "discovery.py", "while not (first and answers.found):", "while not answers.found:"),
    ("discovers_boards", "discovery.py", "self.arrived.set()", "pass"),
]


async def run_cases() -> int:
    async def one(function):
        try:
            async with asyncio.timeout(30):
                await function()
        except Exception:
            return f"FAIL {function.__name__}\n{traceback.format_exc()}"
        return None

    failures = []
    only = os.environ.get("OS_CLIENT_CASE")
    for function in CASES:  # some cases change module limits, so one at a time
        if only not in (None, function.__name__):
            continue
        started = time.monotonic()
        text = await one(function)
        if os.environ.get("OS_CLIENT_TIMES"):
            print(f"{time.monotonic() - started:.2f} {function.__name__}")
        if text:
            failures.append(text)
            print(text, file=sys.stderr)
    return len(failures)


async def run_mutants() -> list[str]:
    workers = asyncio.Semaphore(min(4, os.cpu_count() or 1))

    async def one(case_name: str, name: str, old: str, new: str, folder: Path) -> str | None:
        source = (PACKAGE / name).read_text()
        if source.count(old) != 1:
            return f"mutant text occurs {source.count(old)} times in {name}, {old!r}"
        async with workers:
            shutil.copytree(PACKAGE, folder / "opensensor_client", ignore=shutil.ignore_patterns("__pycache__"))
            (folder / "opensensor_client" / name).write_text(source.replace(old, new))
            process = await asyncio.create_subprocess_exec(
                sys.executable, __file__, "--cases-only", env={**os.environ, "OS_CLIENT_ROOT": str(folder), "OS_CLIENT_CASE": case_name},
                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            try:
                _, errors = await asyncio.wait_for(process.communicate(), 60)
            except TimeoutError:
                process.kill()
                await process.wait()
                return f"mutant did not finish in {name}, {old!r}"
            if process.returncode == 1 and f"FAIL {case_name}".encode() in errors:
                return None
            return f"mutant survived in {name}, {old!r} -> {new!r}, exit {process.returncode}"

    with tempfile.TemporaryDirectory() as root:
        results = await asyncio.gather(*(one(*mutant, Path(root) / str(i)) for i, mutant in enumerate(MUTANTS)))
    return [result for result in results if result]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases-only", action="store_true", help="skip the mutants")
    args = parser.parse_args()
    logging.getLogger("asyncio").setLevel(logging.CRITICAL)  # writes to a link a case just broke
    if asyncio.run(run_cases()):
        return 1
    print(f"PASS opensensor_client, {len(CASES)} cases against a fake board", flush=True)
    if args.cases_only:
        return 0
    survivors = asyncio.run(run_mutants())
    for text in survivors:
        print(f"FAIL {text}", file=sys.stderr)
    if not survivors:
        print(f"PASS {len(MUTANTS)} mutants noticed")
    return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())
