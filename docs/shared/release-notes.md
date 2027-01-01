# Release notes of v0.2.0

> This is the text of [release v0.2.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.2.0).
> The release page has everything below this note, and under it a table of the files
> that the release workflow wrote, see [Cutting a release](development.md#cutting-a-release). The text of the release before is on
> [its own page](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.1.0).
>
> The links are full addresses, and each paragraph and list item is one long line,
> because that page shows every line break. Make a correction here and on that page.

This is the second public release of the OpenSensor firmware. An upload no longer stops at one file that the store does not take, and a sensor that changes between fixed and moving is described correctly. It also has newer versions of the libraries inside. Your files keep the same format.

**This release was tried on one real board only, a Waveshare SIM7670G.** The images for the ePaper-3.97, the CoreS3 and the CrowPanel were built and checked by our automatic tests. They did not run on a board.

## Should you update

**A board with v0.1.0 works on as before. You do not have to update it.** These are reasons to do it.

- You want to publish a sensor that moves. With v0.1.0 the upload stops at the first file that a store does not take for its content, and all newer files wait behind it.
- The app does not find your board again after your Wi-Fi was off. A library inside has a fix for how the board leaves the network then, so the update may help. We did not test that on a board.
- You have a CrowPanel or an ePaper-3.97 and may connect another sensor of the SEN6x family by mistake.

If your ePaper-3.97, CoreS3 or CrowPanel works well and none of this matters to you, you can also wait until somebody has tried the release on that board.

## Which boards

Release v0.2.0 has v2.44 for the SIM7670G, v6.50 for the CoreS3, v0.20 for the ePaper-3.97 and v0.20 for the CrowPanel.

| Board | Sensor | This release on a real board | Last test on a real board |
| --- | --- | --- | --- |
| Waveshare ESP32-S3-SIM7670G-4G V2 | PMS5003T | Yes, v2.44 | [v2.44 on 2027-01-01](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-sim7670g/bench-verified.md#release-code-of-v020-2027-01-01), see below |
| M5Stack CoreS3 | PMSA003, optional | No, only built and checked | [v6.49 of release v0.1.0 on 2026-12-29 and 30](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/m5stack-cores3/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) |
| Waveshare ESP32-S3-ePaper-3.97 | SEN63C | No, only built and checked | [v0.19 of release v0.1.0 on 2026-12-29 and 30](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/waveshare-esp32-s3-epaper-397/bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343) |
| ELECROW CrowPanel 4.2" E-paper | SEN63C | No, only built and checked | [v0.2 on 2026-11-21](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/boards/elecrow-crowpanel-epaper-42/bench-verified.md#fixed-digit-slots-2026-11-21), nothing newer |

What we saw on the SIM7670G on 2027-01-01:

- **The first update of a real board over the local network**, from the published v0.1.0. It took 209 seconds and one restart. Settings, identity, PIN, pairings, Wi-Fi and all files on the card stayed as they were.
- Two full quarter hours with 90 of 90 readings each. The log of 41 minutes has no error and no restart. Five restarts after that were all healthy.
- **A refused file no longer stops the upload.** The board stepped over it, went on with the next one and kept the file on the card. No file was sent twice and none was left out, also with a restart in the middle. This was tried with a small test store on a computer in the same network, not with a real store.
- **The first real GPS position on a board of this project**, see the next part.

The board ran our own build of commit `38d946a`. The files on this page are built again from the same firmware code, and no board has run those files.

**Not tested with this release.** Anything on the ePaper-3.97, the CoreS3 and the CrowPanel. On the SIM7670G an upload to a real store or over HTTPS, a start after a loss of power, a lost Wi-Fi connection, a battery that runs empty, and the way back to v0.1.0.

The versions of all boards are in the [status table](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/README.md#status).

## A sensor that moves

- **This was tried only once.** A SIM7670G got its first position less than a minute after it was outside. From then on 69 of 69 readings had one, until the board was inside again. There was no long trip, and no file of a moving sensor was ever uploaded to a real store.
- The SIM7670G is the only one of the four boards with a GPS receiver. Leave the other three set to fixed.
- **A sensor is fixed until you set it to moving in the app. The upload is a setting of its own, and it is off until you turn it on.** If you want to publish a moving sensor at the place of Walkthru.Earth, ask first and wait for the answer before you set it to moving. Files from before the yes are refused there for good. The order is in [Hosting](https://github.com/walkthru-earth/opensensor-registry/blob/main/docs/hosting.md).
- **The files show where the sensor was and when.** Each reading has its time and an area of about 0.7 square kilometres, never the exact place. Many of them together can show where somebody lives and when nobody is at home. This release does not hide any area, also not the one around your home.
- What you publish at the place of Walkthru.Earth is under CC BY 4.0. Everyone may use it for any purpose, also a commercial one, and nobody can call copies back.

## Install it

**Does your board run v0.1.0?** Then you need only the two ways of the update below. Everything about older versions is not for you.

**Your board still has its factory firmware.** Take the file that ends in `.first-flash.hex` and follow [First flash](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/first-flash.md). It erases the whole board. The command makes a full backup first. Nobody has tried this path on a real board yet, so keep that backup.

**Your board already runs OpenSensor.** Never use the first flash file. It would erase your settings and the identity of your sensor. If it is older than v0.1.0, first update the phone app, see below. Then update the board in one of these two ways.

- **Over your own network**, with the `.bin` file of your board from this page. A CoreS3 needs v6.23 or newer for this and a SIM7670G v2.17 or newer. You also need a computer with Bluetooth, a copy of the source code and the board on your Wi-Fi. First [get the token](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/client.md#get-the-token) and [the address](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/client.md#find-the-address) of your board, then follow [LAN OTA](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/development.md#lan-ota-and-core-dump-readback). Use the command with `--reboot`. The board then saves its last readings before it restarts. We did this once on a real board, a SIM7670G with v0.1.0, and it took about 4 minutes. Nobody has tried it on the other three boards yet. If the new version does not start, you need a USB cable and the second way.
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

**The way back to v0.1.0** is over USB only, since a board refuses an older version over the network. Get the source code of [release v0.1.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.1.0), build it and write it with the same steps as an update over USB. Never use the first flash file for it. By tests of the code on a computer, your settings and the identity stay, and files that are uploaded already are not sent again. There is one exception, a small description file can go up a second time when the board went back right after a store refused its data file. A file that a store refused stays on the card, but v0.1.0 does not offer it to that store again. After a new update to v0.2.0 you can ask for another try. Nobody has tried the way back on a real board yet.

## The phone app

Your board needs the correct time and a finished setup before it stores anything. The setup is done in the [phone app](https://github.com/walkthru-earth/opensensor-space-mobile#readme). A board that ran v0.1.0 needs no new app. If yours is older, update the app before the board. An older app copies the new files and keeps them, but shows no values from them in History.

- **Android.** You need version 0.0.336 or newer. Take the newest `.apk` file from the [release page of the app](https://github.com/walkthru-earth/opensensor-space-mobile/releases/tag/latest). It needs Android 12 or newer.
- **iPhone and iPad.** There is no ready app yet. You can only build it yourself with Xcode.

**Recordings from before v0.1.0 are not lost.** They stay on the phone and in Files, but the new app does not read their format for History.

- Week, Month and Year keep the averages that the older app already made. For the day of the update they count only the new files.
- The Day chart has no points for those days.
- Older recordings that reach the phone after the app update are in Files only. So copy them with the older app first.
- After **Forget sensor** the Android app no longer shows them in Files either. This matters for a CoreS3 older than v6.21 and a SIM7670G older than v2.15, see their steps above.

## If your sensor is in the public registry

Does your sensor run v0.1.0? Then you have nothing to do. Both releases write files by version 0.2.0 of the spec. That this release has the same number is by chance.

The rest of this part is for a sensor with older firmware. The registry takes files of version 0.2.0 only. Update the app first, then your sensor with a normal update as above. Never use a factory reset for this, since it gives the sensor a new identity.

- **Your sensor can be marked as invalid for a while.** The registry looks at its newest 200 files, and all of them have to be new ones. That is about two days for a board that runs without a break and has no files waiting for upload. Waiting files go first, so with them it takes longer.
- **The mark goes by itself** at the next check after that, mostly the next daily run.
- **A sensor that passed before stays listed** for 30 days from its first failed run. After that it comes back once it passes. A new sensor is not linked until it passes.

Files that are already in your storage stay as they are.

## What changed since v0.1.0

- **The upload steps over a refused file.** A store can answer that its rules do not take one file, with HTTP 400 and the code `ObjectNotAccepted`. The board then goes on with the next file. It keeps the refused one on the card, counts it, and does not offer it to that store again until you ask for another try. An app that does not know the count yet shows fewer uploaded files and no warning. Every other answer works as before, so a wrong key or a wrong setting still stops the upload. More is in [Refused files](https://github.com/walkthru-earth/opensensor-space-firmware/blob/main/docs/shared/ble-sync-protocol.md#refused-files).
- **The public description says fixed or moving as the latest uploaded file does.** Before, it followed a change of the setting at once, while its files still said the other. Nothing is different for a sensor that never changed.
- **The CrowPanel and the ePaper-3.97 take a SEN63C only.** Before, they read another sensor of the SEN6x family as if it was one and stored wrong values. Now such a sensor counts as missing.
- mDNS 1.16.1, all boards. It fixes how a board leaves the network when the connection goes down.
- LZ4 1.12.0, all boards. It packs our files into the same bytes as before.
- M5Unified and M5GFX 0.3.2, CoreS3 only. They drive the screen, the touch and the power chip. The files of a CoreS3 now name `cores3-acquisition-v9` as their setup. Nothing else in them changes.
- embedded-sensor-codecs 1.3.0, all boards. The part that our boards use did not change.

## Good to know

- Air quality values come from low cost sensors and are not calibrated.
- The PMS5003T on our SIM7670G gave dust values while the board ran on its battery. Our wiring page says that this sensor has no supply without USB, and we have not measured it yet. Do not trust dust values from battery time until this is settled.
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
