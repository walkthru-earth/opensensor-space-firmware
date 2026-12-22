# Read a board from Python

[Router](../README.md) · [Integrating](integrating.md) · For a developer who
sees OpenSensor for the first time. Checked against the code on 2026-12-22.
Tried on one CoreS3 on one network on that day, see the
[trial](https://github.com/walkthru-earth/opensensor-space-firmware/pull/320#issuecomment-7941528500)
and its
[discovery part](https://github.com/walkthru-earth/opensensor-space-firmware/pull/320#issuecomment-7942265550).
No other board has a record of live values or files with it.

An OpenSensor board measures every 10 seconds and keeps its data in Parquet
files. When it is on your Wi-Fi you can read the newest values and copy the
files. The package [`tools/opensensor_client`](../../tools/opensensor_client/)
does that with Python 3.13 or newer and nothing else to install.

**Treat the LAN token like a password.** This client only reads, but that is a
promise of the client and not of the token. Anyone who holds the token can
also change settings, restart the board and replace its firmware.

**The token is the first thing sent, in clear text.** Whatever answers at the
address you give gets it, and so does anyone who can listen on that network.
Use it only on a network you trust, and only with an address you
[checked](#find-the-address).

## Print PM2.5

You need [the token](#get-the-token) in a file and
[the address](#find-the-address) of your board. Clone this repo,
[set up pixi](development.md) and save this in the repo folder as `mine.py`.
Change `HOST` and `TOKEN_FILE`. Keep the token file outside the repo.

```python
import asyncio
from pathlib import Path

from opensensor_client import Board

HOST = "192.168.1.42"
TOKEN_FILE = Path.home() / "lan-token.txt"
PM25 = "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/"


async def main():
    async with Board(HOST, TOKEN_FILE.read_text()) as board:
        template = await board.template()
        live = await board.live()
    for reading in template.readings(live.values, PM25):
        print(reading.field.sensor, reading.value, reading.field.unit, reading.state)


asyncio.run(main())
```

Run it from the repo folder. `PYTHONPATH` tells Python where the package is.

```sh
PYTHONPATH=tools pixi run python mine.py
```

The same program is ready to use in the repo.

```sh
pixi run python tools/examples/read_pm25.py <board address> <token file>
```

Each board has its own column names. The **template** is a JSON document
inside the board that gives every value a property, a unit, a sensor and the
rule that makes it valid. Ask for the property and the same code works on
every board. A board with three particle sensors gives three readings.

`reading.value` is a number only when `reading.state` is `ok`. Otherwise it is
`None`, never zero.

| State | Meaning |
| --- | --- |
| `null` | The board has no usable value now, for example while a sensor warms up |
| `invalid` | The sensor status says this value does not count |
| `range` | Outside what the sensor can measure |
| `absent` | This board does not send the value live. Look in its files |
| `unknown` | The template has a rule that the live values cannot check |

The published [templates](templates/README.md) list the properties.

The board names its template with the first 16 digits of a SHA-256. That finds
transfer damage, but it does not prove which template you got. To prove it,
take the full SHA-256 from [`templates/index.json`](templates/index.json) and
pass it as `board.template(sha256=...)`.

## Get the token

1. Put the board on Wi-Fi with the phone app.
2. On a computer with Bluetooth, clone this repo and
   [set up pixi](development.md). ESP-IDF is not needed.
3. Near the board, run `pixi run ble-sync token --save <file>`. Your computer
   asks for the six digit code on the board's screen. A board with no screen
   uses its own fixed code, see [pairing](ble-sync-protocol.md#pairing-modes).

The file is readable by your user only. Keep it out of git, logs and
messages. `pixi run ble-sync set lan.rotate_token=1` makes a new token and
ends the use of the old one for everyone, phones included.

This is not a good way for an ordinary owner. The gaps are listed
[below](#known-gaps).

## Find the address

Get the address in a way that another device on the network cannot fake.

- In the phone app, connect to the board over Bluetooth and set the detail
  level to Detailed. The Wi-Fi card then shows the IP address.
- Or run `pixi run ble-sync config` near the board. It uses Bluetooth and
  the six digit code. The address is `ip` under `wifi`.

Then reserve that address for the board in your router. Otherwise the router
can give it to another device later, and your program would send the token
there.

You can also ask the network which boards say they are there.

```python
import asyncio

from opensensor_client import discover


async def main():
    print("Asking for about half a minute")
    for found in await discover():
        print(found.name, found.host, found.port, found.thing_hash)


asyncio.run(main())
```

These are candidates and nothing more. **Any device can claim to be a board.**
`discover()` never connects and never sends the token, that step is yours.

- `thing_hash(<Thing id>)` helps to choose between your own boards. A match
  proves nothing, because every board sends its hash openly and any device can
  copy it.
- `board.info.thing` is known only after the token was sent, so it is too late
  as a check.

**The address is the sure way. When nothing is found, use it.** An empty list
does not mean that no board is there. In the trial 17 of 20 calls found both
boards and 3 found none. The question goes to all devices at once, and there
it often got no answer. The same question sent straight to the address of the
board was answered 100 times of 100. The trial did not look for the place where
the others got lost.

- The board must be on Wi-Fi with LAN sync on, and on the same network as your
  computer.
- `discover()` asks six times in 33 seconds. Run it again if it finds nothing.
- `discover(first=True)` stops at the first answer.
- It asks on the default network interface only, so a VPN can get in the way.

## Copy files

This copies the newest dated file into the folder `copies`. It writes to a
temporary name first, so a stopped program leaves no half file under the real
name. A new board has no finished file yet, and the program then says so.

```python
import asyncio
from pathlib import Path

from opensensor_client import Board, ConnectionLostError, Partial

HOST = "192.168.1.42"
TOKEN_FILE = Path.home() / "lan-token.txt"


async def main():
    board = Board(HOST, TOKEN_FILE.read_text())
    async with board:
        listing = await board.list()
        folder = f"thing={board.info.thing}/year="
        names = [file.name for file in listing.files if file.name.startswith(folder)]
        name = max((name for name in names if name.endswith(".parquet")), default=None)
        if name is None:
            print("The board has no finished file yet, try again later")
            return
        partial = Partial()
        try:
            file = await board.fetch(name, partial=partial)
        except ConnectionLostError:
            await board.connect()
            file = await board.fetch(name, partial=partial)
    target = Path("copies") / file.name
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.with_suffix(".part")
    temporary.write_bytes(file.data)
    temporary.replace(target)
    print(target, len(file.data), file.sha256_checked)


asyncio.run(main())
```

`file.data` holds the bytes. Each file is at most 1 MiB, so it is kept in
memory and you decide where to store it. Names are checked and stay inside the
folder you join them to.

- Size, CRC-32 and file format are always checked.
- The board does not send a SHA-256 itself. It keeps a STAC Item, a small
  `.json` file, beside most Parquet files, and the client compares the SHA-256
  in it. `file.sha256_checked` is `False` for a file without one. You can also
  pass `sha256=` yourself.
- When the link breaks, call `connect()` and then `fetch` again with the same
  `Partial`. It goes on from the last byte if the file is still the same.

## Errors

All are `OpenSensorError`.

| Error | What to do |
| --- | --- |
| `AuthenticationError` | The token is wrong or was replaced. Ask for a new one, a retry cannot help |
| `CannotConnectError` | The board is off, away or on another network. Try later |
| `BusyError` | No free place on the board. Wait at least 5 seconds |
| `ConnectionLostError` | The session ended. `LinkClosedByDevice` adds the reason, `ReplyTimeoutError` means no answer in time |
| `DeviceError` | The board refused one request, see `code` and `name`. The session still works. Code 7 is busy, try later |
| `IntegrityError` | A file or template arrived damaged. Nothing of it is returned |
| `UnsupportedProtocolError` | The firmware is too old |
| `BadFrameError` | The answer breaks the contract. Please open an issue |

## Be a good guest

- **Sessions.** A board has three LAN places, shared with phones, and a new
  client never pushes another one out. One `Board` is one session and sends
  one request at a time. Use one per board.
- **Battery.** The board keeps Wi-Fi and its processor at full speed while a
  client is connected. For a value every few minutes, connect, read and
  close. For every sample use `async for live in board.watch()`, which also
  keeps the session alive.
- **Listing.** A full `list()` walks the whole card. It also turns off the
  Bluetooth hint that wakes a phone for new files. The phone still collects
  them at its next regular run, about every 15 minutes on Android. Do not
  list more than you need.
- **Limits.** Every call ends. A value waits at most 35 seconds and a list 10
  minutes. The data of one file or template gets 60 seconds plus its size at
  2 KiB per second, so about 10 minutes for the largest file. Set `Board(..., min_speed=...)`
  in bytes per second for a slower or a stricter limit. A late or cancelled
  request ends the session. Nothing is retried behind your back.
- **Text from a board.** A board has seen your token, so the client removes
  the token from every text a board sends before it can reach an error or a
  log. File contents stay as they are.

Recording has priority on the board. It keeps taking samples during a
transfer.

## For a Home Assistant integration

None exists yet. The package follows the
[library guide](https://contributors.home-assistant.io/core/integrations/api-library/)
and the rules for an
[async](https://contributors.home-assistant.io/core/quality-scale/async-dependency/)
and [typed](https://contributors.home-assistant.io/core/quality-scale/strict-typing/)
library, read on 2026-12-22. `AuthenticationError` starts a new login and
`CannotConnectError` a later retry. `info.thing` is the unique id. Home
Assistant finds boards with its own mDNS service, so `discover()` is for
scripts.

## Known gaps

| Gap | Effect |
| --- | --- |
| The token comes only from `ble-sync` in this repo | An owner needs a computer with Bluetooth. The phone app holds a token but never shows it |
| The token goes out first and in clear text | A false board or a listener gets a token that can change the board. A login that proves both sides is not built |
| There is no read only token | A home server that only reads still holds a key that can replace the firmware |
| `list()` turns off the new files hint | A phone may collect new files later than it would |
| Not a package yet | The name, the repository and the licence are open. Home Assistant core needs an [OSI approved licence](https://contributors.home-assistant.io/core/quality-scale/dependency-transparency/), and this repo is CC BY 4.0 |
| Only `LIST` | A gateway with a large card would gain from `LIST_SINCE`, which `ble-sync` has |

The wire contract is [LAN transport](ble-sync-protocol.md#lan-transport-v3).
`pixi run client-test` runs the client and every Python block of this page
against a fake board.
