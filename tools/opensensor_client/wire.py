"""Protocol numbers, frame codecs, errors and the LAN handshake.

This is the one Python copy of the numbers a reader needs. The contract is
docs/shared/ble-sync-protocol.md, and pixi run client-test compares every
number here with the firmware headers. tools/ble_sync.py imports this module
and adds only the requests that write and the BLE side.
"""
from __future__ import annotations

import asyncio
from dataclasses import dataclass
import struct
from typing import NamedTuple

PROTOCOL_VERSION = 3
LAN_PORT = 47390
LAN_MAGIC = b"OSS1"
LAN_TOKEN_BYTES = 32
# Largest frame a board sends over LAN, and largest request it accepts.
LAN_PAYLOAD_MAX = 1024
REQUEST_MAX = 512
# Largest READ window, and the files the board serves.
MAX_READ = 16384
MAX_PARQUET_BYTES = 1_048_576
MIN_PARQUET_BYTES = 12
MAX_SIDECAR_BYTES = 426_832
MIN_SIDECAR_BYTES = 2

OP_LIST, OP_OPEN, OP_READ, OP_CLOSE = 0x01, 0x02, 0x03, 0x04
OP_STATUS = 0x07
OP_GET_DESCRIPTOR = 0x11
F_FILE, F_LIST_END = 0x10, 0x11
F_OPENED, F_CHUNK, F_READ_END, F_CLOSED = 0x20, 0x21, 0x22, 0x23
F_HELLO, F_STATUS, F_LIVE = 0x47, 0x48, 0x49
F_BYE = 0x4B
F_DESCRIPTOR_CHUNK = 0x4F
F_ERROR = 0x7F

DESCRIPTOR_HEADER = 9  # type, total u32, offset u32
CHUNK_HEADER = 7  # type, handle u16, offset u32

ERR_NOT_FINALIZED = 3
ERR_BUSY = 7
ERR_AUTH = 14
ERRORS = {1: "malformed", 2: "invalid-name", 3: "not-finalized", 4: "open-failed",
          5: "bad-handle", 6: "range", 7: "busy", 8: "storage-unavailable",
          9: "invalid-epoch", 10: "nothing-to-flush", 11: "unknown-op",
          12: "invalid-config", 13: "not-on-this-link", 14: "auth-failed", 15: "wifi-unavailable",
          16: "aborted", 17: "no-descriptor", 18: "image-rejected"}
DISCONNECT_REASONS = ["unknown", "idle-timeout", "handshake-timeout", "auth-failed",
                      "sessions-full", "slow-peer", "tx-overflow", "malformed", "wifi-lost",
                      "lan-disabled", "token-rotated", "reboot", "peer-closed", "recv-error",
                      "send-error", "server-stop", "keepalive-failed"]
# The details a board sends when it refuses a handshake. Any other text is
# dropped, because whatever answers on that port has just seen the token.
_HANDSHAKE_DETAILS = (b"token", b"sessions-full", b"handshake-pending")


class OpenSensorError(RuntimeError):
    """Base of every error this package raises on purpose."""


class CannotConnectError(OpenSensorError):
    """No session could be opened. Try again later."""


class AuthenticationError(OpenSensorError):
    """The board refused the LAN token. Get a new token, a retry cannot help."""


class BusyError(OpenSensorError):
    """The board has no free LAN session now. Wait at least 5 s, then retry."""


class UnsupportedProtocolError(OpenSensorError):
    """The board speaks an older protocol than this package."""


class ConnectionLostError(OpenSensorError):
    """The session ended. Open a new one."""


class ReplyTimeoutError(ConnectionLostError):
    """The board did not answer in time, so the session was closed."""


class BadFrameError(OpenSensorError):
    """The board sent bytes that break the contract, so the session was closed."""


class DeviceError(OpenSensorError):
    """The board answered a request with an ERROR frame. The session still works."""

    def __init__(self, op: int, code: int, detail: str = "") -> None:
        self.op, self.code, self.detail = op, code, detail
        self.name = ERRORS.get(code, "unknown")
        super().__init__(f"device ERROR op=0x{op:02x} code={code} ({self.name}) detail={detail!r}")


class IntegrityError(OpenSensorError):
    """Bytes arrived in order but fail a size, CRC-32, SHA-256 or format check."""


@dataclass(frozen=True)
class Bye:
    """Why the board closed the session."""

    reason: str
    reason_code: int
    generation: int
    err: int
    queued_frames: int
    uptime_s: int


class LinkClosedByDevice(ConnectionLostError):
    """The board said BYE. `reason` is the name from the contract."""

    def __init__(self, bye: Bye) -> None:
        self.bye = bye
        self.reason = bye.reason
        self.reason_code = bye.reason_code
        self.generation = bye.generation
        self.err = bye.err
        self.queued_frames = bye.queued_frames
        self.uptime_s = bye.uptime_s
        super().__init__(f"device closed the link: BYE reason={self.reason} generation={self.generation} "
                         f"err={self.err} queued_frames={self.queued_frames} uptime_s={self.uptime_s}")


def reason_name(code: int) -> str:
    # A newer board may add codes. Show them as unknown, never reject them.
    return DISCONNECT_REASONS[code] if code < len(DISCONNECT_REASONS) else "unknown"


def decode_bye(frame: bytes) -> Bye:
    """BYE: reason u8, generation u32, err i16, queued_frames u16, uptime_s u32."""
    if len(frame) != 14 or frame[0] != F_BYE:
        raise BadFrameError(f"BYE must be 14 bytes, got {len(frame)}")
    reason, generation, err, queued, uptime = struct.unpack_from("<BIhHI", frame, 1)
    return Bye(reason_name(reason), reason, generation, err, queued, uptime)


@dataclass(frozen=True)
class ListEnd:
    """LIST_END. `count` covers every FILE frame of the listing."""

    count: int
    partials: int
    sd_kib: int
    sd_used_kib: int


def decode_list_end(frame: bytes) -> ListEnd:
    """LIST_END: count u32, partials u16, sd_kib u32, sd_used_kib u32, 15 bytes.

    The 13-byte form with a u16 count is rejected, never read as a short count."""
    if len(frame) != 15 or frame[0] != F_LIST_END:
        raise BadFrameError(f"LIST_END must be 15 bytes, got {len(frame)}")
    return ListEnd(*struct.unpack_from("<IHII", frame, 1))


def encode_read(handle: int, offset: int, length: int) -> bytes:
    return struct.pack("<BHII", OP_READ, handle, offset, length)


def encode_close(handle: int) -> bytes:
    return struct.pack("<BH", OP_CLOSE, handle)


def encode_get_descriptor(offset: int, length: int) -> bytes:
    return struct.pack("<BIH", OP_GET_DESCRIPTOR, offset, length)


def pack_frame(body: bytes) -> bytes:
    """One LAN message, length u16 then the body."""
    if not 1 <= len(body) <= REQUEST_MAX:
        raise ValueError(f"a request has 1 to {REQUEST_MAX} bytes, not {len(body)}")
    return struct.pack("<H", len(body)) + body


async def read_frame(reader: asyncio.StreamReader) -> bytes:
    """One frame. The length is checked before its bytes are awaited."""
    (length,) = struct.unpack("<H", await reader.readexactly(2))
    if not 1 <= length <= LAN_PAYLOAD_MAX:
        raise BadFrameError(f"LAN frame length {length} out of range")
    return await reader.readexactly(length)


class Hello(NamedTuple):
    proto: int
    payload_max: int
    info_json: bytes


def _refusal(frame: bytes) -> OpenSensorError:
    """The error for an ERROR or BYE that arrives instead of HELLO."""
    if frame[0] == F_BYE:
        bye = decode_bye(frame)
        if bye.reason == "auth-failed":
            return AuthenticationError("LAN handshake refused, BYE reason=auth-failed")
        if bye.reason == "sessions-full":
            return BusyError("LAN handshake refused, BYE reason=sessions-full")
        return LinkClosedByDevice(bye)
    if len(frame) < 3:
        return BadFrameError(f"ERROR of {len(frame)} bytes instead of HELLO")
    code = frame[2]
    detail = f" detail={frame[3:].decode()}" if frame[3:] in _HANDSHAKE_DETAILS else ""
    text = f"LAN handshake refused code={code} ({ERRORS.get(code, '?')}){detail}"
    if code == ERR_AUTH:
        return AuthenticationError(text)
    return BusyError(text) if code == ERR_BUSY else CannotConnectError(text)


async def open_lan(host: str, port: int, token: bytes,
                   timeout: float) -> tuple[asyncio.StreamReader, asyncio.StreamWriter, Hello]:
    """Connect, send the token and read HELLO, all within `timeout` seconds.

    No error of this function carries the token or text that the peer chose."""
    if len(token) != LAN_TOKEN_BYTES:
        raise ValueError(f"LAN token must be {LAN_TOKEN_BYTES} bytes")
    writer: asyncio.StreamWriter | None = None
    try:
        async with asyncio.timeout(timeout):
            reader, writer = await asyncio.open_connection(host, port)
            writer.write(LAN_MAGIC + token)
            await writer.drain()
            frame = await read_frame(reader)
        if frame[0] in (F_BYE, F_ERROR):
            raise _refusal(frame)
        if frame[0] != F_HELLO or len(frame) < 4:
            raise BadFrameError(f"expected HELLO, got 0x{frame[0]:02x} of {len(frame)} bytes")
        proto, payload_max = struct.unpack_from("<BH", frame, 1)
        return reader, writer, Hello(proto, payload_max, frame[4:])
    except BaseException as error:
        if writer is not None:
            writer.close()
        if isinstance(error, TimeoutError):
            raise CannotConnectError(f"no LAN session with {host} port {port} within {timeout:g} s") from None
        if isinstance(error, asyncio.IncompleteReadError):
            raise CannotConnectError(f"{host} port {port} closed the connection before HELLO") from None
        if isinstance(error, OSError):
            raise CannotConnectError(f"cannot connect to {host} port {port}, {error.strerror or type(error).__name__}"
                                     ) from error
        raise
