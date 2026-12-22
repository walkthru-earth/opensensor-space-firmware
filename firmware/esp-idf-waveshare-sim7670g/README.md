# Waveshare V2 native ESP-IDF / PMS5003T logger

The current source is pure **ESP-IDF 6.1.1**, firmware identity
**`idf-waveshare-parquet-v2.39`**, with **88-column** schema
`waveshare-sim7670g-telemetry-v7` and dictionary `waveshare-sim7670g-telemetry-v10`.
The original 52 columns retain their order and types, with four nullable
location fields (`h3_cell_id`, `h3_resolution`, `location_source` and the WKB
Point `geometry`) and, since v2.7, six battery health columns appended (raw SOC,
CRATE, gauge STATUS flags, hibernation, `battery_health_state` and
`battery_minutes_to_empty`) and, since v2.34, 26 columns of an optional SEN63C
and SPS30 (#292). The shared `power/` classifier reports
unknown, external power likely, ok, low, critical or settling. A critical
entry asks the storage worker to finalize the open file once per discharge,
with bounded retries while the card is busy. It never resets or sleeps. Thresholds are
uncalibrated and have no bench evidence yet. Since v2.6 the UTC instants are `event_time_utc_us`
and `clock_anchor_utc_us` with `TIMESTAMP(MICROS, UTC)`, and every leaf
carries Parquet `field_id` = its 1-based dictionary position (see
[mobile migration](../../docs/shared/mobile-migration.md)). The board has two native variants:
`logger/main.cpp` for the full application and `diagnostic/main.cpp` for the
retained UART/read-only TF fixture. `board_io.*` owns native UART, I²C, SDMMC
and indicator adapters. There are no Arduino APIs or Arduino component.
Shared radio code uses native NimBLE/Wi-Fi/netif/SNTP and managed mDNS
**1.16.0**. The RGB adapter uses led_strip **3.1.1**. These stable versions
were checked on **2026-12-17**. LZ4 is vendored **1.11.0**, and this board
has no M5Unified/M5GFX dependency. The optional shared location component uses
embedded-h3-location **v2.1.0** with official H3 **4.6.0**.

**Native hardware qualification is partial.** A short native USB and SD
readback of v2.15 on 2026-10-26 is in the
[bench record](../../docs/boards/waveshare-esp32-s3-sim7670g/bench-verified.md#main-689bb61-usb-reflash-thing-id-and-first-geo-footer-2026-10-26).
Phone sync, GNSS fix, endurance and power-cut durability remain unqualified.
Arduino era SD, sensor, battery
and pairing observations stay tied to their recorded images, see
[History](#history). Host tests and source migration do not establish native
hardware behavior.

Native build/host gates passed on **2026-10-09**; see the
[shared validation table](../../docs/shared/development.md#native-migration-validation-2026-10-09).

## Current build and flash workflow

```sh
pixi install
pixi run idf-setup
pixi run waveshare-build              # logger
pixi run waveshare-build diagnostic   # UART/read-only TF fixture
pixi run waveshare-contract-test --sanitize
```

The shared SDK pin is in `../../tools/idf-dependencies.lock`. Variant manifests
[`components/os_waveshare_logger/idf_component.yml`](components/os_waveshare_logger/idf_component.yml)
and [`components/os_waveshare_diagnostic/idf_component.yml`](components/os_waveshare_diagnostic/idf_component.yml)
with their CMake files select the required native components. Defaults select
**16 MB QIO flash**, **8 MB OPI PSRAM** for the logger, **no PSRAM** for the
diagnostic, and the **UART0 console at 115200 through CH343**. USB CDC is not
the console. Existing custom partition offsets are preserved. Build wrappers
check vendor/dictionary hashes and generated target configuration; ephemeral
outputs are in `build/logger/` or `build/diagnostic/`. Retain reviewable
binaries, ELF files, hashes and captures in ignored `artifacts/`. ELF source
paths are relative to the repo root, so run `addr2line`, `gdb` and the core
dump tools from there.

A board with its factory firmware starts with
[First flash](../../docs/shared/first-flash.md), not with this task.

Before any write, complete the [exact-board identification and full-backup sequence](../../AGENTS.md#before-any-physical-flash-write)
for **V2.0**, including a matching **16,777,216-byte** full backup. Flash the
verified selected variant without an implicit rebuild or NVS erase:

```sh
pixi run waveshare-flash <checked-port> backup/waveshare-sim7670g-v2-flash-<timestamp>.bin
pixi run waveshare-flash <checked-port> backup/waveshare-sim7670g-v2-flash-<timestamp>.bin diagnostic
```

Keep the `parquet` namespace with its `thing` key and the unread old `station`
key, and keep every key and value type. Since v2.10 (#93)
settings live in the `oscfg` namespace and nothing is copied from the old one.
It starts empty after that reflash, so the pairing mode and PIN, the display
flag, Wi-Fi on, the SSID and password, the `lan.on` switch (back to its default
of on), the LAN sync token, the sensor identity (`sensor.vendor`,
`sensor.model`, `sensor.serial`, `sensor.batch_candidate`), the location and
the NTP settings must be provisioned again, as on a new board. Until the sensor
identity is set again, Waveshare files carry no sensor identity and
`pm25_batch_candidate_status` stays 0, disabled. Bonds survive the reflash and
the phone may cache the old GATT table, so forget the board in the phone's
Bluetooth settings and send `ble.clear_bonds=1` before pairing again. The old
settings and crash log namespaces stay in flash with the old Wi-Fi password and
LAN token, and only a full flash erase removes them. Do not erase Thing
identity or settings. Never write eFuses or format TF.

## Native board ownership and qualification

The V2 adapter owns PMS5003T UART1 at **9600 8N1, RX GPIO1 / TX GPIO2**,
one-bit SDMMC **CLK5 / CMD4 / D0=6** mounted at `/sd`, MAX17048 I²C
**SDA15 / SCL16**, and RGB **GPIO38**. It keeps the explicit
`kBatteryInstalled` setting and read-failure/null behavior. Charger state has
no verified ESP32 signal. An optional SEN63C (0x6B) and SPS30 (0x69) share the
gauge bus at 100 kHz. `logger/sensor_bringup.h` probes, starts and polls them
on the board task, and an absent one writes status 0 and nulls. The header 5 V
is USB VBUS only, so the PMS5003T and the SPS30 are off on battery. See
[wiring, power and bench steps](../../docs/boards/waveshare-esp32-s3-sim7670g/i2c-sensors.md). Modem data and camera remain outside this logger.
From v2.17 the logger reads GNSS from the SIM7670G on `UART_NUM_2`, ESP TX
GPIO18 and RX GPIO17 at 115200, after latching the modem enable GPIO21 high.
A moving Thing labels each row with the fresh GNSS cell (`location_source`
2) or nulls, a fixed Thing keeps its configured cell. See
[hardware](../../docs/boards/waveshare-esp32-s3-sim7670g/hardware.md) and
[moving Things](../../docs/shared/time-and-location.md#moving-things-and-gnss).
OSLogger owns the 10-second monotonic sampling and sole archive worker;
there is no external RTC anchor. Raw PM/temperature/RH and optional sensor
identity/batch candidate semantics retain the existing dictionary contract.

Both variants reserve a heap-owned **4 KiB internal DMA transfer buffer** before
mounting TF and lend it to ESP-IDF for **eight-sector chunks**. The single card
owner keeps it for the whole boot, also after a failed mount. When the boot
reserved it, a card inserted after radios start is meant to mount with it.
That still needs a board run (#168). Both variants report `dma_buffer=0|1` in
`OS TF`. Only the logger remounts, so only the logger logs `OS TF
remount=false reason=dma_buffer_unavailable`, once, on the first failed
remount after the reservation failed. This prevents
per-transfer DMA allocation when FatFs buffers live in PSRAM. The logger's
shared connectivity prefers PSRAM for Wi-Fi/lwIP packets and uses **sixteen
static RX and eight static TX DMA buffers**, **32 dynamic RX buffers** and
**32 cached TX buffers**, with a TCP send buffer and window of **23,040 bytes**
each. The diagnostic has no radios or PSRAM. These changes
use the pinned SDK's [SD buffer API](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/storage/sdmmc.html#unaligned-buffer-performance);
native Waveshare throughput/coexistence remains unqualified.

Location starts unset. Owner provisioning supplies a cell and optional
declared ISO country code. The resolution is fixed at **8** (#139), and only the
resolution 8 parent of the cell is persisted. Its centre supplies the
`geometry` WKB Point, alongside `h3_cell_id`, `h3_resolution` (always 8) and
`location_source`. Each queued sample owns its location
snapshot, and cell or country changes split RAM batches and
files, preserving older file metadata. See
[time and location policy](../../docs/shared/time-and-location.md).

Wi-Fi time synchronization prefers router DHCP option 42 and configured local
servers, with public fallback enabled by default. Authenticated host time still
works offline. This board has no external RTC: every boot starts with null UTC
until a real host or network anchor is accepted.

Qualify console startup, physical OPI PSRAM, TF read/write, sensor warm/stale
nulls, gauge readings, indicator behavior, secure pairing, Wi-Fi provisioning,
mDNS/LAN transfer and immutable USB/BLE/LAN file readback on the native image.
Record date, image hashes, readback and limits in the [board bench record](../../docs/boards/waveshare-esp32-s3-sim7670g/bench-verified.md).
Only one host process owns the console at a time. Physical owner/provisioning
helpers retain the existing protocol and keep credentials out of artifacts:

```sh
pixi run parquet-device command --port <checked-port> 'parquet status'
pixi run parquet-device sync-time --port <checked-port>
pixi run owner-pin --port <checked-port>
```

## Headless pairing and local provisioning

The logger starts BLE without a display. On first use, shared settings generate a per-device random **fixed** pairing PIN; existing NVS settings remain authoritative. Retrieve it only through the physical checked UART:

```sh
pixi run owner-pin --port <checked-port>
```

The PIN bypasses the debug ring and has no BLE/LAN retrieval opcode. Do not retain its output in captures or artifacts. The normal phone CONFIG path configures Wi-Fi; Wi-Fi is off until enabled. To copy Wi-Fi SSID/PSK and Wi-Fi/LAN enable flags from another owner-controlled OSLogger console:

```sh
pixi run provision-usb --source-port <source-checked-port> --port <waveshare-checked-port>
```

This explicit command writes destination settings. Credentials stay in host memory and are not printed or saved; pairing PINs, LAN tokens and Thing identities remain per device. BLE and token-authenticated LAN support the existing protocol; file sync needs no internet or SIM. Only one host process may own each serial port.

## History

The Arduino era build, measurement contract and bench notes for this board
moved to [Waveshare V2 Arduino app history](../../docs/history/waveshare-sim7670g-arduino-app.md).
