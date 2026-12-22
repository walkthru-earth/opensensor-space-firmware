"""Print PM2.5 from any OpenSensor board on your network.

  pixi run python tools/examples/read_pm25.py <board address> <LAN token file>

The token goes to that address in clear text, so take the address from the
phone app or from Bluetooth, as the guide says.

The board's template says which value is PM2.5, so the same lines work for
every board and sensor. The guide is docs/shared/client.md.
"""
import asyncio
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # not needed once the client is a package
from opensensor_client import Board  # noqa: E402

PM25 = "http://vocab.nerc.ac.uk/collection/P07/current/YUDG9DXK/"


async def main(host: str, token_file: str) -> None:
    async with Board(host, Path(token_file).read_text()) as board:
        template = await board.template()
        live = await board.live()
    for reading in template.readings(live.values, PM25):
        value = "no value" if reading.value is None else f"{reading.value:g} {reading.field.unit}"
        print(f"PM2.5 from {reading.field.sensor}: {value} ({reading.state})")


if __name__ == "__main__":
    asyncio.run(main(*sys.argv[1:]))
