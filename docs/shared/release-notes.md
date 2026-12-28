# Release notes of the next release

> Draft. The version number is not chosen, and nothing is released yet. The
> text assumes that version 0.2.0 of the spec is merged. Its links are full
> addresses, because the text goes to the release page on GitHub. The steps are in
> [Cutting a release](development.md#cutting-a-release).

This is the first public release of the OpenSensor firmware. It turns a small
ESP32-S3 board into an air quality sensor that keeps its own data.

- A reading every 10 seconds, saved as Parquet files that DuckDB, Python and
  most data tools open directly.
- It works without internet. The files stay on the microSD card, and a phone or
  a laptop copies them over Bluetooth or your own network.
- If you want to publish, the board can upload to a store that you choose. This
  is off until you turn it on.
- The position it stores is a cell of about 0.7 square kilometres, never
  the exact place.

## Which boards

| Board | Sensor | What we have seen on a real board |
| --- | --- | --- |
| M5Stack CoreS3 | PMSA003, optional | Readings, files and uploads in short runs |
| Waveshare ESP32-S3-ePaper-3.97 | SEN63C | Readings, files and uploads in short runs |
| Waveshare ESP32-S3-SIM7670G-4G V2 | PMS5003T | It starts. No stored readings with a recent version |
| ELECROW CrowPanel 4.2" E-paper | SEN63C | Not tested with a recent version |

The exact versions and the test records are in the
[status table](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/README.md#status).

## Install it

**Your board still has its factory firmware.** Take the file that ends in
`.first-flash.hex` and follow [First flash](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/first-flash.md). It erases the
whole board. The command makes a full backup first. Nobody has tried this path
on a real board yet, so keep that backup.

**Your board already runs OpenSensor.** Never use the first flash file. It would
erase your settings and the identity of your sensor. Update it with the flash
task of your board, which keeps them, see its [board page](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/README.md#boards).

Your board needs the correct time and a finished setup before it stores
anything. The setup is done in the
[phone app](https://github.com/walkthru-earth/opensensor-space-mobile#readme).

## If your sensor is in the public registry

This version writes files by version 0.2.0 of the spec. The registry checks one
version at a time and marks a sensor whose newest files have the other one. So
both have to move together.

1. Update every sensor right after the daily check of the registry, which runs at
   02:41 UTC.
2. Wait at least 6 hours, until each sensor has uploaded new files. The registry
   reads the newest 24 files of a sensor, which is about 6 hours.
3. The registry then moves to version 0.2.0 before its next daily check. Nothing
   is merged into its list of sensors between step 1 and this one.

Files that are in a store already stay as they are.

## Good to know

- Air quality values come from low cost sensors and are not calibrated.
- Long runs, phone transfers and a loss of power are not fully tested.
- The board does not check who made a firmware file, and it does not go back to
  the old version by itself when a new one fails. Install only files from this
  page.
- Use the local network connection only in a network you trust, since it is not
  encrypted. More is in [Security hardening](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/security-hardening.md).

## The files

Each name starts with the board, such as `opensensor_cores3-bringup`, and then the
version.

| File | What it is for |
| --- | --- |
| `.first-flash.hex` and its `.sha256` | The first install on a factory board |
| `.bin` | The app alone, for a board that runs OpenSensor already |
| `.spdx.json` | The list of the software inside |
| `.identity.json` | The names and versions the image reports |
| `SHA256SUMS` | The checksum of every file |

The firmware is CC BY 4.0, Copyright Walkthru.Earth. Third party parts keep
their own licenses, see
[THIRD_PARTY_NOTICES.md](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/THIRD_PARTY_NOTICES.md).
