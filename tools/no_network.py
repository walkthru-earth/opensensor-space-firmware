"""Stop a test that reaches for the network (#338).

Inside no_network() a name lookup or a connection through the Python socket
module fails and names the host. It does not cover a child process, nor C++
code that opens its own connections, such as DuckDB.
"""

from __future__ import annotations

from collections.abc import Iterator
from contextlib import contextmanager
import socket
from unittest import mock


@contextmanager
def no_network() -> Iterator[None]:
    def lookup(host, *_, **__):
        raise AssertionError(f"this test must not use the network, it looked up {host}")

    def connect(_, address):
        raise AssertionError(f"this test must not use the network, it connected to {address}")

    with (mock.patch.object(socket, "getaddrinfo", lookup), mock.patch.object(socket.socket, "connect", connect),
          mock.patch.object(socket.socket, "connect_ex", connect)):
        yield
