# Waveshare ESP32-S3-SIM7670G-4G V2

The current [V2.0 application](../../../firmware/esp-idf-waveshare-sim7670g/README.md)
is native **ESP-IDF 6.1.1**, with logger and UART/read-only TF diagnostic variants.
The logger retains UART1 PMS5003T, one-bit SDMMC, OPI PSRAM, UART0 console,
MAX17048 and the 88-column v7 schema with dictionary v10, including battery
health state, gauge diagnostics, the location columns and an optional SEN63C
and SPS30 on the gauge bus (#292, no bench evidence yet).
The newest dated native readback is the
[2026-12-22 full erase and v2.38](bench-verified.md#full-erase-boot-crash-fix-and-v238-323-2026-12-22),
with 60 clean starts and no stored row yet. The newest file readback is the
[2026-10-26 reflash of main 689bb61](bench-verified.md#main-689bb61-usb-reflash-thing-id-and-first-geo-footer-2026-10-26),
with the Thing id, a null `geometry` column and the `geo` footer key on the
first file. **Phone sync, GNSS fix, endurance and power-cut durability remain
unqualified.** Use the [native build/flash workflow](../../../firmware/esp-idf-waveshare-sim7670g/README.md#current-build-and-flash-workflow)
and [shared development guide](../../shared/development.md).

The following hardware observations describe historical Arduino images.
On 2026-09-28, identification, full backup, diagnostic/full logger boot, TF mount/capacity, PMS5003T reception, OPI PSRAM and bounded 49-field Parquet serial readbacks with unsynced/host-UTC behavior were verified. BLE advertising/discovery worked; the first macOS encrypted-pairing attempt timed out, while a later Android foreground bond repair succeeded. The owner has since installed an 18650 and verified battery-only boot. A USB-attached 2026-09-30 readback verified MAX17048 voltage/SOC rows; the connected Android app then displayed 4,277 mV on USB and 4,067 mV after board USB was unplugged, both with capped 100%. BLE file transfer and Wi-Fi/LAN remain unverified. Modem, GNSS, camera and charging status remain unimplemented/unverified. RGB visual behavior was not checked. Source checks, host tests and physical measurements are recorded separately.

- [Hardware and pin ownership](hardware.md)
- [PMS5003T wiring and UART contract](pms5003t.md)
- [SEN63C and SPS30 wiring, 5 V limits on battery and bench steps](i2c-sensors.md)
- [Cairo PM2.5 publication and field-quality contract](cairo-pm25-publication.md)
- [Logger storage, measurement contract and local sync](storage.md)
- [Hardware evidence and limitations](bench-verified.md)
- [Official software resources and V2 adoption limits](software-resources.md)
- [Native ESP-IDF application](../../../firmware/esp-idf-waveshare-sim7670g/README.md)
- [Arduino era app history](../../history/waveshare-sim7670g-arduino-app.md)

The board's product name includes a modem, but local sampling and SD copies must continue to work without a SIM or internet. A later cellular upload path cannot replace the card or local archive.

## Power

The 5 V header pin is USB VBUS only. The board makes no 5 V from the battery or
the solar input, so the PMS5003T and the SPS30 have no power without USB. The
SEN63C runs from 3V3 and keeps working on battery. A field Thing with a 5 V
sensor needs a boost converter from VBAT, see
[power on battery and solar](i2c-sensors.md#power-on-battery-and-solar).

## Internal flash archive

The `spiffs` data partition at 0xc20000 (0x3e0000 bytes, 3.875 MiB) is a FAT
volume mounted at `/flash`. With no usable card the logger writes Parquet there
and copies each file to the card once one is Ready, see [decision record 0004](../../shared/decisions/0004-flash-fallback-archive.md).
Only the logger variant enables it, in
`firmware/esp-idf-waveshare-sim7670g/logger/sdkconfig.defaults`. The diagnostic
variant has no logger and never mounts the volume. Nothing is proven on the
bench yet.

## Settings storage fault

NVS holds the Thing id, the pairing PIN, Wi-Fi and the board settings. When it
does not start, the Waveshare V2 logger records no data and starts no radio.
The status LED blinks red at 1 Hz, a pattern no other state uses. A steady red
LED still means no card or no PSRAM. The serial console prints this line at
boot and again every 30 seconds.

```text
OS ERROR operation=nvs-init error=<code> logging=false
```

To recover, follow these steps in order.

1. Read the serial line with `pixi run monitor <checked port> 115200` and note
   the code.
2. Never erase the flash or the NVS partition. That destroys the Thing id and
   the owner's settings.
3. Run the [identification and backup sequence](../../../AGENTS.md#before-any-physical-flash-write),
   then flash the current release with `pixi run waveshare-flash <checked port> <backup>`.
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
cannot load, the Waveshare V2 logger records no data and starts no radio for that boot.
The status LED alternates red and blue every 500 ms, a pattern no other state uses.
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

Task stacks are sized from two numbers, the method of issue #37. The static worst case comes from
the build, and the measured high water mark comes from the board.

- **Static.** `pixi run stack-budget --image waveshare/logger --path` prints each
  tracked task's deepest call path from the GCC call graphs of the last build,
  plus the linker section sizes. CI fails the board leg when a task or section
  grows past [tools/stack_budget.json](../../../tools/stack_budget.json).
  The figure is a static estimate, not a bound. Pointer calls follow reviewed
  rules and an uncovered one counts as zero, ROM code counts as zero, and
  recursion is cut and flagged, see `pixi run stack-budget --help`. The check
  also fails when a source file the image links calls `xTaskCreate` for a task
  it does not track, with a stack size that differs from the budget file, or
  in a form it cannot parse (a lambda entry or a task name in a variable). The
  ESP-IDF tasks `ipc0` and `ipc1` are not covered, the help has figures (#297).
- **Measured.** The logger prints two lines to serial and the LOG ring 60 s
  after boot, then hourly. `parquet mem` on the USB console prints them at
  once from the board task, so it answers even while the storage worker is busy.
  `DIAG tasks` gives the bytes never used on each task stack (`os-board`,
  `parquet-sd`, `os-lan`, `os_ble_error`, `nimble_host`, `tcpip`, `esp_timer`,
  `sys_evt` and `os-upload`, with `-1` for a task that is not running). `DIAG heap` gives
  free, minimum free and largest free block for internal, DMA capable and PSRAM
  heap. `dma_min` reads at or below the real low, see
  [the logger README](../../../firmware/common/logger/README.md). Nothing new crosses BLE or LAN except these lines in `LOG_TAIL`.

Bench recipe, about 75 min.

1. Flash a checked image and note its `os-build-sha256.json` hash. A high water
   mark only grows until the next reset, so do not reset the board until step 4.
2. Wait for the first `DIAG tasks` line (60 s after boot) as the idle baseline.
3. Exercise the deep paths. Sync a full day over BLE, then over LAN, run
   `parquet flush`, and let one rotation window close a file (default 900 s, at most 1 h).
4. Opening the CH343 console resets this board and clears the marks, so read
   them without a new serial session. Wait for the hourly report and pull it
   with `pixi run ble-sync log`, or keep one capture running from before step 1
   with its stdout redirected to a file. Send `parquet mem` only from a console
   session that was already open.
5. Record the smallest value seen per task and heap below, with the date,
   image hash and what was exercised. A task with less than a quarter of its
   stack left (os-board has 12,288 B) is a finding to raise on issue #61.

| Date | Image hash | Exercised | os-board | parquet-sd | os-lan | os_ble_error | nimble_host | tcpip | esp_timer | sys_evt | internal_min | internal_largest | dma_largest | psram_largest |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
