# Release notes of the next release

> Draft. Nothing is released yet. The text assumes that version 0.2.0 of the
> spec is published. Its links are full addresses, because the text goes to the
> release page on GitHub. The steps are in
> [Cutting a release](development.md#cutting-a-release).
>
> A place marked **OPEN** waits for a decision or a fact. Fill in or remove each
> one before the text goes out. The version number is open too, it is the tag and
> not in the text.

This is the first public release of the OpenSensor firmware. It turns a small
ESP32-S3 board into an air quality sensor that keeps its own data.

- A reading every 10 seconds, saved as Parquet files that DuckDB, Python and
  most data tools open directly.
- It works without internet. The files stay on the microSD card, and a phone or
  a laptop copies them over Bluetooth or your own network.
- If you want to publish, the board can upload to online storage. This is off
  until you turn it on. From a real board we have tried
  [Source Cooperative](https://source.coop) only. Amazon S3, other S3 stores,
  Google Cloud Storage and Azure are built in, but tested on a computer only. See
  [Upload providers](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/upload-providers.md).
- The position it stores is a cell of about 0.7 square kilometres, never
  the exact place.

## Which boards

This release has v6.49 for the CoreS3, v0.19 for the ePaper-3.97, v2.43 for the
SIM7670G and v0.19 for the CrowPanel. **No board has run these versions yet.** The
tests below ran on older ones.

| Board | Sensor | Last test on a real board | What we saw |
| --- | --- | --- | --- |
| M5Stack CoreS3 | PMSA003, optional | v6.47 on 2026-12-23 | Readings, files and uploads for 82 minutes |
| Waveshare ESP32-S3-ePaper-3.97 | SEN63C | v0.18 on 2026-12-29 | Readings, files and uploads. It sent 93 waiting files in 30 minutes and then each new file by itself |
| Waveshare ESP32-S3-SIM7670G-4G V2 | PMS5003T | v2.41 on 2026-12-23 | It starts. No stored readings with a recent version |
| ELECROW CrowPanel 4.2" E-paper | SEN63C | 2026-11-21, an old build | It starts and takes readings. Nothing newer was tested |

Both uploads went to Source Cooperative.

The exact versions and the test records are in the
[status table](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/README.md#status).

## Install it

**Your board still has its factory firmware.** Take the file that ends in
`.first-flash.hex` and follow [First flash](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/first-flash.md). It erases the
whole board. The command makes a full backup first. Nobody has tried this path
on a real board yet, so keep that backup.

**Your board already runs OpenSensor.** Never use the first flash file. It would
erase your settings and the identity of your sensor. There are two ways to update
it, and both keep them.

- **Over your own network**, with the `.bin` file of your board from this page. See
  [LAN OTA](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/development.md#lan-ota-and-core-dump-readback).
  Nobody has tried this way on a real board yet. If the new version does not
  start, you need a USB cable and the second way.
- **Over USB**, with the flash task of your board. It writes a firmware that you
  build yourself from the source code of this release, not the `.bin` file. See
  the [board page](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/README.md#boards).

Your board needs the correct time and a finished setup before it stores
anything. The setup is done in the
[phone app](https://github.com/walkthru-earth/opensensor-space-mobile#readme). An
older app refuses the files of this release, so update the app first.

- **Android.** **OPEN, the first app version that reads files of version 0.2.0.**
- **iPhone and iPad.** There is no ready app yet. You can only build it yourself
  with Xcode.

## If your sensor is in the public registry

This version writes files by version 0.2.0 of the spec. The registry checks one
version at a time and marks a sensor whose newest files have the other one. So
both have to move together.

Do all steps on one day.

1. Wait until the daily check of the registry has finished. Look at its
   [Actions page](https://github.com/walkthru-earth/opensensor-registry/actions)
   and not at the clock. The check is planned for 02:41 UTC, but GitHub often
   starts it many hours later. No sensor may have files that still wait for upload
   at that moment.
2. Update your app, then every sensor in the registry. Use a normal update as above
   and no factory reset. A reset gives the sensor a new identity.
3. Wait until the storage has 24 new files of each sensor and no sensor has files
   that still wait. 24 files take about 6 hours, counted from the first new file
   and not from the update. A sensor sends its old waiting files first.
4. The registry then moves to version 0.2.0 before its next daily check.

Between step 1 and step 4 nobody changes where a sensor uploads to, and nothing is
merged into the list of sensors of the registry.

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
| `.bin` | The firmware alone, for an update over your own network |
| `.spdx.json` | The list of the software inside |
| `.identity.json` | The names and versions the image reports |
| `SHA256SUMS` | The checksum of every file |

**OPEN, signed or not.** If the owner signs this release, add two rows, `.signed.bin`
for the signed copy of each `.bin` and `app_signing_public_key.pem` for the key to
check it with. The board does not check a signature either way. If not, remove this
paragraph.

The firmware is CC BY 4.0, Copyright Walkthru.Earth. Third party parts keep
their own licenses, see
[THIRD_PARTY_NOTICES.md](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/THIRD_PARTY_NOTICES.md).
