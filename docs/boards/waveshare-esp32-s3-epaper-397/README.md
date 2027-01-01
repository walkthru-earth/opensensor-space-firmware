# Waveshare ESP32-S3-ePaper-3.97 with SEN63C

The native ESP-IDF 6.1.1 application in
[firmware/esp-idf-waveshare-epaper-397](../../../firmware/esp-idf-waveshare-epaper-397/AGENTS.md)
logs a Sensirion SEN63C (PM1, PM2.5, PM4, PM10, temperature, humidity and CO2)
to Parquet on the microSD card every 10 seconds. The 800 x 480 SSD1677 panel
runs the shared e-paper UI (`firmware/common/epaper_ui`), the same pages as
the CrowPanel at the 800 x 480 layout, and turns the picture with the device
when Rotation is Auto. **The owner unit flashed, booted and logged SEN63C rows
on 2026-11-20.** The shared UI on this board is built and host tested, not yet
seen on the glass. On 2026-12-21 `main` at `21ca104` logged for 75 minutes with
no lost row and every display refresh reported ok. On 2026-12-22 the upload
memory fix (#311) raised the lowest free DMA memory from 5,507 to 27,651 bytes
with upload off. On 2026-12-23 v0.17 logged for 80 minutes and uploaded to
source.coop, the first upload from this board. On 2026-12-29 v0.18 sent 93 waiting
files through the hosted target and then each new one. Since 2026-12-30 the board runs
v0.19 and sends files of version 0.2.0 of the spec. BLE and LAN file copies and
power cuts are not qualified yet, see the
[bench record](bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343).

## Board

- Waveshare ESP32-S3-ePaper-3.97 (SKU 33810), ESP32-S3-WROOM-1-N16R8. 16 MB
  flash and 8 MB Octal PSRAM, as read on the owner unit. Confirm each unit with
  `pixi run flash-id` and `pixi run efuse` before the first flash.
- Console is the ESP32-S3 USB-Serial/JTAG on the USB-C port. GPIO43 and GPIO44
  are UART0 by default, and here they carry the SEN63C bus instead.
- Flash layout is NVS 0x9000, otadata 0xe000, two 6 MiB OTA slots at 0x10000
  and 0x610000, the core dump at 0xc10000 and a data partition at
  0xc20000 (0x3e0000 bytes, 3.875 MiB, label `spiffs`) that holds the internal
  flash archive while no card is usable, see
  [decision record 0004](../../shared/decisions/0004-flash-fallback-archive.md).
  The pins live once in
  `firmware/esp-idf-waveshare-epaper-397/board_io.h` and
  `display/epd_ssd1677.cpp`.

| Function | Pins |
| --- | --- |
| SSD1677 panel on SPI3 | SCK 11, MOSI 12, CS 10, DC 9, RST 46, BUSY 3 |
| Panel supply | TG28 ALDO3 at 3.3 V |
| Internal I2C, 100 kHz | SDA 41, SCL 42 |
| SEN63C I2C, 100 kHz | SDA 43, SCL 44 |
| microSD, SDMMC 4 bit | CLK 16, CMD 17, D0 15, D1 7, D2 8, D3 18 |

The internal bus holds the TG28 PMIC (0x34), the PCF85063 RTC (0x51), the
QMI8658A IMU (0x6B, SA0 tied to GND), the SHTC3 (0x70) and the ES8311 codec
(0x18). The boot scan of 2026-11-20 found exactly these five. The firmware
uses the PMIC, the RTC and the IMU accelerometer. The SHTC3 and the codec stay
in their reset state.

## Wiring the SEN63C

The SEN63C uses a 6 pin 1.25 mm connector, per the Sensirion SEN6x datasheet,
table 17. Pin 1 is on the left when you face the socket (datasheet figure 4).

| SEN63C pin | Signal | ePaper-3.97 |
| --- | --- | --- |
| 1 | VDD, 3.3 V | 3V3 |
| 2 | GND | GND |
| 3 | SDA | GPIO43 (TX on the header) |
| 4 | SCL | GPIO44 (RX on the header) |
| 5 | GND, joined to pin 2 | leave open or GND |
| 6 | VDD, joined to pin 1 | leave open or 3V3 |

- **Add 10 k pull-ups from SDA to 3V3 and from SCL to 3V3.** The datasheet
  requires external pull-ups and the ESP32-S3 internal ones are too weak.
- Supply is 3.15 V to 3.6 V. Never feed the sensor 5 V.
- The address is 0x6B, the same as the IMU, which is fine because the two sit
  on separate buses.

At boot the serial log prints `OS SEN6X bus ready=1 sda=43 scl=44 addr=0x6b`
and then `OS SEN6X present product=SEN63C` once the sensor answers.

**Only a SEN63C works.** Every SEN6x has the same plug and address, but each
model sends its values in its own order. With another model the log prints
`OS SEN6X absent reason=wrong-model product=...`, the screen shows no sensor and
the rows hold `sensor_status` 0 and no values. The board looks again at least
once a minute. Cut the power of the board before you change the sensor. The
board reads the model at its start and after it lost the sensor, not in between.

## Keys and the settings popup

The board has four GPIO keys, all active low with the internal pull-ups. The
GPIOs come from the Waveshare ESP-IDF demo,
[waveshareteam/ESP32-S3-ePaper-3.97](https://github.com/waveshareteam/ESP32-S3-ePaper-3.97)
at commit `1ce1c42421c4690aa3a7eef7354599ce00163f59`, file
`ESP-IDF/08_ESP32-S3_e-Paper-3.97/components/button_bsp/button_bsp.c`. The
PWR key sits on the TG28 PMIC, not on a GPIO, and the firmware does not read
it.

| Demo name | GPIO | UI input | Does |
| --- | --- | --- | --- |
| Button_Up | 4 | Up | Previous page, or the row above in the popup |
| Button_Down | 6 | Down | Next page, or the row below in the popup |
| Button_Function | 5 | Press | Full refresh on a page, change or edit a row in the popup |
| Boot | 0 | Menu | Opens and closes the settings popup |

- There is no Exit key and the shared UI needs none. Menu closes the popup
  and, during an Altitude or Temp offset edit, drops the edit and closes the
  popup. The pages wrap, so Up or Down always reach the dashboard.
- GPIO0 is a strapping pin. It is read at reset only, so using it as an input
  afterwards is safe. Holding it while the board resets enters the ROM
  download mode, as on every ESP32-S3.
- The popup rows, their values and the sensor settings behave as on the
  CrowPanel, see
  [its keys section](../elecrow-crowpanel-epaper-42/README.md#keys-and-the-settings-popup).
  Rotation here offers Auto as well, and Auto is the default. The Language
  row after it switches every page between English and Egyptian Arabic in
  the Cairo font, with a full refresh. Arabic reads right to left, numbers,
  units and sensor names stay Latin.
- Settings are saved to the NVS blob `ospanel/ui`, the same format as the
  CrowPanel, 5 seconds after the last change. The `oscfg` and `parquet`
  namespaces are never touched and nothing is erased.
- The phone keys (`panel.*` and `sen6x.*` on `GET_CONFIG` page 7) are not
  declared on this board yet. Declaring them adds `config_keys` to
  `logger/board.json`, which moves the template desc digest and needs the
  pinned URI commits, so it is left for its own change. The knob is the only
  writer for now.

Each settings load and save logs
`OS PANEL settings operation=<load|save> error=<n> ... rotation=<0|90|180|270|auto>`.

## Orientation

The board reads the QMI8658A accelerometer about twice a second (gyro off,
3 Hz low power rate, +-2 g) on the board task and caches the raw counts. The
UI task never touches the I2C bus. While Rotation is Auto, each pass of the
UI loop (at most 200 ms apart, never during a refresh) hands the cached read,
up to 1.5 s old, to the shared `ui::OrientationTracker`. The tracker turns
the picture once a new pose holds for 2 s, ignores a device lying flat
(less than half of gravity in the panel plane) and keeps 15 degrees of
hysteresis past each 45 degree boundary. A turn redraws with a full refresh.
A fixed 0, 90, 180 or 270 setting leaves the tracker alone. Without an IMU
the board still logs, and Auto keeps the last picture.

At boot under Auto the first frame is drawn at 0 and turns about 2 s later if
the device stands another way. Switching to Auto starts from the picture on
the glass. Every change of the shown rotation logs one line.

```text
OS PANEL rotation=<0|90|180|270> source=<auto|setting>
```

### Which way up

The mark is the USB-C socket, seen from the front. A picture is upright at each
setting when the board stands like this.

| Rotation | USB-C socket | BOOT and PWR keys | Rocker | Picture | IMU reads about |
| --- | --- | --- | --- | --- | --- |
| 0 | right | top | bottom | landscape | `ay` +16384, `quarter=0` |
| 90 | top | left | right | portrait | `ax` -16384, `quarter=3` |
| 180 | left | bottom | top | landscape | `ay` -16384, `quarter=2` |
| 270 | bottom | right | left | portrait | `ax` +16384, `quarter=1` |

Auto picks the row by itself. A fixed setting always shows its own row and does
not ask the IMU.

### Where the axis table comes from

`kImuToPanel` in `board_io.h` says how the IMU sits against the panel. At
rotation 0 panel right is IMU -x, panel down is IMU -y and the front of the glass
is IMU -z. Three sources give it, and they agree.

- **The data sheet and the vendor model.** The QMI8658A axes are right handed,
  with x along the long side and pin 1 at the corner of -x and +y (data sheet
  Rev A, figures 7 and 10). In the
  [Waveshare STEP file](../../../hardware/parts/boards/waveshare-epaper-397.md#sources)
  the chip (U2) is on the back, its long side along the long side of the board
  and its pin 1 mark at the corner towards the USB socket and the keys. So IMU x
  points away from the socket, IMU y to the edge with the keys and IMU z out of
  the back.
- **The panel.** At rotation 0 the socket is on the right. Another
  [firmware for this board](https://github.com/werther41/inkpad) scans the panel
  the same way, and its photos show it.
- **The bench.** The owner saw the old table on 2027-01-02, see the
  [bench record](bench-verified.md#2027-01-02-auto-rotation-upside-down-in-landscape).

The first table (2026-11-20) was a guess, +x and +y, and it turned the picture the
wrong way round. On 2026-11-21 only x was flipped. That was half of the fix. It gave
a mirror image, which no mounting can give, so portrait was right and landscape was
upside down. `ui::is_mounting()` now refuses such a table when the firmware is built,
and `pixi run epaper-ui-test` checks all four positions.

The board logs the raw axes on every change and every 30 s. A device that leans at
a limit keeps its `quarter` in the log until it is about 8 degrees past it.

```text
OS IMU ax=<x> ay=<y> az=<z> quarter=<0..3|null>
```

**Owner test, opened 2026-11-20, about 5 minutes.** The table of 2027-01-02 has not
run on a board yet. Set Rotation to Auto (Boot opens the popup, Down to the Rotation
row, Press until it reads Auto, Boot closes it). With the board on USB and
`pixi run capture` running (other serial programs can
[restart the board](../../shared/development.md#opening-a-native-usb-port)), let
the device stand still for 10 s with the USB socket on the right, at the bottom,
on the left and on top, and then lie flat with the panel up. The picture has to be
upright each time, with `OS PANEL rotation=0`, `270`, `180` and `90` and
`quarter=0`, `1`, `2` and `3`. Flat gives `quarter=null` and no new rotation line.
Record the result in the bench record.

## Refresh time in the log

Each refresh logs `OS DISPLAY refresh=... ok=... ms=... error=...`, and from
v0.14 also `busy_ms` at the end. `refresh` is the mode the driver used, so a
partial one that had to go out as a full one reads `full`. `ms` is the whole
refresh. `busy_ms` is the time the panel itself worked, from the refresh command
to the end of BUSY. A slow refresh with a long `busy_ms` comes from the panel,
not from the transfer. Polling adds up to about 20 ms.

A full refresh of about 4.5 s in a cool room is normal, and the usual time is
about 2.5 s. The panel controller picks its waveform by temperature, and the
colder one takes 2.0 s longer. In the
[bench test of 2026-12-22](https://github.com/walkthru-earth/opensensor-space-firmware/issues/297#issuecomment-7942390016)
a panel set to 24.0 °C took about 2,530 ms and one set to 10.5 °C about
4,530 ms. The step lies somewhere between the two. Partial refreshes take the
same time in both cases.

The panel temperature is not logged. The driver only writes to the panel, and
reading register `0x1B` over the shared data pin is not proven on this board.

## Battery

The board task reads the TG28 PMIC about every 30 s and caches the charge,
so the UI task never touches the I2C bus. With a battery present and a
percent in register 0xA4, the shared header draws a battery icon filled to
that percent with the percent beside it. A plus over the icon means STATUS2
(0x01) bits 7:5 read 001, the charging test of XPowersLib
`isCharging()`. On USB without a battery, or when the read fails, the header
draws no icon, as on the CrowPanel. A narrow header keeps the icon and drops
the percent, and drops the icon too when even that would push the clock onto
the brand. At boot the firmware sets the battery detection bit, TG28 0x68
bit 0, as the Waveshare demo does, and logs the register as found in
`OS PMIC ... bat_det=0x.. battery_detect=on`. The 30 s poll prints
`OS POWER` again when VBUS, the battery flag or the read result changes, or
when a percent appears or goes away. A new percent value alone prints nothing.
The charging bit is not in that line. On USB the owner unit rose from 3,410 to
3,661 mV in about two hours, 2026-12-21 23:03 to 2026-12-22 01:13 UTC, so it
charges. The icon on the glass
is not checked, see the bench record.

While logging, each poll also feeds the VBAT ADC to the shared battery
classifier, with VBUS good as external power (#167). A critical cell on no
USB power finalizes the open file, prints `POWER STATE state=critical mv=<n>
action=finalize`, stops recording and shows `Battery low` in the header and
the full line on the status page. Rows still go to LIVE and STATUS. USB power
or a cell back at ok prints `action=resume` and recording goes on. The
thresholds are the shared defaults, listed with their AXP2101 datasheet
sources at `kBatteryThresholds` in `logger/telemetry_contract.h`, and are
uncalibrated until a discharge run. A failed read or a VBAT word outside
2500 to 4500 mV is an invalid sample. Built only.

## First flash

The steps below record how the owner unit was flashed. For your own factory
board use [First flash](../../shared/first-flash.md), which is not bench proven
on this board yet.

The factory image had a 0x6000 byte NVS partition. The OpenSensor layout uses
0x5000 bytes at 0x9000, so the backup check in `tools/check_idf_target.py`
refuses that backup and `pixi run epaper397-flash` refuses to flash. The helper
is intentionally not changed.

For this board the owner allowed wiping the factory firmware (2026-11-20), and
on 2026-11-20 waived the backup for this round of flashes. A full 16,777,216
byte backup was still taken before the first write. Run the read-only checks,
then write the reviewed build directly with the same `flash_args` the helper
uses, without `erase-flash` and without touching the NVS region.

```sh
pixi run ports
pixi run chip --port <checked port>
pixi run flash-id --port <checked port>
pixi run efuse --port <checked port>
pixi run epaper397-build
pixi run python tools/check_idf_target.py \
  firmware/esp-idf-waveshare-epaper-397/build/logger \
  --board epaper397 --variant logger --verify-manifest
cd firmware/esp-idf-waveshare-epaper-397/build/logger
pixi run python -m esptool --chip esp32s3 --port <checked port> --baud 115200 \
  --before default-reset --after hard-reset write-flash @flash_args
```

Never write eFuses or format the card. Once the board runs OpenSensor, take a
full backup (`pixi run backup --board epaper397 --port <checked port>`) and
use `pixi run epaper397-flash <checked port> <backup>`. That backup holds the
OpenSensor partition table, so the NVS check passes.

## Settings storage fault

NVS holds the Thing id, the pairing PIN, Wi-Fi and the board settings. When it
does not start, the ePaper-3.97 records no data and starts no radio. The panel
shows "Settings storage error" in English and Arabic with the code. The board
has no LED, so if PSRAM, the PMIC bus or the panel fails too, only the serial
line remains. The serial console prints this line at boot and again every 30
seconds.

```text
OS ERROR operation=nvs-init error=<code> logging=false
```

To recover, follow these steps in order.

1. Read the serial line with `pixi run monitor <checked port> 115200` and note
   the code.
2. Never erase the flash or the NVS partition. That destroys the Thing id and
   the owner's settings.
3. Run the [identification and backup sequence](../../../AGENTS.md#before-any-physical-flash-write),
   then flash the current release with `pixi run epaper397-flash <checked port> <backup>`.
   The helper writes the bootloader, partition table, OTA data and app, never NVS.
4. If the line still appears after the reflash, or the helper refuses the
   backup, stop and contact the owner with the serial capture and the backup.

| Code | ESP-IDF name | Meaning |
| --- | --- | --- |
| 4365 (0x110d) | `ESP_ERR_NVS_NO_FREE_PAGES` | NVS has no free page. Contact the owner. |
| 4368 (0x1110) | `ESP_ERR_NVS_NEW_VERSION_FOUND` | A newer firmware wrote NVS. Flash the current release. |
| 261 (0x105) | `ESP_ERR_NOT_FOUND` | The partition table has no NVS. The helper refuses such a backup. Contact the owner. |

## Thing id fault

The Thing id lives in NVS `parquet/thing`. When NVS starts but the Thing id
cannot load, the ePaper-3.97 records no data and starts no radio for that boot.
The panel shows the settings storage fault page in English and Arabic with the code line `thing-id stage=<stage> error=<code>`. The board has no LED, so if the panel failed to start only the serial line remains.
The serial console prints this line at boot and again every 30 seconds.

```text
PARQUET ERROR operation=thing-identity stage=<stage> error=<code> logging=false
```

| Stage | Meaning |
| --- | --- |
| `open` | The `parquet` NVS namespace did not open. |
| `read` | The stored value did not read. 4355 (0x1103) `ESP_ERR_NVS_TYPE_MISMATCH` is a key of another type, 4364 (0x110c) `ESP_ERR_NVS_INVALID_LENGTH` a value longer than a Thing id. |
| `write` | A first boot could not store its new Thing id. |
| `format` | The stored value is not a 36 character lowercase UUID. The code is 0. |

The firmware writes the Thing id only when the key does not exist. It never
rewrites or repairs a stored value that failed to load, that value is the
owner's Thing id. Note the line, never erase the flash or the NVS partition,
and contact the owner with the serial capture.

## Stack and heap budgets

`pixi run stack-budget --image epaper397/logger --path` prints each task's
deepest static call path. The UI task `os-ui` has an 8 KiB stack, the same
as on the CrowPanel, and measures 3,712 bytes static worst case. Its logical
frame, the panel frame, the frame on the glass (48,000 bytes each) and the
chart history live in PSRAM. CI fails the board leg when a task or section grows past
[tools/stack_budget.json](../../../tools/stack_budget.json).
Which ESP-IDF tasks it covers is in
[task stacks](../../shared/development.md#task-stacks).
