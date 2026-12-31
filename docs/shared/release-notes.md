# Release notes of v0.1.0

> This is the text of [release v0.1.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.1.0).
> The release page has everything below this note, and under it a table of the files
> that the release workflow wrote, see [Cutting a release](development.md#cutting-a-release).
>
> The links are full addresses, and each paragraph and list item is one long line,
> because that page shows every line break. Make a correction here and on that page.

This is the first public release of the OpenSensor firmware. It turns a small ESP32-S3 board into an air quality sensor that keeps its own data.

- A reading every 10 seconds, saved as Parquet files that DuckDB, Python and most data tools open directly.
- It works without internet. The files stay on the microSD card, and a phone or a laptop copies them over Bluetooth or your own network.
- If you want to publish, the board can upload to online storage. This is off until you turn it on. From a real board we have tried [Source Cooperative](https://source.coop) only. Amazon S3, other S3 stores, Google Cloud Storage and Azure are built in, but tested on a computer only. See [Upload providers](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/upload-providers.md).
- The position it stores is a cell of about 0.7 square kilometres, never the exact place.

## Which boards

Release v0.1.0 has v6.49 for the CoreS3, v0.19 for the ePaper-3.97, v2.43 for the SIM7670G and v0.19 for the CrowPanel. **Two boards run these versions, the ePaper-3.97 since about 23:18 and the CoreS3 since about 23:48 UTC on 2026-12-29.** The SIM7670G and the CrowPanel have not run this release. Their last tests used older versions.

| Board | Sensor | Last test on a real board | What we saw |
| --- | --- | --- | --- |
| M5Stack CoreS3 | PMSA003, optional | [v6.49 on 2026-12-29 and 30](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/m5stack-cores3/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) | Readings, files and uploads for 60 minutes, no reading missing and no restart |
| Waveshare ESP32-S3-ePaper-3.97 | SEN63C | [v0.19 on 2026-12-29 and 30](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-epaper-397/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) | Readings, files and uploads for 90 minutes, no reading missing and no restart |
| Waveshare ESP32-S3-SIM7670G-4G V2 | PMS5003T | [v2.41 on 2026-12-23](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-sim7670g/bench-verified.md#new-names-and-lean-columns-329-2026-12-23) | It starts. No stored readings with a recent version |
| ELECROW CrowPanel 4.2" E-paper | SEN63C | [v0.2 on 2026-11-21](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/elecrow-crowpanel-epaper-42/bench-verified.md#fixed-digit-slots-2026-11-21) | It starts and takes readings. Nothing newer was tested |

- Both boards got the update over USB and kept their settings, their identity and their pairing.
- Their first files follow version 0.2.0 of the spec. We checked three files of the [CoreS3](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/m5stack-cores3/bench-verified.md#profile-check-2026-12-29-and-30) and two of the [ePaper-3.97](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-epaper-397/bench-verified.md#profile-check-2026-12-29-and-30) against it, and all five passed. The uploads went to Source Cooperative.
- The ePaper-3.97 also worked with a test build of the app on a real phone, over Bluetooth and Wi-Fi, see the [phone check](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-epaper-397/bench-verified.md#phone-check-2026-12-29). The test build has the same code as version 0.0.336, but the test did not use 0.0.336 itself. The phone was already paired, so a new pairing was not tested.
- Both boards run our own build of commit `cf2bf827`. The files on this page are built again from the same firmware code, and no board has run those files yet.

**Not tested with this release.** A watched run of more than 90 minutes, pairing a new phone, a change of the microSD card, a loss of power, an unplugged sensor, a lost connection or a restart during an upload, the screen and the keys of the ePaper-3.97 and the way back to an older version.

The versions of all boards are in the [status table](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/README.md#status).

## Install it

**Your board still has its factory firmware.** Take the file that ends in `.first-flash.hex` and follow [First flash](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/first-flash.md). It erases the whole board. The command makes a full backup first. Nobody has tried this path on a real board yet, so keep that backup.

**Your board already runs OpenSensor.** Never use the first flash file. It would erase your settings and the identity of your sensor. First update the phone app, see below, then the board in one of these two ways.

- **Over your own network**, with the `.bin` file of your board from this page. A CoreS3 needs v6.23 or newer for this and a SIM7670G v2.17 or newer. You also need a computer with Bluetooth, a copy of the source code and the board on your Wi-Fi. First [get the token](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/client.md#get-the-token) and [the address](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/client.md#find-the-address) of your board, then follow [LAN OTA](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/development.md#lan-ota-and-core-dump-readback). Use the command with `--reboot`. The board then saves its last readings before it restarts. Nobody has tried this way on a real board yet. If the new version does not start, you need a USB cable and the second way.
- **Over USB**, with the flash task of your board. It writes a firmware that you build yourself from the source code of this release, not the `.bin` file. See the [board page](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/README.md#boards) and the [steps before you write](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/AGENTS.md#before-any-physical-flash-write).
  - **Save the last readings first**, for example with `pixi run ble-sync flush`, right before the first USB command. Even the command that only looks at the chip can restart the board. Without this you can lose up to 15 minutes of readings.
  - **The full backup comes before the update.** The board records nothing while it runs. It takes a few minutes for the CoreS3 and the ePaper-3.97, about 13 minutes for the CrowPanel and about 25 minutes for the SIM7670G.

Both ways keep your settings and the identity of your sensor when it runs one of these versions or a newer one.

| Board | Oldest version that keeps both |
| --- | --- |
| CoreS3 | v6.21 |
| SIM7670G | v2.15 |
| ePaper-3.97 and CrowPanel | Every version |

An older CoreS3 or SIM7670G gets a new identity, so read its own steps below before you update anything. Before v6.16 and v2.10 it also starts with empty settings, so set it up again as a new board.

**After the update open the app and finish the setup if it asks for it.** The board stores nothing until then, even when it kept its settings. This can happen on a CoreS3 older than v6.34, a SIM7670G older than v2.27, a CrowPanel with v0.1, and on any board at a fixed place that has no location yet.

**If the app cannot connect after the update, it may still know your board by an older hardware id.** A CoreS3 older than v6.38, a SIM7670G older than v2.31 and an e-paper board older than v0.6 get a new hardware id and a new Bluetooth name with this update, even when they keep their settings and their identity. We saw the fault on one phone with the ePaper-3.97. The app should take the new id over Bluetooth, so turn the Wi-Fi of the phone off, open the app near the board, connect once and turn Wi-Fi on again. Do not tap **Forget sensor**. This way out was not tried yet. It does not help with a CoreS3 older than v6.21 or a SIM7670G older than v2.15.

**A CoreS3 older than v6.21 or a SIM7670G older than v2.15 has its own steps.** It gets a new identity too, and the app refuses it, also over Bluetooth, until you tap **Forget sensor**. That deletes no recordings from your phone. But on Android the app then shows only the files of the new identity, so you can no longer open or share the older ones there. Save them first. These steps come from the code of the app, and nobody has tried them on a phone yet.

1. Before you update the app and the board, copy all recordings from the board to the phone with the older app.
2. Open Files of this sensor in the app and choose **Save zip to…** in the menu. You can also do this after the updates, but always before the next step.
3. After the update of the board, tap **Forget sensor** and add the board again as a new sensor. If the pairing fails, remove the board in the Bluetooth settings of your phone too and try again.

## The phone app

Your board needs the correct time and a finished setup before it stores anything. The setup is done in the [phone app](https://github.com/walkthru-earth/opensensor-space-mobile#readme). Update the app before the board. An older app copies the new files and keeps them, but shows no values from them in History.

- **Android.** You need version 0.0.336 or newer. Take the newest `.apk` file from the [release page of the app](https://github.com/walkthru-earth/opensensor-space-mobile/releases/tag/latest). It needs Android 12 or newer.
- **iPhone and iPad.** There is no ready app yet. You can only build it yourself with Xcode.

**Your older recordings are not lost.** They stay on the phone and in Files, but the new app does not read their format for History.

- Week, Month and Year keep the averages that the older app already made. For the day of the update they count only the new files.
- The Day chart has no points for those days.
- Older recordings that reach the phone after the app update are in Files only. So copy them with the older app first.
- After **Forget sensor** the Android app no longer shows them in Files either. This matters for a CoreS3 older than v6.21 and a SIM7670G older than v2.15, see their steps above.

## If your sensor is in the public registry

This version writes files by version 0.2.0 of the spec, and the registry now takes files of that version only. Update the app first, then your sensor with a normal update as above. Never use a factory reset for this, since it gives the sensor a new identity.

- **Your sensor can be marked as invalid for a while.** From 1 January 2027 on the registry looks at its newest 200 files, and all of them have to be new ones. That is about two days for a board that runs without a break and has no files waiting for upload. Waiting files go first, so with them it takes longer.
- **The mark goes by itself** at the next check after that, mostly the next daily run.
- **A sensor that passed before stays listed** for 30 days from its first failed run. After that it comes back once it passes. A new sensor is not linked until it passes.

Files that are already in your storage stay as they are.

## Good to know

- Air quality values come from low cost sensors and are not calibrated.
- Long runs, phone transfers and a loss of power are not fully tested.
- A CoreS3 that measures no battery voltage shows and stores a battery charge of 0 percent, where it should have no value. This is a known fault, see [issue 351](https://github.com/walkthru-earth/opensensor-space-firmware/issues/351). It does not touch the readings of the air.
- The files of this release are not signed. The board does not check who made a firmware file, and it does not go back to the old version by itself when a new one fails. Install only files from this page.
- Use the local network connection only in a network you trust, since it is not encrypted. More is in [Security hardening](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/security-hardening.md).

## The files

Each name starts with the board, such as `opensensor_cores3-bringup`, and then the version.

| File | What it is for |
| --- | --- |
| `.first-flash.hex` and its `.sha256` | The first install on a factory board |
| `.bin` | The firmware alone, for an update over your own network |
| `.spdx.json` | The list of the software inside |
| `.identity.json` | The names and versions the image reports |
| `SHA256SUMS` | The checksum of every file |

The firmware is CC BY 4.0, Copyright Walkthru.Earth. Third party parts keep their own licenses, see [THIRD_PARTY_NOTICES.md](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/THIRD_PARTY_NOTICES.md).
