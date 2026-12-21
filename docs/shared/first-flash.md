# First flash of a factory board

> **Only for a board that never ran OpenSensor.** This erases the whole flash
> and replaces the factory firmware. On a board that already runs OpenSensor it
> would destroy the Thing id, the pairing PIN, the Wi-Fi and upload settings
> and any rows kept in flash. Update such a board with its normal flash task,
> which keeps them, see its [board page](../README.md#boards).

You need one file per board, a full backup of that board and one command. You
do not need ESP-IDF or a source build. The tasks run on the platforms in
`pixi.toml`, macOS on Apple silicon and Linux on x86-64.

## Status

No board has a dated bench record for this path yet. The image is built and
checked on a computer only. A row changes when its bench record exists.

| Board | Name for `--board` | File | This path on hardware |
| --- | --- | --- | --- |
| M5Stack CoreS3 | `cores3` | `opensensor_cores3-bringup-<tag>.first-flash.hex` | Not bench proven |
| Waveshare ESP32-S3-SIM7670G-4G V2 | `waveshare` | `opensensor_waveshare-logger-<tag>.first-flash.hex` | Not bench proven |
| ELECROW CrowPanel 4.2" E-paper | `crowpanel` | `opensensor_crowpanel-logger-<tag>.first-flash.hex` | Not bench proven |
| Waveshare ESP32-S3-ePaper-3.97 | `epaper397` | `opensensor_epaper397-logger-<tag>.first-flash.hex` | Not bench proven |

No release is published yet, so there is no file to download today. Someone
with the SDK can make the same file from a build, see
[Make the image](#make-the-image).

## 1. Get the tools and the file

Install [pixi](https://pixi.sh), clone this repository and run `pixi install`.
Download the file of your board and its `.sha256` from the
[releases page](https://github.com/walkthru-earth/opensensor-space-firmware/releases)
into one folder. The flash command checks the file against the `.sha256` when
both are there.

## 2. Identify the board and back it up

Use the port that `pixi run ports` shows for your board and its name from the
table above.

```sh
pixi run ports
pixi run chip --port <port>
pixi run flash-id --port <port>
pixi run efuse --port <port>
pixi run backup --board <board> --port <port>
```

`flash-id` must report 8 MB for the CrowPanel and 16 MB for the other three.
The backup is your only way back to the factory firmware. Keep a copy off this
computer, and keep it private when the board ever joined your Wi-Fi.

## 3. Flash

Run the one command for your board.

```sh
# M5Stack CoreS3
pixi run first-flash --board cores3 --port <port> \
  --backup backup/m5stack-cores3-flash-<stamp>.bin \
  --image opensensor_cores3-bringup-<tag>.first-flash.hex

# Waveshare ESP32-S3-SIM7670G-4G V2
pixi run first-flash --board waveshare --port <port> \
  --backup backup/waveshare-sim7670g-v2-flash-<stamp>.bin \
  --image opensensor_waveshare-logger-<tag>.first-flash.hex

# ELECROW CrowPanel 4.2" E-paper
pixi run first-flash --board crowpanel --port <port> \
  --backup backup/crowpanel-epaper-42-flash-<stamp>.bin \
  --image opensensor_crowpanel-logger-<tag>.first-flash.hex

# Waveshare ESP32-S3-ePaper-3.97
pixi run first-flash --board epaper397 --port <port> \
  --backup backup/waveshare-epaper-397-flash-<stamp>.bin \
  --image opensensor_epaper397-logger-<tag>.first-flash.hex
```

The board restarts into OpenSensor and waits for setup. From then on, never use
this command on it again. Later updates go through the normal flash task with a
new backup.

The command stops before it writes anything when

- the image is damaged, is for another board or does not fit its partitions
- the backup has the wrong name or size
- the backup shows that OpenSensor ran on the board
- the bootloader or partition table on the port differs from the backup, for
  example because another board is plugged in

There is no option to skip a check.

## Go back to the factory firmware

```sh
pixi run restore --board <board> --port <port> backup/<file>.bin
```

This writes the full backup over the whole flash. Use it too when a first flash
stops halfway, and then start again from step 3. The ESP32-S3 keeps its USB and
UART loader in ROM, so an empty flash can still be written. If esptool cannot
connect, put the board into download mode the way its vendor describes and try
again. A restore does not
bring back an OpenSensor setup made after the backup.

## Why the file is Intel HEX

A merged raw `.bin` fills every gap between its parts with 0xFF. Written at 0x0
it would silently erase NVS, which holds the settings, at 0x9000 to 0xDFFF.
Intel HEX carries an address with each record and leaves the gaps out, so
esptool writes only these ranges.

| Range | Content |
| --- | --- |
| 0x0 | Bootloader |
| 0x8000 | Partition table |
| 0xE000 | Blank otadata, so the board boots `app0` |
| 0x10000 | The app, the same bytes as the release `.bin` |

NVS, `app1`, the core dump and the flash archive are not in the file. The file
alone therefore cannot wipe settings.

A factory board still needs those regions blank. The CoreS3 and ePaper-3.97
factory layouts have a 0x6000 byte NVS that reaches into our otadata, and their
app or file system lies under our archive partition. Our firmware never erases
NVS on its own. So the `first-flash` command passes `--erase-all` to esptool,
after its checks. The destructive step is in the guarded command, where you can
see it, and not hidden in the file.

## Make the image

The release workflow and every CI board build run this on the build output that
also gives the app `.bin`.

```sh
pixi run cores3-build
pixi run first-flash-image make --board cores3 \
  --build firmware/esp-idf-cores3/build/bringup \
  --out firmware/esp-idf-cores3/artifacts/cores3.first-flash.hex
pixi run first-flash-image check --board cores3 \
  firmware/esp-idf-cores3/artifacts/cores3.first-flash.hex
```

`make` merges the four files of the build with esptool `merge-bin` and then
reads the result back. It fails unless each part equals its build file, the
table is the board's layout, otadata is blank, both images pass their checksum
and SHA-256, and nothing lies outside those four parts. It also refuses a
private key, a cloud key, a SAS signature, a home directory path or the build
path in the bytes. That scan knows only those shapes. The stronger proof is
that the file holds build output only and no byte of any settings region.
`pixi run first-flash-test` proves these rules for every board in the host gate.

To prove a board, follow this page on a unit with its factory firmware, record
the date, the file SHA-256, the serial boot log and a restore of the backup in
its `bench-verified.md`, then change its row above.
