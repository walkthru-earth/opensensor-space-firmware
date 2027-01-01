# opensensor-space-firmware

OpenSensor firmware is native ESP-IDF firmware for ESP32-S3 Things. A Thing
samples its sensors every 10 seconds, writes immutable Parquet files straight to
its microSD card and syncs them to a phone or laptop over BLE or the local
network, with no internet needed. A Thing can also upload its files to a
bucket its owner picks, which is off by default. The firmware is board and sensor neutral.
Each board app plugs its sensors in through logger hooks and a field
dictionary, and reuses the shared components in
[`firmware/common/`](firmware/common/README.md). Air quality is sensor set 1,
the first set of measurements the boards ship with.

## Status

This table is the single source of truth for board versions. Other docs link
here instead of repeating them. `pixi run version-drift` fails when this table
or a current doc that still repeats a version disagrees with the code.

| Board app | Firmware | Schema and dictionary | Columns | Sensor set 1 | Hardware evidence |
| --- | --- | --- | --- | --- | --- |
| [M5Stack CoreS3](firmware/esp-idf-cores3/README.md) | v6.51 | `cores3-telemetry-v7`, `cores3-telemetry-v10` | 38 | Optional M134 (PMSA003), onboard IMU, light, RTC and power | 60 minutes of rows and uploads on v6.49 on 2026-12-30. 60 clean starts on v6.45 on 2026-12-22. [Bench record](docs/boards/m5stack-cores3/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) |
| [ELECROW CrowPanel ESP32-S3 4.2" E-paper v1.2](firmware/esp-idf-crowpanel-epaper/README.md) | v0.21 | `crowpanel-epaper-telemetry-v2`, `crowpanel-epaper-telemetry-v3` | 16 | SEN63C PM, temperature, humidity and CO2, e-paper dashboard | One start with readings on v0.2 on 2026-11-21, watched for 75 seconds. Nothing newer. [Bench record](docs/boards/elecrow-crowpanel-epaper-42/bench-verified.md#fixed-digit-slots-2026-11-21) |
| [Waveshare ESP32-S3-ePaper-3.97](docs/boards/waveshare-esp32-s3-epaper-397/README.md) | v0.21 | `waveshare-epaper-397-telemetry-v2`, `waveshare-epaper-397-telemetry-v3` | 16 | SEN63C PM, temperature, humidity and CO2, shared e-paper UI (built, not bench verified), IMU Auto rotation | 90 minutes of rows and uploads on v0.19 on 2026-12-30. 60 clean starts on v0.15 on 2026-12-22. [Bench record](docs/boards/waveshare-esp32-s3-epaper-397/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) |
| [Waveshare ESP32-S3-SIM7670G-4G V2](firmware/esp-idf-waveshare-sim7670g/README.md) | v2.45 | `waveshare-sim7670g-telemetry-v8`, `waveshare-sim7670g-telemetry-v11` | 50 | PMS5003T with temperature and humidity, MAX17048 battery gauge, optional SEN63C and SPS30 (not bench checked yet) | LAN OTA from v0.1.0, two full quarter hours of rows, uploads to a local test store and one short GNSS try on v2.44 on 2027-01-01. 60 clean starts on v2.39 on 2026-12-22. [Bench record](docs/boards/waveshare-esp32-s3-sim7670g/bench-verified.md#release-code-of-v020-2027-01-01) |

Phone transfers, endurance and power-cut durability remain unqualified on every
board. The firmware proves on-device Parquet is feasible, not that it is
production durable. See [security hardening](docs/shared/security-hardening.md)
for the open limits.

## Quick start

```sh
pixi install
pixi run idf-setup
pixi run cores3-build
pixi run waveshare-build              # logger
pixi run waveshare-build diagnostic   # UART and read-only TF fixture
pixi run crowpanel-build              # CrowPanel e-paper with the SEN63C
pixi run epaper397-build              # Waveshare ePaper-3.97 with the SEN63C
pixi run gate                         # host gate, the same one CI runs
```

A board with its factory firmware starts with the
[first flash page](docs/shared/first-flash.md). It needs no source build. The
files are in [release v0.2.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.2.0).
No board is bench proven for that path yet.

Before any physical flash write, follow the
[flash checklist in AGENTS.md](AGENTS.md#before-any-physical-flash-write) on the
exact board and checked serial port. Port names and access on Linux are in
[serial ports](docs/shared/development.md#serial-ports-on-macos-and-linux). The
[development guide](docs/shared/development.md) covers the toolchain, the flash
tasks and every gate.

## Where to read next

- [Integrating](docs/shared/integrating.md) is the entry guide for people
  outside this repo. It covers using the data, joining with a supported board,
  adding a sensor or board, and writing another client.
- [AGENTS.md](AGENTS.md) is the entry point for people and coding agents.
- [Documentation router](docs/README.md) explains Things, board apps and sensor
  sets, and routes to every shared contract and board reference.
- [Board porting](docs/shared/board-porting.md) shows how a new board plugs in
  its sensors.
- [Telemetry pipeline](docs/shared/telemetry-pipeline.md) covers sampling,
  nulls, Parquet, rotation, Hive paths and offline capacity.
- [Sync protocol](docs/shared/ble-sync-protocol.md) is the BLE and LAN wire
  contract.
- [Time and location](docs/shared/time-and-location.md) covers router and local
  NTP, RTC anchors and private H3 location.
- [Product notes](product/) hold proposals such as the mobile app and board
  options. They are not implemented features.

## License and attribution

Our work is licensed under [CC BY 4.0](LICENSE), like other Walkthru.Earth
repositories. Third-party code keeps its own license and notices. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and ship it with any firmware
binary you distribute.

**If you use any of this work, you must credit us visibly**, for example in
your README, documentation, about screen or paper. A buried source comment does
not count. State what you changed. Attribution does not imply we endorse your
project. Use at least the credit line below.

> Based on [walkthru-earth/opensensor-space-firmware](https://github.com/walkthru-earth/opensensor-space-firmware)
> by Walkthru.Earth, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).

To cite it in a paper, use [CITATION.cff](CITATION.cff). GitHub shows it as
APA and BibTeX under "Cite this repository".
