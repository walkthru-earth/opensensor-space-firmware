"""Ask the network which boards say they are there, for scripts.

This module never connects and never sees a token. What it returns are
candidates, because any device can send the same answer.

A board announces `_ossync._tcp.local.` while it is on Wi-Fi and LAN sync is
on. A program that already has an mDNS service, such as Home Assistant, uses
that one instead of this module.
"""
from __future__ import annotations

import asyncio
from collections.abc import Iterator
from dataclasses import dataclass
import hashlib
import socket
import struct

SERVICE = "_ossync._tcp.local"
MDNS_GROUP, MDNS_PORT = "224.0.0.251", 5353
_PTR, _TXT, _SRV, _IN = 12, 16, 33, 1
_MAX_RECORDS, _MAX_BOARDS = 64, 256


@dataclass(frozen=True)
class FoundBoard:
    """A candidate. Any device can claim every part of it, `thing_hash` included.

    `host` is the address the answer came from. Check it another way before
    you give it to Board, because Board sends the token there."""

    name: str
    host: str
    port: int
    proto: str | None
    thing_hash: str | None
    firmware: str | None


def thing_hash(thing: str) -> str:
    """The short hash a board announces for its Thing id."""
    return hashlib.sha256(b"opensensor-mdns-thing-v1" + thing.encode("ascii")).hexdigest()[:8]


def _query() -> bytes:
    labels = b"".join(bytes([len(part)]) + part.encode("ascii") for part in SERVICE.split("."))
    return struct.pack(">6H", 0, 0, 1, 0, 0, 0) + labels + b"\0" + struct.pack(">HH", _PTR, _IN)


def _name(packet: bytes, at: int) -> tuple[list[str], int]:
    """Labels of a DNS name and the offset after it. Pointers must go backwards, so it always ends."""
    labels: list[str] = []
    after: int | None = None
    limit = at
    while packet[at]:
        size = packet[at]
        if size >= 0xC0:
            target = (size & 0x3F) << 8 | packet[at + 1]
            if target >= limit:
                raise ValueError("bad name pointer")
            after = at + 2 if after is None else after
            at = limit = target
        elif size < 0x40 and at + 1 + size <= len(packet) and len(labels) < 32:
            labels.append(packet[at + 1:at + 1 + size].decode("utf-8", "replace"))
            at += 1 + size
        else:
            raise ValueError("bad name")
    return labels, at + 1 if after is None else after


def _records(packet: bytes) -> Iterator[tuple[list[str], int, int, int]]:
    """Owner, type, data offset and data length of every record."""
    _, flags, questions, *counts = struct.unpack_from(">6H", packet)
    if not flags & 0x8000 or questions > _MAX_RECORDS or sum(counts) > _MAX_RECORDS:
        raise ValueError("not an answer")
    at = 12
    for _ in range(questions):
        at = _name(packet, at)[1] + 4
    for _ in range(sum(counts)):
        owner, at = _name(packet, at)
        kind, _, _, length = struct.unpack_from(">HHIH", packet, at)
        at += 10
        if at + length > len(packet):
            raise ValueError("record past the packet")
        yield owner, kind, at, length
        at += length


def parse_answer(packet: bytes, sender: str) -> list[FoundBoard]:
    """The boards in one mDNS answer. A broken packet gives none."""
    services: dict[str, int] = {}
    texts: dict[str, dict[str, str]] = {}
    try:
        for owner, kind, at, length in _records(packet):
            if len(owner) != 4 or ".".join(owner[1:]).lower() != SERVICE:
                continue
            elif kind == _SRV:
                services[owner[0]] = struct.unpack_from(">H", packet, at + 4)[0]
            elif kind == _TXT:
                texts[owner[0]] = {}
                end = at + length
                while at < end:
                    item = packet[at + 1:min(at + 1 + packet[at], end)]
                    key, _, value = item.decode("utf-8", "replace").partition("=")
                    texts[owner[0]][key] = value
                    at += 1 + packet[at]
    except (ValueError, IndexError, struct.error):
        return []
    return [FoundBoard(name=name, host=sender, port=port,
                       proto=texts.get(name, {}).get("proto"), thing_hash=texts.get(name, {}).get("thash"),
                       firmware=texts.get(name, {}).get("fw"))
            for name, port in services.items() if port]


class _Answers(asyncio.DatagramProtocol):
    def __init__(self) -> None:
        self.found: dict[tuple[str, str], FoundBoard] = {}

    def datagram_received(self, data: bytes, addr: tuple[str | int, ...]) -> None:
        for board in parse_answer(data, str(addr[0])):
            if len(self.found) < _MAX_BOARDS:
                self.found[board.name, board.host] = board


async def discover(seconds: float = 3.0) -> list[FoundBoard]:
    """The candidates that answer within `seconds`, on the default network interface.

    It never connects to one. See FoundBoard."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.setblocking(False)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
        sock.bind(("", 0))
        transport, answers = await asyncio.get_running_loop().create_datagram_endpoint(_Answers, sock=sock)
    except BaseException:
        sock.close()
        raise
    try:
        for _ in range(2):  # a lost packet costs one question
            transport.sendto(_query(), (MDNS_GROUP, MDNS_PORT))
            await asyncio.sleep(seconds / 2)
    finally:
        transport.close()
    return sorted(answers.found.values(), key=lambda board: (board.name, board.host))
