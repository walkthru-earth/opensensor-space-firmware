# CoreS3 native ESP-IDF logger

The current source is a pure **ESP-IDF 6.1.1** application, firmware identity
**`idf-cores3-parquet-v6.40`**, with an **81-column** CoreS3 schema
`cores3-telemetry-v6` and dictionary `cores3-telemetry-v9`. The original 77
columns retain their order and types. Four nullable location fields follow,
`h3_cell_id`, `h3_resolution`, `location_source` and the WKB Point `geometry`.
Since v6.12 the two UTC instants are `event_time_utc_us` and
`clock_anchor_utc_us`, INT64 microseconds annotated `TIMESTAMP(MICROS, UTC)`,
and every leaf carries Parquet `field_id` = its 1-based dictionary position
(see [mobile migration](../../docs/shared/mobile-migration.md)). Each `FIELD`
row ends with its LIVE key and its LIVE float decimals, so the dictionary
SHA-256 `336d7e6c…` covers the LIVE key map and precision. `bringup/main.cpp` owns board setup, sensors, display and native
UART; `bringup/telemetry_logger.cpp` supplies the OSLogger adapter. M5Unified
**0.3.1** and M5GFX **0.3.1** are native IDF components; there are no Arduino
APIs or Arduino component in the application. Location uses the optional shared
component over embedded-h3-location **v2.1.0** with official H3 **4.6.0**.
Shared connectivity uses native
NimBLE/Wi-Fi/netif/SNTP and managed mDNS **1.16.0**. These stable release pins
were checked on **2026-12-17**. M5 0.3.0 renumbers display rotation, so the
screen now uses rotation 0, and `charging_status` maps the new charge state API
to the same codes. LZ4 is vendored **1.11.0**. The
[development guide](../../docs/shared/development.md#host-and-toolchain) records
the latest-release pin policy and qualification scope.

**The newest dated native readback is the 2026-10-26 reflash of main 689bb61**,
with the Thing id, null location columns and the `geo` footer key. See the
[dated image and limits](../../docs/boards/m5stack-cores3/bench-verified.md#main-689bb61-usb-reflash-thing-id-and-first-geo-footer-2026-10-26).
The first native v6.9 run on 2026-10-09 is in the
[same record](../../docs/boards/m5stack-cores3/bench-verified.md#board-1-first-native-esp-idf-flash-and-readback).
Phone transfers, sustained display/card arbitration and power-cut durability
remain unqualified. Arduino era measurements keep their own image identities,
see [History](#history).

Native build/host gates passed on **2026-10-09**; see the
[shared validation table](../../docs/shared/development.md#native-migration-validation-2026-10-09).

## Current build and flash workflow

```sh
pixi install
pixi run idf-setup
pixi run cores3-build
pixi run telemetry-contract-test --sanitize
```

The shared SDK source/tools pin is in `../../tools/idf-dependencies.lock`;
managed board dependencies are in
[`components/os_cores3/idf_component.yml`](components/os_cores3/idf_component.yml). Board defaults
select **16 MB QIO flash**, **8 MB Quad PSRAM**, the **USB Serial/JTAG console**
and the existing custom partition offsets. Build wrappers verify the dictionary,
vendor hashes and generated target configuration. Ephemeral output is in
`build/bringup/`; retain image/ELF copies, hashes and captures in ignored
`artifacts/` before a physical run.

The custom 16 MB partition table has two 6 MB OTA application slots, NVS, OTA state, a core-dump partition and a data partition labelled `spiffs` (3.875 MiB at 0xc20000). That partition is a FAT volume holding the internal flash fallback archive, used only while no card is usable ([decision record 0004](../../docs/shared/decisions/0004-flash-fallback-archive.md)). Measurement data belongs on microSD.

A board with its factory firmware starts with
[First flash](../../docs/shared/first-flash.md), not with this task.

Before any write, complete the [exact-board identification and full-backup sequence](../../AGENTS.md#before-any-physical-flash-write).
Confirm the matching full backup is **16,777,216 bytes**, then use:

```sh
pixi run cores3-flash <checked-port> backup/m5stack-cores3-flash-<timestamp>.bin
```

This uses pinned Pixi esptool and the validated `flash_args` to flash the
verified build without an implicit rebuild or NVS erase. Keep the `parquet`
namespace with its `thing` key and the unread old `station` key, and keep every
key, value type and partition offset. Since v6.16
(#93) settings live in the `oscfg` namespace and nothing is copied from the old
one. It starts empty after that reflash, so the pairing mode and PIN, the
display flag, Wi-Fi on, the SSID and password, the `lan.on` switch (back to its
default of on), the LAN sync token, the location and the NTP settings must be
provisioned again, as on a new board. CoreS3 installs no sensor policy, so it
stores no sensor identity to lose. Bonds survive the reflash and the phone may
cache the old GATT table, so forget the board in the phone's Bluetooth settings
and send `ble.clear_bonds=1` before pairing again. The old settings and crash
log namespaces stay in flash with the old Wi-Fi password and LAN token, and
only a full flash erase removes them. Do not erase Thing identity,
credentials or owner data to make pairing pass. Native USB full-flash readback
uses esptool's default baud. 921600 corrupted an earlier measured read. Never
write eFuses or format SD.

## Native board ownership and qualification

CoreS3 M5Unified/M5GFX own the display and existing SPI2 bus. The native SDSPI
adapter attaches the SD device to that bus instead of creating another SPI
controller owner; application locking and completed display DMA retain the
shared-bus ordering. The board owns power sequencing, PMSA003 UART GPIO18/17,
IMU/light/touch acquisition and BM8563 RTC callbacks. OSLogger owns the
10-second monotonic deadline and the sole archive worker after startup.
Missing measurements and unknown UTC remain null; finalized Parquet remains
immutable and interrupted `.partial` files remain retained.

The SD adapter reserves one **4 KiB internal DMA buffer before radios start**
and lends it to ESP-IDF through `sdmmc_host_t::dma_aligned_buffer`. It stays
allocated for the mount, avoiding per-transfer DMA allocations when FatFs
buffers live in PSRAM. Eight-sector chunks retain bounded multi-block reads
and writes. A failed mount keeps the reservation, so a card inserted after
radios start is meant to mount with it. That late insertion still needs a
CoreS3 bench run (#168). If no buffer could be reserved, the first failed
remount logs `DIAG sd remount=false status=dma_buffer_unavailable`, and only
that one. Once a reservation succeeds, it lasts for the rest of the boot.
This follows the pinned
[ESP-IDF 6.1.1 SD transfer guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/storage/sdmmc.html#unaligned-buffer-performance);
the automatic allocation flag applies to non-SPI initialization, so this
SDSPI adapter supplies its own buffer.

Shared connectivity now prefers PSRAM for Wi-Fi/lwIP packet storage, with
**sixteen static RX and eight static TX DMA buffers**, **32 dynamic RX buffers**
and **32 cached TX buffers**.
Software packets and TCP allocations use PSRAM first, with internal fallback.
The TCP send buffer and window are **23,040 bytes per socket** each, for three LAN
clients, plus SDK metadata. Startup and finalized-file logs report DMA free,
largest-block and minimum-free values. These bounds follow the SDK's
[PSRAM Wi-Fi guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-guides/wifi-driver/wifi-performance-and-power-save.html#using-psram);
actual peak memory, radio coexistence and transfer rates require board evidence.

Location starts unset. Owner provisioning supplies a cell and optional
declared ISO country code. The resolution is fixed at **8** (#139), and only the
resolution 8 parent of the cell is persisted. Its centre supplies the
`geometry` WKB Point, alongside `h3_cell_id`, `h3_resolution` (always 8) and
`location_source`. Each queued sample owns its location
snapshot, and location/country changes finalize the old file before writing
new-location rows. Existing files retain their original schema and metadata.
See [time and location policy](../../docs/shared/time-and-location.md).

Wi-Fi time synchronization prefers router DHCP option 42 and configured local
servers, with public fallback enabled by default. CoreS3 can still restore its
offline RTC anchor or accept authenticated host time; no successful anchor means
null UTC. Hardware qualification must cover router/local/public transitions and
location changes as well as RTC behavior.

Qualify USB startup with no connected reader, display/card arbitration, optional
sensor and RTC behavior, secure BLE pairing/long reads, mDNS/LAN transfers and
byte-identical finalized-file readback on the native image. Record date, image
hash, readback and limits in the [board bench record](../../docs/boards/m5stack-cores3/bench-verified.md).
The existing host readback commands and phone wire protocol remain applicable:

```sh
pixi run parquet-device command --port <checked-port> 'parquet status'
pixi run parquet-device sync-time --port <checked-port>
pixi run parquet-device command --port <checked-port> 'parquet list'
```

## Recovery

The original 16 MB UIFlow image is preserved under `backup/`. `pixi run restore --board m5stack-cores3 --port <checked-port> backup/<matching-file>.bin` writes it back and is destructive, so name the image explicitly. Never write eFuses or raise the esptool baud on this board.

## History

The Arduino era build, bench and phone integration notes for this board
moved to [CoreS3 Arduino app history](../../docs/history/cores3-arduino-app.md).
