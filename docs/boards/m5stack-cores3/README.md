# M5Stack CoreS3 board references

The current [CoreS3 application](../../../firmware/esp-idf-cores3/README.md)
uses native **ESP-IDF 6.1.1** with M5Unified **0.3.1** and M5GFX **0.3.1**
components. A [short native run](bench-verified.md#board-1-first-native-esp-idf-flash-and-readback)
verified 20 MHz SD logging/readback, sensors, RTC/network time and retained
settings/bonds. The newest dated record is
[2026-12-30, v6.49 with version 0.2.0 of the spec](bench-verified.md#2026-12-30-switch-to-version-020-of-the-spec-343),
one hour with no lost row inside the run and uploads to source.coop. Phone transfers and
durability remain unqualified. Earlier
results belong to their identified historical Arduino images. The optional M134 contains
PMSA003; its wiring is distinct from Waveshare/PMS5003T.

Use the [native build/flash workflow](../../../firmware/esp-idf-cores3/README.md#current-build-and-flash-workflow)
and [shared development guide](../../shared/development.md) for current source.
The development guide describes the native workflow; dated Arduino API/build commands and resource figures [remain historical](../../history/README.md).

| Topic | File |
| --- | --- |
| Wiring, power, onboard peripherals, boot | [Hardware](cores3-hardware.md) |
| Current native build and component pins | [Application workflow](../../../firmware/esp-idf-cores3/README.md), [shared development](../../shared/development.md) |
| Native drivers/runtime | [Development](cores3-development.md) |
| Arduino era app, toolchain and radio notes | [History](../../history/README.md) |
| Wi-Fi/BLE/ESP-NOW | [Wireless](cores3-wireless.md) |
| microSD, SPI and recovery | [Storage](cores3-storage.md) |
| Optional add-ons | [Add-ons](addons.md), [M134/PMSA003](addon-air-quality.md) |
| Dated native/historical image measurements and limits | [Bench record](bench-verified.md), [compression experiment](compression-benchmark.md) |

The [shared contracts](../../README.md#shared-contracts) apply to both board targets. Results in the CoreS3 bench record do not establish Waveshare behavior.

## Internal flash archive

The `spiffs` data partition at 0xc20000 (0x3e0000 bytes, 3.875 MiB) is a FAT
volume mounted at `/flash`. With no usable card the logger writes Parquet there
and copies each file to the card once one is Ready, see [decision record 0004](../../shared/decisions/0004-flash-fallback-archive.md).
`firmware/esp-idf-cores3/sdkconfig.defaults` enables it. It holds roughly 19
hours of the CoreS3 schema. Nothing is proven on the bench yet.

## Settings storage fault

NVS holds the Thing id, the pairing PIN, Wi-Fi and the board settings. When it
does not start, the CoreS3 records no data and starts no radio. The screen
shows "Settings storage error" in red with the code, and the board does nothing
else. The serial console prints this line at boot and again every 30 seconds.

```text
DIAG ERROR operation=nvs-init error=<code> erased=false
```

To recover, follow these steps in order.

1. Read the serial line with `pixi run monitor <checked port> 115200` and note
   the code.
2. Never erase the flash or the NVS partition. That destroys the Thing id and
   the owner's settings.
3. Run the [identification and backup sequence](../../../AGENTS.md#before-any-physical-flash-write),
   then flash the current release with `pixi run cores3-flash <checked port> <backup>`.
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
cannot load, the CoreS3 records no data and starts no radio for that boot.
The screen shows "Settings storage error" in red with `thing-id stage=<stage>` and `error=<code>` below it.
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

- **Static.** `pixi run stack-budget --image cores3/bringup --path` prints each
  tracked task's deepest call path from the GCC call graphs of the last build,
  plus the linker section sizes. CI fails the board leg when a task or section
  grows past [tools/stack_budget.json](../../../tools/stack_budget.json).
  The figure is a static estimate, not a bound. Pointer calls follow reviewed
  rules, one without a rule fails the check, and recursion is cut and
  flagged, see [task stacks](../../shared/development.md#task-stacks). The check
  also fails when a function has no frame data, and when a source file the
  image links calls `xTaskCreate` for a task it does not track, with a stack
  size that differs from the budget file, or in a form it cannot parse (a
  lambda entry or a task name in a variable).
- **Measured.** The logger prints two lines to serial and the LOG ring 60 s
  after boot, then hourly. `parquet mem` on the USB console prints them at
  once from the board task, so it answers even while the storage worker is busy.
  `DIAG tasks` gives the bytes never used on each task stack (`cores3-board`,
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
   `parquet flush`, and let one 15 minute window close a file.
4. Read the marks with
   `pixi run parquet-device command --port <checked-port> 'parquet mem'`,
   which returns after the `DIAG heap` line. This tool does not
   restart the app when it opens the port, but other programs can, see
   [opening a native USB port](../../shared/development.md#opening-a-native-usb-port).
5. Record the smallest value seen per task and heap below, with the date,
   image hash and what was exercised. A task with less than a quarter of its
   stack left (cores3-board has 16,384 B) is a finding to raise on issue #61.

| Date | Image hash | Exercised | cores3-board | parquet-sd | os-lan | os_ble_error | nimble_host | tcpip | esp_timer | sys_evt | internal_min | internal_largest | dma_largest | psram_largest |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2026-12-22 | `6e42d176` (21ca104) | BLE and LAN sync, `up.test`, five windows closed and uploaded, uptime 4,332 s | 12156 | 16200 | 5020 | 3372 | 4512 | 1584 | 3020 | 1256 | 13760 | 7680 | 7424 | 7340032 |
| 2026-12-22 | `fa749ab7` (34c23980, #311) | BLE and LAN sync, `up.test`, windows closed and uploaded, 66 minutes. `os-upload` 3416 | 12252 | 15768 | 5016 | 3372 | 4608 | 1584 | 3020 | 1256 | 19020 | 13824 | 13824 | 7340032 |
| 2026-12-22 | `98827422` (7cc68720, #324) | BLE copy of 40 files, then LAN copy of 260 files, about 27 s of overlap, with flushes and uploads. The log lacks about the last 30 s. `dma_min` 6612, `os-upload` 3372 | 12044 | 16264 | 5020 | 3372 | 4608 | 1584 | 3916 | 2024 | 14400 | 8192 | 8192 | 7208960 |
| 2026-12-23 | `e6984914` (7a7ab99d, #329) | Rows, six files closed and uploaded, 65 s of LIVE over BLE, 79 minutes, no file copy. `dma_min` 12824, `os-upload` 5036 | 12156 | 16632 | 5168 | 3372 | 5376 | 1728 | 3916 | 2024 | 20612 | 14336 | 14336 | 7340032 |
| 2026-12-30 | `addca1fc` (cf2bf827, #343) | Rows, five files closed and uploaded, short BLE reads, 61 minutes, no file copy. `dma_min` 12964, `os-upload` 5068 | 12252 | 16680 | 5200 | 3372 | 4768 | 1584 | 3916 | 2024 | 20752 | 13824 | 13824 | 7208960 |
