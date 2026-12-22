"""Read live values and copy files from an OpenSensor board on your network.

    from opensensor_client import Board

    async with Board("192.0.2.10", token) as board:
        template = await board.template()
        live = await board.live()

Read only. It sends no request that changes a board. The guide is
docs/shared/client.md in opensensor-space-firmware. Standard library only,
and the import does no work.
"""
from .client import Board, FetchedFile, Info, ListedFile, Listing, Live, Partial, Status
from .discovery import FoundBoard, discover, thing_hash
from .template import Field, Reading, Template
from .wire import (
    AuthenticationError,
    BadFrameError,
    BusyError,
    CannotConnectError,
    ConnectionLostError,
    DeviceError,
    IntegrityError,
    LinkClosedByDevice,
    OpenSensorError,
    ReplyTimeoutError,
    UnsupportedProtocolError,
)

__all__ = [
    "AuthenticationError",
    "BadFrameError",
    "Board",
    "BusyError",
    "CannotConnectError",
    "ConnectionLostError",
    "DeviceError",
    "FetchedFile",
    "Field",
    "FoundBoard",
    "Info",
    "IntegrityError",
    "LinkClosedByDevice",
    "ListedFile",
    "Listing",
    "Live",
    "OpenSensorError",
    "Partial",
    "Reading",
    "ReplyTimeoutError",
    "Status",
    "Template",
    "UnsupportedProtocolError",
    "discover",
    "thing_hash",
]
