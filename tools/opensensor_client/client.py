"""One read only LAN session with one board."""
from __future__ import annotations

import asyncio
import base64
import binascii
from collections import deque
from collections.abc import AsyncIterator, Callable, Mapping
from contextlib import asynccontextmanager, suppress
from dataclasses import dataclass, field
import hashlib
import json
import re
import struct
from types import MappingProxyType, TracebackType
from typing import Any, Self

from . import wire
from .template import Template, parse_object
from .wire import (
    BadFrameError,
    ConnectionLostError,
    DeviceError,
    IntegrityError,
    OpenSensorError,
    ReplyTimeoutError,
    UnsupportedProtocolError,
)

# The only requests this client can send. None of them changes a setting, the
# clock or a file. LIST has one side effect, see docs/shared/client.md.
READ_ONLY_OPS = frozenset({wire.OP_LIST, wire.OP_OPEN, wire.OP_READ, wire.OP_CLOSE,
                           wire.OP_STATUS, wire.OP_GET_DESCRIPTOR})

# Reply bounds from the contract, section LAN transport, in seconds.
FIRST_FRAME_S = 15.0
OPEN_FIRST_FRAME_S = 60.0
NEXT_FRAME_S = 20.0
# Whole request bounds of this client, so a board that trickles cannot hold a caller.
REQUEST_S = 120.0
LIST_S = 600.0
# A whole file or template gets this long plus its size at `min_speed` of the
# Board, in bytes per second. The slowest bench record is 700 B/s for small
# files with a phone on Bluetooth at the same time.
TRANSFER_S = 60.0
MIN_SPEED = 2048.0
CLOSE_S = 1.0
# A board samples every 10 s. An older LIVE value is not returned as current.
LIVE_MAX_AGE_S = 30.0
LIVE_WAIT_S = 35.0
# The board closes a session after 300 s without a byte from the client.
KEEP_ALIVE_S = 120.0

MAX_TEMPLATE_BYTES = 512 * 1024
MAX_LISTED_FILES = 500_000
MAX_WAITING_FRAMES = 64

_NAME = re.compile(r"[0-9a-z._=/-]{1,399}")
_DATED = re.compile(r"thing=[0-9a-z._=-]+/year=[0-9]{4}/month=[0-9]{2}/day=[0-9]{2}/"
                    r"data_(?:[01][0-9]|2[0-3])(?:00|15|30|45)(?:_(?:0[2-9]|[1-9][0-9]))?\.parquet")
_HEX64 = re.compile(r"[0-9a-f]{64}")


class _Secret:
    """Holds the token, and takes it out of everything a board sends.

    A board has seen the token, so its text may repeat it. Every text from a
    board goes through clean() before anything can print it."""

    __slots__ = ("reveal", "_pieces")
    _PIECE = 8  # characters, so a cut or spread token is found too

    def __init__(self, value: bytes) -> None:
        forms = (value.hex(), value.decode("latin-1").lower(), value.decode("utf-8", "replace").lower(),
                 base64.b64encode(value).decode().lower(), base64.urlsafe_b64encode(value).decode().lower())
        pieces = frozenset(form[at:at + self._PIECE] for form in forms for at in range(len(form) - self._PIECE + 1))
        # Closures, so that vars() and a debugger's repr show no value.
        self.reveal: Callable[[], bytes] = lambda: value
        self._pieces: Callable[[], frozenset[str]] = lambda: pieces

    def __repr__(self) -> str:
        return "<LAN token>"

    def clean(self, value: Any) -> Any:
        """The same text or JSON value, with every text that holds a piece of the token replaced."""
        if isinstance(value, str):
            low, pieces = value.lower(), self._pieces()
            found = any(low[at:at + self._PIECE] in pieces for at in range(len(low) - self._PIECE + 1))
            return "<removed, held the LAN token>" if found else value
        if isinstance(value, Mapping):
            return {self.clean(key): self.clean(item) for key, item in value.items()}
        if isinstance(value, list):
            return [self.clean(item) for item in value]
        return value


@dataclass
class _Budget:
    """Seconds left for one whole transfer. Only time inside a request counts."""

    left: float


def _parse_token(token: str | bytes) -> _Secret:
    value: bytes | None = token if isinstance(token, bytes) else None
    if isinstance(token, str) and _HEX64.fullmatch(token.strip().lower()):
        value = bytes.fromhex(token.strip())
    if value is None or len(value) != wire.LAN_TOKEN_BYTES:
        raise ValueError("the LAN token is 32 bytes or 64 hex characters") from None
    return _Secret(value)


def _text(raw: Mapping[str, Any], key: str) -> str | None:
    value = raw.get(key)
    return value if isinstance(value, str) else None


def _int(raw: Mapping[str, Any], key: str) -> int | None:
    value = raw.get(key)
    return value if isinstance(value, int) and not isinstance(value, bool) else None


@dataclass(frozen=True)
class Info:
    """Who the board is, from HELLO. A part the board does not send is None."""

    proto: int
    payload_max: int
    raw: Mapping[str, Any]

    @property
    def thing(self) -> str | None:
        """The permanent id of the Thing. Use it as the unique id."""
        return _text(self.raw, "thing")

    @property
    def device(self) -> str | None:
        return _text(self.raw, "dev")

    @property
    def firmware(self) -> str | None:
        return _text(self.raw, "fw")

    @property
    def boot(self) -> str | None:
        """Changes at every restart."""
        return _text(self.raw, "boot")

    @property
    def template_prefix(self) -> str | None:
        """First 16 hex of the template SHA-256. Fetch the template again when it changes."""
        return _text(self.raw, "desc")


@dataclass(frozen=True)
class Status:
    """The board's own health. `raw` keeps every key the board sent.

    A property is None when the key is absent or null. Look in `raw` to tell
    the two apart."""

    raw: Mapping[str, Any]

    @property
    def uptime_s(self) -> int | None:
        return _int(self.raw, "up_s")

    @property
    def utc_ms(self) -> int | None:
        return _int(self.raw, "utc_ms")

    @property
    def buffered_rows(self) -> int | None:
        return _int(self.raw, "buf")

    @property
    def files_finalized(self) -> int | None:
        return _int(self.raw, "fin")

    @property
    def rows_dropped(self) -> int | None:
        return _int(self.raw, "drop")

    @property
    def sd_state(self) -> int | None:
        return _int(self.raw, "sd_state")


@dataclass(frozen=True)
class Live:
    """The newest sample. A key maps to a number, or None when the board sent null.

    A key the board does not have is not in `values`. Read the meaning of a
    key from the template."""

    values: Mapping[str, Any]


@dataclass(frozen=True)
class ListedFile:
    name: str
    size: int


@dataclass(frozen=True)
class Listing:
    files: tuple[ListedFile, ...]
    partials: int
    sd_kib: int
    sd_used_kib: int


@dataclass(frozen=True)
class FetchedFile:
    """A complete file. Size, CRC-32 and format were checked.

    `sha256_checked` is True when the bytes also match a SHA-256 from the
    caller or from the STAC Item that the board keeps beside the file."""

    name: str
    data: bytes = field(repr=False)
    crc32: int
    sha256: str
    sha256_checked: bool


@dataclass
class Partial:
    """Bytes kept when a transfer stops. Pass the same object to fetch again to resume."""

    name: str | None = None
    size: int = 0
    crc32: int = 0
    data: bytearray = field(default_factory=bytearray, repr=False)

    def start(self, name: str, size: int, crc32: int) -> None:
        """Keep the bytes only for the same file with the same size and CRC-32."""
        if (self.name, self.size, self.crc32) != (name, size, crc32) or len(self.data) > size:
            self.name, self.size, self.crc32 = name, size, crc32
            self.data.clear()


def check_name(name: str) -> str:
    """A name that stays inside the folder it is joined to."""
    if not _NAME.fullmatch(name) or ".." in name or any(part in ("", ".") for part in name.split("/")):
        raise ValueError(f"not a safe archive name: {name[:80]!r}")
    return name


class Board:
    """One LAN session with one board, used as `async with Board(host, token) as board`.

    It runs one request at a time and never retries by itself. A cancelled or
    late request ends the session, because its answer may still be on the way.
    Call connect() again for a new session."""

    def __init__(self, host: str, token: str | bytes, *, port: int = wire.LAN_PORT, timeout: float = 10.0,
                 min_speed: float = MIN_SPEED) -> None:
        """`timeout` bounds connect(). `min_speed` is the slowest useful transfer in bytes per second.

        connect() sends the token to `host`, whoever answers there."""
        if not min_speed > 0:
            raise ValueError("min_speed is more than 0 bytes per second")
        self.host, self.port, self.timeout, self.min_speed = host, port, timeout, min_speed
        self._token = _parse_token(token)
        self._info: Info | None = None
        self._writer: asyncio.StreamWriter | None = None
        self._task: asyncio.Task[None] | None = None
        self._lock = asyncio.Lock()
        self._file_lock = asyncio.Lock()
        self._reset()

    def _reset(self) -> None:
        self._ended: OpenSensorError | None = ConnectionLostError("not connected")
        self._frames: deque[bytes] = deque()
        self._busy = False
        self._arrived = asyncio.Event()
        self._taken = asyncio.Event()
        self._status: tuple[int, Mapping[str, Any]] = (0, {})
        self._live: tuple[int, float, Mapping[str, Any]] = (0, 0.0, {})
        self._sent = 0.0

    def __repr__(self) -> str:
        return f"Board(host={self.host!r}, port={self.port}, connected={self.connected})"

    @property
    def connected(self) -> bool:
        return self._ended is None

    @property
    def info(self) -> Info:
        """Who the board is. Known after connect()."""
        if self._info is None:
            raise ConnectionLostError("not connected")
        return self._info

    async def __aenter__(self) -> Self:
        await self.connect()
        return self

    async def __aexit__(self, kind: type[BaseException] | None, error: BaseException | None,
                        trace: TracebackType | None) -> None:
        await self.close()

    async def connect(self) -> Info:
        """Open the session. A wrong token is AuthenticationError, a full board is BusyError."""
        async with self._lock:
            if self.connected:
                raise RuntimeError("this Board already has a session")
            await self._drop()
            reader, writer, hello = await wire.open_lan(self.host, self.port, self._token.reveal(), self.timeout)
            try:
                if hello.proto < wire.PROTOCOL_VERSION:
                    raise UnsupportedProtocolError(
                        f"the board speaks protocol {hello.proto}, this client needs {wire.PROTOCOL_VERSION} or newer. "
                        "Update the firmware")
                info = Info(hello.proto, hello.payload_max, self._document(hello.info_json, "HELLO"))
            except OpenSensorError:
                writer.close()
                raise
            self._reset()
            self._info, self._writer, self._ended = info, writer, None
            self._sent = self._now()
            self._task = asyncio.create_task(self._receive(reader))
            return info

    async def close(self) -> None:
        """End the session cleanly. The board sees a normal close, not an error."""
        graceful = self.connected
        self._end(ConnectionLostError("the session is closed"), hang_up=False)
        if graceful and self._writer is not None and self._task is not None:
            with suppress(OSError, RuntimeError):
                self._writer.write_eof()
                # The board closes its side when it reads the end of the stream.
                await asyncio.wait({self._task}, timeout=CLOSE_S)
        await self._drop()

    async def _drop(self) -> None:
        task, writer, self._task, self._writer = self._task, self._writer, None, None
        if writer is not None:
            writer.close()
        if task is not None:
            task.cancel()
            await asyncio.wait({task})
        if writer is not None:
            with suppress(OSError, TimeoutError):
                async with asyncio.timeout(CLOSE_S):
                    await writer.wait_closed()

    @staticmethod
    def _now() -> float:
        return asyncio.get_running_loop().time()

    def _document(self, data: bytes, what: str) -> Mapping[str, Any]:
        try:
            return MappingProxyType(self._token.clean(parse_object(data, what)))
        except IntegrityError as error:
            raise BadFrameError(str(error)) from None

    # --- receiving -----------------------------------------------------------

    def _end(self, error: OpenSensorError, *, hang_up: bool = True) -> None:
        if self._ended is None:
            self._ended = error
        self._wake()
        self._taken.set()
        if hang_up and self._writer is not None:
            self._writer.close()

    async def _receive(self, reader: asyncio.StreamReader) -> None:
        """Reads every frame, so STATUS and LIVE pushes never pile up on the board."""
        try:
            while True:
                frame = await wire.read_frame(reader)
                if frame[0] == wire.F_BYE:
                    raise wire.LinkClosedByDevice(wire.decode_bye(frame))
                if frame[0] in (wire.F_STATUS, wire.F_LIVE):
                    self._push(frame)
                    continue
                if self._ended is not None:
                    continue  # closing, wait for the end of the stream
                if not self._busy:
                    raise BadFrameError(f"frame 0x{frame[0]:02x} without a request")
                while len(self._frames) >= MAX_WAITING_FRAMES and self._ended is None:
                    self._taken.clear()
                    await self._taken.wait()
                self._frames.append(frame)
                self._wake()
        except OpenSensorError as error:
            self._end(error)
        except (asyncio.IncompleteReadError, OSError):
            self._end(ConnectionLostError("the board closed the session without BYE (reason unknown)"))

    def _push(self, frame: bytes) -> None:
        document = self._document(frame[1:], "STATUS" if frame[0] == wire.F_STATUS else "LIVE")
        if not document:
            return  # {} before the first sample
        if frame[0] == wire.F_STATUS:
            self._status = (self._status[0] + 1, document)
        else:
            self._live = (self._live[0] + 1, self._now(), document)
        self._wake()

    def _wake(self) -> None:
        """Wake every waiter once. A new Event takes the place of the old one."""
        arrived, self._arrived = self._arrived, asyncio.Event()
        arrived.set()

    async def _wait(self, ready: Callable[[], bool]) -> None:
        """Until ready() or the end of the session."""
        while not ready():
            if self._ended is not None:
                raise self._ended
            await self._arrived.wait()

    async def _frame(self, timeout: float) -> bytes:
        async with asyncio.timeout(timeout):
            await self._wait(lambda: bool(self._frames))
        frame = self._frames.popleft()
        self._taken.set()
        return frame

    # --- requests ------------------------------------------------------------

    @asynccontextmanager
    async def _request(self, body: bytes, limit: float | None = None,
                       budget: _Budget | None = None) -> AsyncIterator[None]:
        """Send one request and read its answer inside the block.

        Only a DeviceError leaves the session usable, because it is a whole answer."""
        if body[0] not in READ_ONLY_OPS:
            raise ValueError(f"op 0x{body[0]:02x} is not a read only request")
        packed = wire.pack_frame(body)
        async with self._lock:
            if self._ended is not None or self._writer is None:
                raise self._ended or ConnectionLostError("not connected")
            self._busy = True
            started = self._now()
            allowed = limit or REQUEST_S
            if budget is not None:
                allowed = min(allowed, budget.left)
            try:
                async with asyncio.timeout(allowed):
                    self._writer.write(packed)
                    self._sent = self._now()
                    await self._writer.drain()
                    yield
            except DeviceError:
                raise
            except TimeoutError:
                late = ReplyTimeoutError(f"no complete answer to op 0x{body[0]:02x} in time")
                self._end(late)
                raise late from None
            except OSError:
                self._end(ConnectionLostError("the connection to the board was lost"))
                raise self._ended or ConnectionLostError("the connection was lost") from None
            except BaseException as error:
                self._end(error if isinstance(error, OpenSensorError)
                          else ConnectionLostError("a request was stopped, so the session was closed"))
                raise
            finally:
                self._busy = False
                if budget is not None:
                    budget.left -= self._now() - started

    async def _answer(self, op: int, expected: dict[int, int], timeout: float = NEXT_FRAME_S) -> bytes:
        """The next frame of the answer to `op`. `expected` maps each type to its shortest length."""
        frame = await self._frame(timeout)
        if frame[0] == wire.F_ERROR and len(frame) >= 3:
            if frame[1] != op:
                raise BadFrameError(f"ERROR for op 0x{frame[1]:02x} while op 0x{op:02x} runs")
            raise DeviceError(op, frame[2], self._token.clean(frame[3:].decode("utf-8", "replace"))[:64])
        if len(frame) < expected.get(frame[0], wire.LAN_PAYLOAD_MAX + 1):
            raise BadFrameError(f"unexpected frame 0x{frame[0]:02x} of {len(frame)} bytes for op 0x{op:02x}")
        return frame

    async def status(self) -> Status:
        """The next STATUS that arrives after the request, never one from before it."""
        async with self._request(bytes([wire.OP_STATUS])):
            before = self._status[0]
            async with asyncio.timeout(FIRST_FRAME_S):
                await self._wait(lambda: bool(self._frames) or self._status[0] > before)
            if self._frames:  # STATUS has no answer frame, so this is a refusal
                await self._answer(wire.OP_STATUS, {})
            return Status(self._status[1])

    async def live(self) -> Live:
        """The newest sample, at most 30 s old. Waits when there is none yet."""
        return (await self._live_after(0))[1]

    async def watch(self) -> AsyncIterator[Live]:
        """Each new sample, about every 10 s. A slow caller gets the newest and skips older ones."""
        count = 0
        while True:
            count, live = await self._live_after(count)
            yield live

    async def _live_after(self, count: int) -> tuple[int, Live]:
        if self._ended is None and self._now() - self._sent > KEEP_ALIVE_S:
            await self.status()

        def fresh() -> bool:
            return self._live[0] > count and self._now() - self._live[1] <= LIVE_MAX_AGE_S

        if self._ended is not None:
            raise self._ended
        try:
            async with asyncio.timeout(LIVE_WAIT_S):
                await self._wait(fresh)
        except TimeoutError:
            late = ReplyTimeoutError(f"no LIVE sample within {LIVE_WAIT_S:g} s")
            self._end(late)
            raise late from None
        return self._live[0], Live(self._live[2])

    async def template(self, *, sha256: str | None = None) -> Template:
        """The board template, checked against the hash prefix in HELLO.

        Pass the full `sha256` when you know it, for example from the published
        list. The template stays the same until `info.template_prefix` changes."""
        data = bytearray()
        total: int | None = None
        budget: _Budget | None = None
        restarted = False
        while total is None or len(data) < total:
            offset = len(data)
            request = wire.encode_get_descriptor(offset, wire.LAN_PAYLOAD_MAX - wire.DESCRIPTOR_HEADER)
            async with self._request(request, budget=budget):
                expected = {wire.F_DESCRIPTOR_CHUNK: wire.DESCRIPTOR_HEADER + 1}
                frame = await self._answer(wire.OP_GET_DESCRIPTOR, expected, FIRST_FRAME_S)
                size, got = struct.unpack_from("<II", frame, 1)
                if got != offset or size > MAX_TEMPLATE_BYTES or offset + len(frame) - wire.DESCRIPTOR_HEADER > size:
                    raise BadFrameError(f"template chunk at {got} of {size} bytes does not fit the request at {offset}")
            if total not in (None, size):
                if restarted:
                    raise IntegrityError("the template changed twice during the download")
                restarted, total = True, None
                data.clear()
                continue
            if total is None:
                total, budget = size, self._budget(size)
            data += frame[wire.DESCRIPTOR_HEADER:]
        digest = hashlib.sha256(data).hexdigest()
        prefix = self.info.template_prefix
        if prefix is None or len(prefix) != 16 or not digest.startswith(prefix):
            raise IntegrityError(f"template sha256 {digest} does not match the prefix in HELLO")
        if sha256 is not None and digest != sha256.lower():
            raise IntegrityError(f"template sha256 {digest} is not the expected one")
        template = Template(bytes(data))
        document = json.dumps(dict(template.raw), ensure_ascii=False)
        if self._token.clean(document) != document:
            raise IntegrityError("the template repeats the LAN token")
        return template

    def _budget(self, size: int) -> _Budget:
        return _Budget(TRANSFER_S + size / self.min_speed)

    async def list(self) -> Listing:
        """Every finished file on the board. Do not call it often, see docs/shared/client.md."""
        files: dict[str, ListedFile] = {}
        async with self._request(bytes([wire.OP_LIST]), LIST_S):
            timeout = FIRST_FRAME_S
            while True:
                frame = await self._answer(wire.OP_LIST, {wire.F_FILE: 6, wire.F_LIST_END: 1}, timeout)
                timeout = NEXT_FRAME_S
                if frame[0] == wire.F_LIST_END:
                    end = wire.decode_list_end(frame)
                    if end.count != len(files):
                        raise BadFrameError(f"LIST_END count {end.count} != {len(files)} received files")
                    return Listing(tuple(files.values()), end.partials, end.sd_kib, end.sd_used_kib)
                try:
                    name = check_name(self._token.clean(frame[5:].decode("ascii")))
                except ValueError:
                    raise BadFrameError("LIST sent an unsafe file name") from None
                if name in files or len(files) >= MAX_LISTED_FILES:
                    raise BadFrameError("LIST sent a name twice or too many files")
                files[name] = ListedFile(name, struct.unpack_from("<I", frame, 1)[0])

    async def fetch(self, file: str | ListedFile, *, sha256: str | None = None,
                    partial: Partial | None = None) -> FetchedFile:
        """One whole file, checked.

        Size, CRC-32 and format are always checked. SHA-256 is checked against
        `sha256`, or against the STAC Item beside a dated Parquet file. Pass a
        Partial to keep the bytes of a broken transfer, then fetch again with
        the same one on a new session."""
        name = check_name(file.name if isinstance(file, ListedFile) else file)
        if not name.endswith((".parquet", ".json")):
            raise ValueError("a board serves .parquet files and their .json Items")
        if sha256 is not None and not _HEX64.fullmatch(sha256.lower()):
            raise ValueError("sha256 is 64 hex characters")
        # The board keeps one open file per session, so one transfer at a time.
        async with self._file_lock:
            if sha256 is None and _DATED.fullmatch(name):
                sha256 = await self._item_sha256(name)
            return await self._transfer(name, sha256, partial if partial is not None else Partial())

    async def _item_sha256(self, name: str) -> str | None:
        """The SHA-256 the STAC Item states for a Parquet file. None without an Item."""
        item_name = name.removesuffix(".parquet") + ".json"
        try:
            item = await self._transfer(item_name, None, Partial())
        except DeviceError as error:
            if error.op == wire.OP_OPEN and error.code == wire.ERR_NOT_FINALIZED:
                return None
            raise
        try:
            checksum = parse_object(item.data, "STAC Item")["assets"]["data"]["file:checksum"]
            # A multihash, 0x12 for SHA-256 and 0x20 for 32 bytes.
            if checksum[:4] == "1220" and _HEX64.fullmatch(checksum[4:]):
                return str(checksum[4:])
        except (KeyError, TypeError):
            pass
        raise IntegrityError(f"the STAC Item of {name} states no SHA-256")

    async def _transfer(self, name: str, sha256: str | None, partial: Partial) -> FetchedFile:
        handle, size, crc32 = await self._open(name)
        try:
            is_item = name.endswith(".json")
            low, high = ((wire.MIN_SIDECAR_BYTES, wire.MAX_SIDECAR_BYTES) if is_item
                         else (wire.MIN_PARQUET_BYTES, wire.MAX_PARQUET_BYTES))
            if not low <= size <= high:
                raise IntegrityError(f"the board declares {size} bytes for {name}, allowed are {low} to {high}")
            partial.start(name, size, crc32)
            window = _int(self.info.raw, "max_read") or 4096
            budget = self._budget(size - len(partial.data))
            while len(partial.data) < size:
                await self._read(handle, partial, min(max(window, 1), wire.MAX_READ, size - len(partial.data)), budget)
        finally:
            if self.connected:
                await self._close_file(handle)
        data = bytes(partial.data)
        digest = hashlib.sha256(data).hexdigest()
        head, tail = (b"{", b"}") if is_item else (b"PAR1", b"PAR1")
        problem = ("CRC-32" if binascii.crc32(data) != crc32
                   else "format" if not (data.startswith(head) and data.endswith(tail))
                   else "SHA-256" if sha256 is not None and digest != sha256.lower() else None)
        if problem:
            partial.data.clear()
            raise IntegrityError(f"{name} fails its {problem} check")
        return FetchedFile(name, data, crc32, digest, sha256 is not None)

    async def _open(self, name: str) -> tuple[int, int, int]:
        async with self._request(bytes([wire.OP_OPEN]) + name.encode("ascii")):
            frame = await self._answer(wire.OP_OPEN, {wire.F_OPENED: 11}, OPEN_FIRST_FRAME_S)
            if frame[11:] != name.encode("ascii"):
                raise BadFrameError("OPENED names another file")
            handle, size, crc32 = struct.unpack_from("<HII", frame, 1)
            return handle, size, crc32

    async def _read(self, handle: int, partial: Partial, length: int, budget: _Budget) -> None:
        """One READ window, added to `partial` chunk by chunk."""
        start = len(partial.data)
        expected = {wire.F_CHUNK: wire.CHUNK_HEADER + 1, wire.F_READ_END: 8}
        async with self._request(wire.encode_read(handle, start, length), budget=budget):
            timeout = FIRST_FRAME_S
            while True:
                frame = await self._answer(wire.OP_READ, expected, timeout)
                timeout = NEXT_FRAME_S
                got_handle, offset = struct.unpack_from("<HI", frame, 1)
                if got_handle != handle or offset != len(partial.data):
                    raise BadFrameError(f"READ answer for handle {got_handle} at {offset}, "
                                        f"expected {handle} at {len(partial.data)}")
                if frame[0] == wire.F_READ_END:
                    if frame[7]:
                        raise DeviceError(wire.OP_READ, frame[7])
                    if offset == start:
                        raise BadFrameError("empty READ window before the end of the file")
                    return
                if offset + len(frame) - wire.CHUNK_HEADER > start + length:
                    raise BadFrameError(f"CHUNK runs past the {length} byte window at {start}")
                partial.data += frame[wire.CHUNK_HEADER:]

    async def _close_file(self, handle: int) -> None:
        with suppress(DeviceError):  # the board already dropped the handle
            async with self._request(wire.encode_close(handle)):
                await self._answer(wire.OP_CLOSE, {wire.F_CLOSED: 3}, FIRST_FRAME_S)
