# CrowPanel 4.2" e-paper native ESP-IDF / SEN63C logger

The ELECROW CrowPanel ESP32-S3 4.2" E-paper HMI v1.2 logs a Sensirion SEN63C
to Parquet on the microSD card every 10 seconds and shows the readings on its
400 x 300 black and white panel. The source is pure **ESP-IDF 6.1.1**, firmware
identity **`idf-crowpanel-parquet-v0.21`**, with the **16-column** schema
`crowpanel-epaper-telemetry-v2` and dictionary `crowpanel-epaper-telemetry-v3`. There are no Arduino APIs or
Arduino component. BLE and LAN sync, the storage worker, the clock and
location rules are the shared ones the other boards use.

**The last hardware run is a short one of v0.2 on 2026-11-21.** Newer versions passed
host builds and contract tests only. The
[bench record](../../docs/boards/elecrow-crowpanel-epaper-42/bench-verified.md)
gets a dated entry for each physical check. Wiring and first flash steps are in
the [board guide](../../docs/boards/elecrow-crowpanel-epaper-42/README.md).

**Upload is not proven on this board yet.** From v0.11 the display frames are
in PSRAM, so by estimate there is enough internal memory for the upload task.
It is not measured on the board yet. See the
[board guide](../../docs/boards/elecrow-crowpanel-epaper-42/README.md#upload-is-not-proven-on-this-board-yet).

## Columns

The board has one air sensor, so its columns have the plain names of
[decision 0008](../../docs/shared/decisions/0008-lean-columns.md). They are
`sensor_status` (0 missing, 1 warming, 2 stale, 3 sensor error, 4 valid),
`sensor_flags` (the raw device status register), `pm1_ug_m3`, `pm25_ug_m3`,
`pm4_ug_m3`, `pm10_ug_m3`, `ambient_temperature_c`,
`relative_humidity_percent` and `co2_ppm`. PM and CO2 are null unless the status
is 4. Temperature and humidity are null when the sensor is missing, stale or
reports an RHT error. The other seven are the time, boot, order and location
columns every board has.

LIVE keys are `utc`, `seq`, `st`, `pm1`, `pm25`, `pm4`, `pm10`, `t`, `rh`
and `co2`, see the [protocol](../../docs/shared/ble-sync-protocol.md).

## Screen

Nine pages. Page 0 is the dashboard, a large PM2.5 value with its WHO 2021
step (the guideline, interim targets 4 to 1, or above every target) and
tiles for CO2, temperature, humidity, PM1, PM4 and PM10, each with a 2 hour
sparkline. Pages 1 to 7 chart one metric each over 24 hours. Page 8 is
the status page with the clock, uptime, sample count, card, Bluetooth,
Wi-Fi, Thing id, firmware and sensor state.

| Key | Action |
| --- | --- |
| Rotary down or up | Next or previous page, wraps |
| Rotary press | Full refresh of the current page, clears ghosting |
| Menu | Opens the settings popup over any page |
| Exit | Back to the dashboard |

While the popup is open the knob picks a row and a press changes it. On
Altitude and Temp offset a press starts an edit, turn to adjust, press to
keep, Exit to cancel. Menu or Exit closes the popup. The rows and what they
do are in the
[board guide](../../docs/boards/elecrow-crowpanel-epaper-42/README.md#keys-and-the-settings-popup).

Updates use partial refresh, with a full refresh on every page change and on
every 30th update. While a phone pairs, the screen shows the six digit BLE
passkey and the device name. The passkey never reaches a log. Chart history
lives in RAM and starts empty after each reset.

## Build and flash

```sh
pixi run idf-setup
pixi run crowpanel-build
pixi run crowpanel-contract-test --sanitize
pixi run epaper-ui-test
pixi run epaper-ui-preview   # PNG pages in artifacts/epaper-ui-preview/400x300/
```

The pages come from the shared `firmware/common/epaper_ui` component. This
board adds its UC8276C driver and `display/display_profile.h`.
`pixi run epd-bus-test` runs that driver against a fake SPI bus and checks
every byte it sends.

The image is 1,744,112 bytes in a 3.75 MiB (0x3C0000) OTA slot, 44.4% of the
slot, under the 50% CI budget (2026-11-20).
Flashing follows the root checklist. A factory board starts with
[First flash](../../docs/shared/first-flash.md), and the
[board guide](../../docs/boards/elecrow-crowpanel-epaper-42/README.md#first-flash)
records how the owner unit was flashed.
Later flashes use the backup-gated helper.

```sh
pixi run backup --board crowpanel --port <checked port>
pixi run crowpanel-flash <checked port> backup/crowpanel-epaper-42-flash-<stamp>.bin
```

## Open decisions

- `SensorPolicy` is unset, so the board refuses sensor identity provisioning
  until the owner picks a policy.
- `self_test_field` is `pm25_ug_m3`. The boot self test (#40) marks the
  running app valid only after that column holds a valid value within 180 s,
  so a board without a working SEN63C never passes it.
- The app writes the STAC File Item sidecar `<file>.json` next to each
  finalized dated file that the profile gives an Item (#142). A file with no
  H3 cell, no UTC time, no rows or no Thing id gets none, and the logger
  prints `PARQUET STAC result=skipped` with the reason. The full list is in
  [board porting](../../docs/shared/board-porting.md) step 8. It sets `Config::stac_columns` to the numeric
  measurement columns of its template, PM1, PM2.5, PM4, PM10, temperature,
  humidity and CO2. `stac-item-test` proves the Item equal to the
  stac-opensensor CrowPanel example at `770f0886`, and the boot log adds
  `PARQUET STAC sidecar=true columns=7 psram_bytes=<n>`.
