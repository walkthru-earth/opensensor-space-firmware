# First flash of a factory board

> **Only for a board that never ran OpenSensor.** This erases the whole flash
> and replaces the factory firmware. On a board that already runs OpenSensor it
> would destroy the Thing id, the pairing PIN, the Wi-Fi and upload settings
> and any rows kept in flash. Update such a board with its normal flash task,
> which keeps them, see its [board page](../README.md#boards).

You need one file per board and one command, which takes the full backup
itself. You do not need ESP-IDF or a source build. The tasks run on the platforms in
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

The files are in
[release v0.2.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.2.0),
where `<tag>` is `v0.2.0`. Someone with the SDK can also make such a file from
a build, see [Make the image](#make-the-image).

## 1. Get the tools and the file

Install [pixi](https://pixi.sh), clone this repository and run `pixi install`.
Download the file of your board and its `.sha256` from the
[releases page](https://github.com/walkthru-earth/opensensor-space-firmware/releases)
into the root folder of the clone, next to `pixi.toml`, and run every command
there. A path to another folder works too. The flash command checks the file
against the `.sha256` when both are there.

## 2. Identify the board

Use the port that `pixi run ports` shows for your board and its name from the
table above. On Linux your user needs access to the port first, see
[serial ports](development.md#serial-ports-on-macos-and-linux).

```sh
pixi run ports
pixi run chip --port <port>
pixi run flash-id --port <port>
pixi run efuse --port <port>
```

`flash-id` must report 8 MB for the CrowPanel and 16 MB for the other three.
A board with secure boot or flash encryption on is refused. The command never
writes an eFuse.

## 3. Flash

Run the one command for your board. It first saves a full backup to `backup/`,
which can take about half an hour for 16 MB. Do not unplug the board.

```sh
# M5Stack CoreS3
pixi run first-flash --board cores3 --port <port> \
  --image opensensor_cores3-bringup-<tag>.first-flash.hex

# Waveshare ESP32-S3-SIM7670G-4G V2
pixi run first-flash --board waveshare --port <port> \
  --image opensensor_waveshare-logger-<tag>.first-flash.hex

# ELECROW CrowPanel 4.2" E-paper
pixi run first-flash --board crowpanel --port <port> \
  --image opensensor_crowpanel-logger-<tag>.first-flash.hex

# Waveshare ESP32-S3-ePaper-3.97
pixi run first-flash --board epaper397 --port <port> \
  --image opensensor_epaper397-logger-<tag>.first-flash.hex
```

The command cannot tell two board types with the same chip and flash size
apart. A CoreS3 and a Waveshare both have an ESP32-S3 and 16 MB. Check that the
name after `--board` is the board on the port. With the wrong name the board
gets firmware that does not fit it, and you need the restore below.

The backup is your only way back to the factory firmware. The command prints
its path and the exact restore command before it erases. Keep a copy off this
computer, and keep it private when the board ever joined your Wi-Fi.

The board restarts into OpenSensor and waits for setup. From then on, never use
this command on it again. Later updates go through the normal flash task with a
new backup.

### What it checks

The board decides, not a file. The command opens the port once and holds the
board in the esptool loader from the first read to the last write, with no
restart between. In that one session it does these steps.

1. Read the MAC, chip type and flash size.
2. Read the partition table, every NVS partition it names and the header of
   every app on the board. Stop when one shows OpenSensor.
3. Read the whole flash into a new backup file. Stop when OpenSensor settings
   or a firmware identity of ours are anywhere in it, an old Arduino image of
   ours included.
4. Compare every byte range of the flash with that file, by an MD5 that the
   board computes. Stop on any difference.
5. Read the MAC again, then erase and write.

It also stops when the image is damaged, is for another board or does not fit
its partitions, when a read fails, when the partition table cannot be read and
when the connection drops. There is no option to skip a check. The search knows
the settings names and identities that our firmware has used. An image that you
built under other names is not recognized.

You can pass a backup that you already have with `--backup backup/<file>.bin`.
It must equal the flash as it is now, byte for byte. Factory firmware can write
to its flash at each start, so a backup from before a restart may be refused.
Leave the option out and the command takes a new one.

## Go back to the factory firmware

```sh
pixi run restore --board <board> --port <port> --mac <mac> backup/<file>.bin
```

This writes the full backup over the whole flash. When a write stops halfway
the flash may be empty. The command then prints this line with your port, MAC
and backup path filled in. Port names can move to another board after a lost
connection, so first run `pixi run ports` and `pixi run mac --port <port>`.
Change the port in the line when your board has a new one. Then run it and
start again from step 3.

With `--mac` the restore reads the MAC of the board first and writes in the
same session. It refuses another board or a MAC that it cannot read. Without
`--mac` it does not check which board is on the port.

The ESP32-S3 keeps its USB and UART loader in ROM, so an empty flash can still be written. If esptool cannot
connect, put the board into download mode the way its vendor describes and try
again. A restore does not bring back an OpenSensor setup made after the backup.
A restore after a write that stopped halfway has no bench record either.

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
NVS on its own. So the `first-flash` command erases the whole flash, after its
checks. The destructive step is in the guarded command, where you can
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
