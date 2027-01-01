# Waveshare ESP32-S3-ePaper-3.97 bench record

**Scope, 2026-11-20.** The native ESP-IDF 6.1 logger image for the Waveshare
ESP32-S3-ePaper-3.97 (SKU 33810) with a Sensirion SEN63C. Each entry names
the image it ran and its limits. Nothing moves into the board README as a
claim without a dated entry here.

**Read each capture for a crash before it counts.** See the rule in
[development](../../shared/development.md#lan-ota-and-core-dump-readback).

## Image identity, 2026-11-20

- Firmware `idf-epaper397-parquet-v0.1`, schema and dictionary
  `waveshare-epaper-397-telemetry-v1`, 39 columns.
- dict digest
  `a19c450b6fc5bc4bb76e9b52e03aa75bee05cd3c1505d961771279366c820439`, desc
  digest `5ef08e04a98cc572a350914b10ae554e85a2823ac923e8c0037b7d376e93f3ac`.
- `pixi run epaper397-build` and `epaper397-contract-test --sanitize` pass.
  The app image sits in a 6 MiB (0x600000) OTA slot with 73% free.

## Identification and backup, 2026-11-20

- Owner unit on the ESP32-S3 USB-Serial/JTAG, `/dev/cu.usbmodem112301`.
- `chip` read ESP32-S3 (QFN56) rev v0.2 with embedded PSRAM 8 MB (AP_3v3).
  `flash-id` read manufacturer 0x46 device 0x4018, 16 MB. `efuse` read
  only, secure boot off and USB JTAG enabled. No eFuse was written.
- Full 16,777,216 byte backup
  `backup/waveshare-epaper-397-flash-20261120T131039Z.bin`, SHA-256
  `281c4ab0a8e954428f7d76a6b34bcc249497d748ec42514eed45b789850befc4`,
  matching the 16 MB that `flash-id` reported.

## First flash and boot, 2026-11-20

- The factory partition table had a 0x6000 byte NVS, so
  `pixi run epaper397-flash` refused the backup ("backup NVS region
  differs"). The owner had allowed wiping the factory firmware, and later the
  same day waived the backup for this round. The helper was not changed.
- After `check_idf_target.py --verify-manifest` passed, the image was written
  with `esptool write-flash @flash_args` from `build/logger` at 115200 baud.
  It wrote the bootloader, partition table, otadata and app at 0x0, 0x8000,
  0xe000 and 0x10000, with no `erase-flash`, and every region was hash
  verified.
- Image `App version: 704270f-dirty`, ELF SHA-256 starting `f6688ecad`, app
  1,690,816 bytes. The dirty tree held the bring-up screen cleanup committed
  next as `cc94f13`.
- The 75 s boot capture (`artifacts/boot-2026-11-20.log`, ignored) shows
  - `OS MEMORY flash_bytes=16777216 psram_physical_bytes=8388608 psram_ok=1`
  - `OS PMIC chip=tg28 found=1 chip_id=0x4a`, `OS POWER vbus=1 battery=0`
  - `OS I2C scan bus=internal count=5 addresses=0x18,0x34,0x51,0x6b,0x70`
  - `OS DISPLAY ready=1 panel=ssd1677 width=800 height=480`, then
    `OS DISPLAY refresh=full ok=1 ms=2531` about 70 s after boot
  - `OS I2C scan bus=sensor count=1 addresses=0x6b` and `OS SEN6X present
    product=SEN63C version=5.2 match=1`, then `OS SEN6X started`
  - `OS TF mounted=1 size_bytes=31457280000 bus=sdmmc width=4
    format_attempted=false`
  - `PARQUET STAC sidecar=true`, `PARQUET BEGIN
    schema=waveshare-epaper-397-telemetry-v1 columns=39`
  - `OS READY logging=1 mounted=1 display=1 sensor=1`
  - rows 0 to 6 at 10 s with `dropped=0`, no panic and no reset.
- `PARQUET RTC state=unusable-or-absent`. The PCF85063 answers but was never
  set, so UTC stays null.

Open findings from this boot.

- One `PARQUET ERROR operation=worker-stall seconds=5 state=running` while the
  storage worker mounted the 32 GB card, before the first row. Logging went
  on and no row dropped. Not investigated.
- The first SEN63C status read after the start showed `co2_error=1`
  (0x00001000), cleared, and the next reads were 0. The CrowPanel saw the same
  after a reset inside the CO2 conditioning window.
- The SEN63C ran on the ESP32-S3 internal pull-ups only, which is not a
  qualified setup. Add the 10 k pull-ups.

## IMU orientation hook, 2026-11-20

- Commit `b76abc6` adds the QMI8658A accelerometer (0x6B) and
  `board::read_orientation()`. Built only, image SHA-256
  `85e61438ae432006fd1cbe20c1ec8534c679b7cff6b97e1410245ce68436dd47`, app
  1,692,896 bytes. The board was no longer on USB when this image was ready,
  so it is not flashed yet and no `OS IMU` line has been captured.
- The IMU to panel axis map is provisional. The owner test in the board
  README confirms or fixes it.

## Shared e-paper UI, 2026-11-20, built only

- The bring-up screen is gone. The panel runs the shared
  `firmware/common/epaper_ui` pages at the 800 x 480 layout with the Large
  fonts, through the `epd::Ssd1677` panel driver, the four GPIO keys and the
  `ospanel/ui` settings blob. Rotation Auto feeds the cached accelerometer
  read to the shared orientation tracker.
- Built only, never flashed. The app image built from the working tree before
  these commits is 1,760,368 bytes (0x1adc70), 67,472 bytes more than the IMU
  hook image, with 72% of the 6 MiB slot free. Rebuild from the merged commit
  before flashing, the App version then names that commit.
- The dict and desc digests are unchanged. `os-ui` measures 3,344 bytes
  static worst case in its 8 KiB stack.
- `pixi run epaper-ui-test` holds the board profile to the host 800 x 480
  profile and checks that the tracker, fed the board's raw axes, settles on
  the rotation that `board::quarter_turn()` implies for each of the four
  poses, and keeps the last one while the device lies flat. This proves the
  host logic only, not the axis table on the real board.
- The SSD1677 partial window refresh and its ms are not measured. The
  profile keeps `full_ms=2531` from the first boot and 0 for the unmeasured
  fast and partial times.

## Header battery and IMU x sign, 2026-11-21, built only

- The shared header draws a battery icon and percent when the board reports
  a battery. The board task polls the PMIC every 30 s and the UI reads the
  cache. The charging plus reads STATUS2 0x01 bits 7:5 as XPowersLib
  `isCharging()` does. Without a battery the header is unchanged, and every
  CrowPanel golden frame in `pixi run epaper-ui-test` still matches.
- `kImuToPanel.x` sign flipped to -1 after the owner reported that Auto
  turned the picture the wrong way round, with `az` about -19000 lying face
  up. IMU y keeps its sign. The static_asserts and the host poses moved with
  it.
- Built only, never flashed. Neither the icon on the glass nor the flipped
  rotation on the device is shown yet. The owner test in the board README
  still confirms the axis table.

## Battery detection and VBAT mask, 2026-11-21, built only

- The owner reported `OS POWER vbus=1 battery=0 battery_mv=null
  battery_percent=null` from the main `11f7cf0` image with a LiPo attached,
  so the header drew no battery icon. The firmware never set the TG28
  battery detection bit, register 0x68 bit 0, which the Waveshare demo sets
  through XPowersLib `enableBattDetection()` in its `axp_init()`.
- The boot now logs 0x68 as found in `OS PMIC ... bat_det=0x..`, sets bit 0
  (`battery_detect=on|failed`) and then turns on the ADC. The 30 s power poll
  prints `OS POWER` again when the read result, VBUS, the battery flag or
  the presence of a percent differs from the last line. How long detection
  takes to settle is unverified, no official TG28 or AXP2101 datasheet was
  found.
- VBAT now takes 5 bits from 0x34 (mask 0x1F) as XPowersLib
  `readRegisterH5L8()` does for `getBattVoltage()`, where it took 6. A value
  under 8,192 mV reads the same.
- Built only, never flashed. The app image built from the working tree is
  1,845,200 bytes (0x1c27d0) with 71% of the 6 MiB slot free, and
  `pixi run stack-budget --image epaper397/logger --check` passes. Whether
  0x68 bit 0 was clear on this board, and whether setting it makes STATUS1
  report the battery, is not shown yet.

Not shown yet. The UI pages, keys and settings popup on the glass, the
picture turning with the device under Auto, partial refresh, the IMU lines on
device, battery operation, the RTC set and kept
across a power cut, SEN63C values against a reference, BLE and LAN sync, OTA,
endurance and power-cut durability.

## Battery detection on the glass, 2026-11-21

- Same unit and port. `chip`, `flash-id` and `efuse` read the same MAC
  `44:b1:76:b6:a1:2c` and 16 MB flash. No eFuse was written. Full
  16,777,216 byte backup
  `backup/waveshare-epaper-397-flash-20261121T185645Z.bin`, SHA-256
  `15c4e3adede33b082c128a504f1657ba8dd3868cc79c4cc53ba169512230d213`.
- Image `App version: 8b1d70f` (main after #241), written with
  `pixi run epaper397-flash`, every region hash verified.
- The 75 s capture (`artifacts/flash-8b1d70f-20261121/epaper397-boot.log`,
  ignored) shows `OS PMIC chip=tg28 found=1 chip_id=0x4a ldo_enables=0xff
  bat_det=0x01 battery_detect=on adc=on error=none`, then `OS POWER vbus=1
  battery=0 battery_mv=null battery_percent=null`, and `SELFTEST
  result=healthy`.
- So 0x68 bit 0 was already set before this boot wrote it. The missing
  detection bit was not why the board reported no battery. With detection
  on, STATUS1 bit 3 stays clear, so the TG28 sees no cell on its battery
  pin. The owner has a LiPo attached. Waveshare documents three alike MX1.25
  headers on this board, the lithium battery, the RTC backup battery and the
  speaker, and only the first one charges and powers the board.
- Not shown yet. Where the owner LiPo is plugged in, its polarity and its
  protection state, and a header battery icon on the glass.

## Fixed digit slots, 2026-11-21

- Same unit and port, identity read again as above. Full 16,777,216 byte
  backup `backup/waveshare-epaper-397-flash-20261121T191041Z.bin`, SHA-256
  `61d908f52d81b511e4ecd7dd77893c4bf0cd85c6738c6b841923d30488d17e51`.
- Image `App version: a662d1a` (main after #242), app 1,846,624 bytes,
  written with `pixi run epaper397-flash`, every region hash verified.
- The 75 s capture (`artifacts/flash-a662d1a-20261121/epaper397-boot.log`,
  ignored) shows `SELFTEST result=healthy reason=ok sd=pass sensor=pass
  radio=pass`, rows at 10 s with `dropped=0`, and `OS DISPLAY
  refresh=partial ok=1` at 652 to 653 ms. `OS POWER` still reads
  `battery=0`.
- Not shown yet. The digits on the glass, whether a change from one to two
  whole digits leaves no half digit behind, and any energy saving.

## 2026-12-21, main 21ca104, long run, SEN63C product type and free DMA memory

Same owner unit, MAC `44:b1:76:b6:a1:2c`, reflashed from `a662d1a` to `main`
at `21ca104`. All times are UTC, the work ended on 2026-12-22 at about 01:14.
There were ten writes, three of `21ca104` and seven of temporary bench images
that never merge. Each write had its own `ports`, `chip`, `flash-id`, `efuse`
and 16,777,216 byte backup after a confirmed `parquet flush`, and esptool
verified the hash of each region. Secure boot and flash encryption are off. The
backup that still holds `a662d1a` is
`backup/waveshare-epaper-397-flash-20261221T231948Z.bin`, SHA-256
`e8885dd699f37ee6ee7f41f93646fd954d47e0b43743f2b36b2bb15b63941c8f`.

- Image `opensensor_epaper397.bin`, SHA-256
  `2379d22fab3617db4a8c94d66bb90b1659971099973f3a37f34fe919074ae08d`, app
  version `v0.0.1-rc.1-38-g21ca104`, 2,148,048 bytes. The board ends on it.

| Check | Result |
| :--- | :--- |
| Boot | `SELFTEST result=healthy reason=ok sd=pass sensor=pass radio=pass`, `PARQUET TIME ... source=rtc`, then `source=network` |
| Sampling | 450 rows in 75 minutes, sequence 8 to 457 with none missing, intervals 9.95 to 10.03 s, `dropped=0` |
| Files | Five finalized, rows 0 to 367 with no gap |
| Display | 21 full refreshes at 2,533 to 2,537 ms and 429 partial at 653 to 669 ms, all `ok=1` |
| Battery | Charges on USB. `OS POWER` at each boot read 3,410 mV and 0 percent at 23:03, 3,477 mV and 3 percent at 23:28, 3,632 mV and 15 percent at 00:47, 3,661 mV and 18 percent at 01:13, all with `vbus=1 battery=1`. No log line prints the charging bit. In November the board reported `battery=0` |
| Heap at 32 s and to the end of the run | `internal_free=18527 internal_min=11140 dma_free=10739 dma_min=3352 dma_largest=7424` at 32 s. `dma_min` stayed at 3352 |
| Upload | Blocked. `UPLOAD config gen=0 on=0 complete=0`, no target is stored |

### SEN63C product type (#292)

A temporary bench image read the sensor bus, idle and measuring. Get Product
Type (0xD002) answered `00085700`, Get Product Name (0xD014) `SEN63C`, sensor
firmware 5.2, every CRC correct. `identify()` of codecs v1.2.0 returned no
variant for it. With codecs commit `3dbcdd283ed504608a41ae10a28d8e2afb549d3d`
it returned variant 2, the SEN63C. That fix is merged there but not released,
and this firmware does not pin it yet.
Added on 2026-12-31. The firmware now pins codecs version 1.3.0, commit
`851453e2dc6074d3967994ba7bf4d6acc7461839`, which has the fix. No board calls
`identify()`, and this record is not a test of the new pin.

### Free DMA memory fell since a662d1a

With Wi-Fi on, `a662d1a` had `dma_free=25215` and `dma_min=20932` at 152 s.
`21ca104` has 10,739 and 3,352.

**`dma_min` reads low.** `heap_caps_get_minimum_free_size()` in the pinned
ESP-IDF adds the lowest free size of each heap region, and those lows need not
happen at the same moment. Temporary images with heap hooks recorded the real
low, and the largest free DMA block at that moment.

| Temporary image, one boot each, 45 s | Real free low | Largest block at the low | `dma_min` | `dma_free` | `dma_largest` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `21ca104` plus the hooks | 5,507 | 3,328 | 3,352 | 9,683 | 7,424 |
| Same, upload `scratch` buffer in PSRAM | 11,587 | 10,752 | 11,220 | 15,919 | 15,360 |
| Same, `os-upload` task not started | 17,967 | 15,360 | 15,644 | 22,263 | 19,456 |

- The steady loss is mostly the `os-upload` task. Its 12,288 byte stack is
  internal RAM and is taken at boot even with no upload target.
- Static internal RAM also grew. The heap starts 8,144 bytes later in the link
  map, `_heap_low_start` 0x3fcb9880 in `a662d1a` and 0x3fcbb850 in `21ca104`.
  6,221 of them are the `scratch` buffer in `os_upload_device.cpp`. The
  `a662d1a` map comes from a host build made for this comparison.
- The low itself came 8.4 to 8.8 s after boot in all three images. The
  `parquet-sd` task reads internal flash through wear levelling into a PSRAM
  buffer, and `esp_flash_read` takes a temporary 4,096 byte internal buffer.

The hooks use some internal RAM of their own, so compare the rows with each
other and not with the clean image. #311 fixed this on 2026-12-22, see the
next entry.

Not tested. BLE and LAN sync, because this Mac is not bonded with the board.
Upload and TLS. Both memory changes in one image. The picture on the glass, a
full charge, the board running from the battery, and a power cut. Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-22-bench-21ca104/`.

## 2026-12-22, upload memory fix (#311)

**Correction, 2026-12-22.** These images carry the `dma_low` hook, which can
overflow the stack of the `ipc0` task while Bluetooth starts. It crashed later
images, see [below](#start-crashes-from-the-dma_low-hook). No panic is
in the logs of the starts below. That does not prove them clean, since an
overflow can damage memory without a crash.

Same owner unit, on three heads of #311 before its merge as `98c2b8f`, 02:16 to
04:26 UTC. Upload stays off, no target is stored. There were three writes, each
after the full pre-flash sequence with its own 16,777,216 byte backup and a
confirmed `parquet flush`. The backup before the first write is
`backup/waveshare-epaper-397-flash-20261222T021802Z.bin`, SHA-256
`748d974ce8ab7cdb2e4197d7756ef75e4f30a04e0705c804a98f4b1f4ab12203`. The board
ends on `73cee970`.

| Head | Used for | Image SHA-256 |
| :--- | :--- | :--- |
| `0d95c5f1` | First boot and 27 minutes of rows | `78f6420a665e730e747bc9f4c50cb5acb0e2f1f50d67e2896132cb139c4cffb3` |
| `34c23980` | Clean boot and the long run | `2432ffb74c6ba84ff90cd6fd1346f50ddb24ecfd7708020558c7fa6c4357c0f8` |
| `73cee970` | Short run | `afb98b39e2652b1fc7b9ac37028c8fb6d28ceb4f8295db2c935f36bc4f28993e` |

| Free DMA memory, upload off | `21ca104` | `34c23980` at 62 s | `34c23980` at 61 minutes | `73cee970` at 62 s |
| :--- | ---: | ---: | ---: | ---: |
| Real low, hook image, then `dma_low` | 5,507 | 27,851 | 27,651 | 27,903 |
| Largest block at that low | 3,328 | 27,648 | 26,624 | 27,648 |
| `dma_min` | 3,352 | 27,584 | 27,340 | 27,584 |

`dma_min` and `dma_low` are two measures. `dma_min` adds the lowest free size of
each heap region. `dma_low` is the lowest total seen right after an allocation
since the logger started. The hook image counted from the start of the boot,
and its low came 8.8 s after boot, when the logger already ran.

- Clean boot on all three heads, `UPLOAD task=ready`, no task start,
  `os-upload=-1`, `SELFTEST result=healthy`.
- The flash archive read at boot no longer takes a 4,096 byte buffer. `dma_low`
  is 556 bytes below `dma_free` at 62 s.
- Long run on `34c23980`, 458 rows in 76 minutes, 66 of them beside the CoreS3.
  Sequence 7 to 464 with none missing, 9.94 to 10.03 s, `dropped=0`, no
  watchdog line. All 22 full and 436 partial refreshes report `ok=1`.
- Short run on `73cee970`, 11 minutes of rows with none missing.
- The battery read 3,956 mV and 72 percent at the last boot, on USB.

Not tested. Upload and TLS, BLE and LAN sync, a fetch from the flash archive and
the time it takes, the picture on the glass and a power cut. Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-22-bench-pr311/`.

## 2026-12-22, display frames in PSRAM (#315), panel temperature and #319

Same owner unit, 05:11 to 08:08 UTC. Each write had the full pre-flash
sequence, its own 16,777,216 byte backup and a confirmed `parquet flush`. The
backup before the first write is
`backup/waveshare-epaper-397-flash-20261222T051114Z.bin`, SHA-256
`54bb4621f4c9da1d6458a4e333b336bfbfe9d09ddd8026f341117c991e56dc28`.

| Head | Used for | Image SHA-256 |
| :--- | :--- | :--- |
| `7e278717`, #315, v0.11 | Compare with `73cee970`, 600 rows | `cf1103a047898ee659d891711e007b818a283da76dccac6ce1573d3dd77b9b56` |
| Temporary, on `7e278717` | Panel temperature | `18859a3e444afdf100a4cf4b5b1512ae248ad65df6fba906a2f8a651dafea473` |
| `2835fdb4`, #319, v0.13 | First look, stopped by the crash | `9cd7f16729a3c4019f48047419b3fff40260178989a1dc5d808a33c64cf1584d` |

### Start crashes from the dma_low hook

**4 of 9 starts crashed, boot 38 to 46.** Boot 39 and 40 on `7e278717`, boot 43
on the temporary image and boot 45 on `2835fdb4`. Each was a `LoadProhibited`
panic in the task `ipc0` about 2 s after the start, while Bluetooth took its
interrupt. The board restarted by itself and the next start ran, once after two
crashes in a row. No row was stored yet, so none was lost.

| Core dump | `2835fdb4`, boot 45 | `7e278717`, boot 40 |
| :--- | :--- | :--- |
| Lowest address of the `ipc0` stack, 1,280 bytes | 0x3fcba8dc | 0x3fcbaacc |
| Saved stack pointer | 0x3fcba8b0 | 0x3fcbaaa0 |
| Below the stack | 44 bytes | 44 bytes |

`esp_heap_trace_alloc_hook` from #311 walked the whole heap inside the
allocation of `esp_intr_alloc`. The stack ran over the header of its own heap
block. The same walk then read that header, which held the address of
`btdm_intr_alloc`, and followed it to a bad address. An interrupt frame of 240
bytes at the deepest point fits these numbers. The dumps do not hold that frame,
so this last part is not proven.

The first report on #315 said that no start crashed. That was wrong, three
crashes were in short captures nobody had searched.

### Display frames in PSRAM (#315)

Compared with `73cee970` on the same day. All values come from starts that ran
on.

| Check | `73cee970` | `7e278717` |
| :--- | ---: | ---: |
| `dma_free` and largest block at 62 s | 28,319 and 27,648 | 28,319 and 27,648 |
| Partial refresh | 102, 653 to 668 ms, mean 657.2 | 200, 651 to 666 ms, mean 657.4 |

- 210 rows, sequence 7 to 216, and later 390 rows, sequence 225 to 614, none
  missing.
- No watchdog, SPI or `display-show` line.

### Long full refreshes and the panel temperature

A full refresh takes about 2.5 s or about 4.5 s. The long one came more often
as the night went on, none of 44 on `21ca104` and the temporary images built on it,
none of 11 on `0d95c5f1`, 2 of 24 on `34c23980`, 3 of 11 on `73cee970` and 26 of 31
on `7e278717`. These are all the `refresh=full` lines in the logs of the day.

The temporary image wrote the temperature to the panel controller by hand, six
full refreshes for each value.

| Temperature given to the panel | BUSY | Whole refresh |
| :--- | ---: | ---: |
| 24.0 C | 2,079 to 2,080 ms | 2,531 to 2,533 ms |
| 10.5 C | 4,079 to 4,080 ms | 4,530 to 4,532 ms |
| Read by the panel itself | 4,079 to 4,080 ms | 4,531 to 4,533 ms |

So the panel picks a waveform by temperature, and the long refresh is its choice
for a cool panel, no fault. The room was near 17 C. The panel temperature is not
logged and the switching point is not known. 376 rows ran beside the test, none
missing.

### First look at v0.13 (#319)

Boot 46, after the crash of boot 45. `SELFTEST result=healthy`. The refresh line
now ends with `busy_ms`, 4,079 for a full refresh of 4,539 ms and 519 to 520 for
partial ones of 645 to 666 ms.

| At 62 s | `7e278717` | `2835fdb4` |
| :--- | ---: | ---: |
| `dma_free` | 28,319 | 32,867 |
| Largest block | 27,648 | 31,744 |
| `dma_low` | 27,907 | 32,223 |
| `psram_free` | 7,585,900 | 7,657,608 |

The planned 20 minutes of rows stopped after two, because of the crash.

Not tested. The picture on the glass, keys, rotation, the fast refresh, upload,
BLE and LAN sync and a power cut. Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/`, folders
`2026-12-22-bench-pr315`, `2026-12-22-bench-pr319` and `2026-12-22-crash-ipc0`.

## 2026-12-22, boot crash fix (#323)

Same owner unit on the exact head `e3c24945760b44642fe4603d4e9fc66c5f2c8a17`,
merged as `8279af0c02f98b5e8ce1c124fba54abced5b433c` with the same files. Firmware
`idf-epaper397-parquet-v0.13`, image SHA-256
`d0696c7fece258a573b5471c185e4b167bcf05b5e5c21b86e5f771aa4a6eb313`. The flash had
the full pre-flash sequence, a confirmed `parquet flush` and its own 16,777,216
byte backup.

- **60 of 60 starts clean**, 13:43 to 13:53 UTC, boot 51 to 110, reset over USB. The
  images with the hook crashed in 4 of the 15 starts in the logs, boot 32 to 46, all 4
  from boot 38 on. Each start has its own log with one `App version`, `reset=11`, no
  gap in `boot_seq`, the right ELF, the card and Bluetooth up, and no panic, stack or
  heap message or error line. The core dump in flash is the old one of 21,344 bytes.
  Each start was cut after about 10 s, before row 0.
- **21 minutes after that**, sequence 0 to 127, none missing, `dropped=0`. Two files
  closed with their sidecars.
- **Free stack of the 1,280 bytes**, on a temporary image of the same head with one
  extra print, five minutes. `ipc0` kept 340 bytes and `ipc1` 568.
- `dma_free` was 33,159 at 62 s and 32,811 at 1,269 s, `dma_min` 32,040 at both.
  Upload was off.

Not tested. Upload, BLE and LAN sync, the picture on the glass and a power cut. Logs
are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-22-bench-hookfix/`.

## 2026-12-22, refresh BUSY time in the log (#319)

Same owner unit on the exact head `afd9e1830622bdc88a017680269a13715d51f72c`,
merged as `4f526344a8e62eef76d12bacab8f23edbd520ad1` with the same files. Firmware
`idf-epaper397-parquet-v0.14`, image SHA-256
`d834e335bbf6a47ae47434301b29b42b3068fb16de92534da6155de4feb38b03`. The flash had
the full pre-flash sequence, a confirmed `parquet flush` and its own 16,777,216
byte backup.

17 minutes from 14:17 UTC, one start, boot 112, no crash line,
`SELFTEST result=healthy`. Sequence 0 to 100, none missing, `dropped=0`.

| Refresh | Count | `ms` | `busy_ms` |
| :--- | ---: | ---: | ---: |
| Full | 5 | 4,530 to 4,535 | 4,074 to 4,079 |
| Partial | 97 | 644 to 667 | 519 to 520 |

All 102 ended with `ok=1`. The full ones have the long waveform the panel picks when
it is cool, see [the temperature test](#long-full-refreshes-and-the-panel-temperature).

Not tested. The picture on the glass, the keys, rotation, the fast refresh, a failed
refresh, upload, BLE and LAN sync and a power cut. Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-22-bench-pr319b/`.

## 2026-12-22, larger SDK task stacks (#324)

Same owner unit on the head `7cc68720daaf34595f7c9846366464de35711670`. The merge
`3f9cc9f36c79f6bf727c8be4b616af35b4cb9675` has the same `firmware/` tree. Firmware
`idf-epaper397-parquet-v0.15`, image SHA-256
`e3d20d1910fc6397309bebbf353f87f02489a30a8e339e8f724ba543b52bff3c`, 2,150,784 bytes.

- **60 of 60 starts clean**, 15:14 to 15:24 UTC, reset over USB, boot 114 to 173.
  Each log has one `App version`, the right ELF, the card and Bluetooth up and no
  crash or error line. Each start was cut before row 0.
- **21 minutes after that**, sequence 0 to 127, none missing, `dropped=0`. All 129
  display refreshes ended with `ok=1`.
- `dma_min` was 27,940 and `dma_free` 29,795 to 29,611, with upload off.

Not tested. Upload, BLE and LAN copies, the picture on the glass and a power cut.
Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-22-bench-pr324/`.

## 2026-12-23, new names, lean columns and first upload (#329)

Same owner unit, MAC 44:b1:76:b6:a1:2c, on main
`7a7ab99de948fc05da874a71d6c712c42f38522d`, built clean as
`v0.0.1-rc.1-129-g7a7ab99d` with ESP-IDF 6.1.1. Firmware `idf-epaper397-parquet-v0.17`,
2,150,480 bytes, image SHA-256
`4a0334415290c4c16fbf1c1763a0513dd901ea4184fd6a293a7b207bd93f4d04`. The flash had
the full pre-flash sequence and its own 16,777,216 byte backup, and the hash of all
four regions was verified. The owner asked on 2026-12-22 for the
card to be wiped. That was done after all dated files were checked on the Mac and in
the store, the last time just before this flash. 52 `data_unsynced_*` files were never
uploaded. They were only copied to the Mac, and that copy is the only one known. The last
flush of the old image then left one Parquet file and its JSON with old names on the card.

The log was read up to 04:33 UTC, while the run went on.

- **First start**, boot 178. `PARQUET NAMES state=none`, `PARQUET SCAN files=0
  ignored_names=1`, 16 columns, `row_bytes=272`, `SELFTEST result=healthy`.
- **FLUSH and restart in one slot.** A FLUSH over BLE closed `data_0300` with 13 rows.
  `REBOOT` followed, boot 179 with `reset=3`. After two more starts boot 181 wrote
  `data_0300_02` with 14 rows. Both went up after the slot, in number order, at
  03:15:16 and 03:15:25 UTC, each before its Item.
- **Opening the serial port restarts this board.** Boot 180 and 181 came from a script
  that opens the port with DTR and RTS off, `rst:0x15` and `reset=11`. Rows 0 to 7 of
  boot 179 were only in memory and are lost. `pixi run capture` without `--reset` keeps both on and
  did not restart the board, see
  [opening a native USB port](../../shared/development.md#opening-a-native-usb-port).
- **Boot 181, 80 minutes from 03:12 UTC.** Sequence 0 to 481, none missing,
  `dropped=0`, one start, no crash or error line, jitter 60 ms at most.
- **A CO2 error at the start.** The SEN63C reported `status=0x00001000 co2_error=1`
  once, and 0 at the next read. Rows 2 and 3 have `sensor_status` 3 and null PM and CO2,
  from row 4 on it is 4. `SELFTEST result=healthy` came at 50 s and not at 30 s.
- **Files in source.coop**, the first upload from this board. Seven files, 477 rows
  of two boots, no gap inside a boot and no repeat, 387 rows up to `data_0400`. The five
  full files have 90 rows and 7,504 to 7,734 bytes. Size and SHA-256 equal the Items for all
  seven. Size and CRC equal the log for six, the line of the first is in no saved log.
- **Contents.** All 16 names, types and ids equal the registry, and the footer passes the
  contract check.
- **LIVE against the file.** 8 rows over BLE, all 10 columns that LIVE carries, 80
  values, none different after the rounding of LIVE.
- **Upload.** Seven Parquet files and seven Items, all `http=200`, `taken=0`.
- **Display.** 460 partial and 23 full refreshes, all `ok=1`.

| Upload on | 59 s | Lowest in 78 minutes |
| :--- | ---: | ---: |
| `dma_free` | 19,379 | 18,855 |
| `dma_min` | 18,756 | 13,920 |
| `dma_largest` | 18,432 | 16,384 |
| `internal_min` | 26,544 | 21,708 |
| `psram_min` | 7,244,096 | 7,201,740 |

The lowest free stacks were `os-board` 8,372, `parquet-sd` 17,096, `os-lan` 5,192,
`os-upload` 5,036, `nimble_host` 5,432, `esp_timer` 3,916, `os_ble_error` 3,364, `sys_evt`
2,016 and `tcpip` 1,592 bytes.

Not tested. BLE and LAN file copies, a card swap, a power cut, an unplugged sensor, a
factory reset, the keys, rotation and the picture on the glass. The log line
`state=first` is in no saved log. The old pair on the card was not compared byte for
byte after the update. Logs are in ignored
`firmware/esp-idf-waveshare-epaper-397/artifacts/2026-12-23-switch/`.

## 2026-12-29, first upload through the hosted target (#336)

**Image.** `idf-epaper397-parquet-v0.18`, App version
`v0.0.1-rc.1-136-g490e214d`, app image SHA-256
`4a100ce737332850c6e7ad2af072d61c427c9689b72b994aa1f63099c9635dec`. Flashed at
10:23 UTC by a normal update after a full backup of 16,777,216 bytes. The boot
said `SELFTEST result=healthy`, found 611 files on the card, formatted nothing
and kept the Thing id, the pairing and the upload target.

**Setup.** Target hosted by source.coop through Walkthru.Earth, on USB power and
the owner's Wi-Fi. The owner agreed to publish, and upload was turned on in the
app at 12:33:57 UTC. Serial was read from 11:53 to 13:33 UTC.

| Check | Result |
| --- | --- |
| Waiting files | 93 data files with their Items, 8,059 rows, all sent by 13:03:42 UTC. SHA-256 and size in each Item fit the public file |
| Names already in the store | 529, all skipped as `taken`. No data file or Item that was there before changed |
| Regular files | the two after the backlog, 13:00 and 13:15, went up by themselves |
| Public time range | starts at 2026-12-23T03:08:52.580126Z, before it was 2026-11-21T21:42:05Z (#346) |
| Addresses | `collection.json`, `README.md` and `AGENTS.md` name `data.source.coop`, and no public file names the gateway |
| Rows | sequence 537 to 1134 with no gap, `dropped=0` |
| Errors | none but the `reason=taken` lines, no crash and no restart |
| Lowest free memory | `internal_min=21600`, `dma_min=13812` bytes |

**Limits.** The log does not print the upload host, the target was read back in
the app. One board, one network and one hour of upload. A lost connection, a
restart during an upload and battery power were not tried. No board had run v0.19 at that time.

## 2026-12-30, switch to version 0.2.0 of the spec (#343)

Same owner unit, MAC 44:b1:76:b6:a1:2c, on main
`cf2bf827ed13a5b05cedb412fd417abd8e64a991`, built clean as
`v0.0.1-rc.1-148-gcf2bf827` with ESP-IDF 6.1.1. Firmware `idf-epaper397-parquet-v0.19`,
2,157,008 bytes, image SHA-256
`631a7660e27fa915d29d29f2b5ebc7ce0a1dce0284f1a29b095f57ce14104fc2`. The board ran v0.18
before. All times are UTC, and the work began in the evening of 2026-12-29.

| Time | Step |
| --- | --- |
| 23:16 | Upload idle with nothing waiting, then a FLUSH over BLE saved 8 rows |
| 23:16 to 23:17 | The checks before a flash and a full backup of 16,777,216 bytes, SHA-256 `49403a316f2aa9597108887aa0dc106ff3bcd6ee7b0196af75b3d3ed21883816` |
| 23:17 | A second flush over USB saved the one row since the restart |
| 23:18 | Flash by the normal task, the hash of all four regions was verified |
| 23:18 to 00:48 | Serial log of the new build, one start, boot 195 |

- **Start.** `SELFTEST result=healthy` at 30 s, 665 files found on the card, nothing
  formatted. The Thing id, the three bonds, the upload target and the other settings pages
  were the same as before. For the NTP page only the values after the update were read.
- **Rows.** Sequence 0 to 543, none missing, `dropped=0`, no crash and no error line. The
  first two rows have null PM and CO2, as the sensor was just starting.
- **Jitter.** One row came 273 ms late, sequence 432 at 00:30. A partial refresh of 1,078 ms
  and the upload of the quarter ran at that moment. The next row was on time, and no
  other row was later than 89 ms.
- **Display.** 518 partial and 26 full refreshes, all `ok=1`.
- **Upload.** Every file `http=200`, `taken` stayed at 529, and nothing waited at 00:47.

| New file | Rows | Bytes |
| --- | ---: | ---: |
| `day=29/data_2315_03` | 70 | 7,145 |
| `day=29/data_2330` | 90 | 7,502 |
| `day=29/data_2345` | 90 | 7,770 |
| `day=30/data_0000` | 90 | 7,848 |
| `day=30/data_0015` | 90 | 7,738 |
| `day=30/data_0030` | 90 | 7,651 |

All six were read back from the public store. The footer, the Item and the Collection say
0.2.0. Size, SHA-256 and row count fit the Item, and size and CRC fit the log. The sequence
goes on from file to file with no gap.

**Files of the old version.** `data_2315` and `data_2315_02` hold the 9 rows of the two
flushes. They are 0.1.0 and went up at 23:30, after the first Collection of 0.2.0. No row
is stored for the 89 s around the backup and the 40 s around the flash.

| Upload on | 62 s | 3,662 s |
| :--- | ---: | ---: |
| `dma_free` | 18,859 | 18,863 |
| `dma_min` | 14,688 | 14,348 |
| `dma_largest` | 15,360 | 15,360 |
| `internal_min` | 22,476 | 22,136 |
| `psram_min` | 7,128,880 | 7,116,632 |

Not tested. An update over the network, as the board was flashed over USB, a lost
connection or a restart during an upload, a card swap, a power cut, an unplugged sensor,
the keys, rotation, the picture on the glass, battery power and a way back to v0.18. This
bench copied no files over BLE or LAN, the phone check below did. Logs are in ignored
`artifacts/2026-12-30-v0.2.0-switch/`.

### Profile check, 2026-12-29 and 30

Seen by the spec lead, not by this bench, on files read from the public store. The
validator is stac-opensensor at [`1da66da5`](https://github.com/walkthru-earth/stac-opensensor/commit/1da66da505cd99ba89b2cbd3ccb8a211f9dbc7f4), release v0.2.0.

- **Files.** `day=29/data_2315_03` and `day=29/data_2330`.
- **Item.** `npm run validate` says ok for both.
- **Built again.** The Item made from the Parquet file with `npm run canonical` has no
  difference from the one of the board, for both files.

### Phone check, 2026-12-29

Seen by the mobile lead, not by this bench, from about 23:35 to 23:58 UTC on a OnePlus 7
Pro. The app was a test build of
[`c2c3f40b`](https://github.com/walkthru-earth/opensensor-space-mobile/commit/c2c3f40bc2a59e75cbead9dc2307e5fbbc9485e1),
whose files equal the merged commit
[`dbe1d6ec`](https://github.com/walkthru-earth/opensensor-space-mobile/commit/dbe1d6ec5cf1d98cc82cdaa0b636cd3cb22ab579)
of build 0.0.336.

- **Connection.** With the bond that was there, over Bluetooth and then over Wi-Fi. Live
  values came.
- **Files.** 41 files synced, and then the next new one. How many went over each way is
  not recorded.
- **History.** 70 rows of `data_2315_03`, 68 of them valid, average PM2.5 20.7. The file
  has 20.747.
- **Upload card.** Up to date, with 0 waiting.

**A fault of the app.** The normal app of that phone could not connect to this board,
before and after the update of the app. It knows the board by an older hardware id. The
fault is older than this firmware.

Not tested. A new pairing with the PIN, sync in the background, export and changes of the
upload settings.

## 2027-01-02, Auto rotation upside down in landscape

**Scope.** What a second board of this model showed with Rotation on Auto, before the
fix. It came with `idf-epaper397-parquet-v0.2`, an own build of 2026-12-14 from commit
`ca8edc3294d4d1d10ffb33811fb2ef7660e30a30`, and got v0.2.0 (v0.20) later that night. Both
have the axis table of 2026-11-21, right = -x and down = +y. The table below is from the
first one. Nobody looked at landscape on v0.2.0. The hash of neither image was written down.

| Position | Raw `ax`, `ay`, `az` | Log of the old table | Picture, seen by the owner |
| --- | --- | --- | --- |
| Landscape, USB-C socket on the right | -384, 13126, -9654 | `quarter=2` | upside down |
| Portrait, USB-C socket on top | -12227, 782, -8749 | `quarter=3`, `OS PANEL rotation=90 source=auto` | right |

- **The owner reported** that the picture is reversed in landscape and right in portrait.
  The two positions in the table are the ones with a log. The side of the socket was not
  written down. It comes from the values and the position of the chip.
- **The sensor** answers at 0x6b with ID 0x05 and revision 0x7c, as on the first board. At
  one of four starts the revision read 0x05. The cause is not known and the values were
  fine.
- **The log.** On v0.2.0, on its side and leaning back by 45 degrees, the board read about
  -10620, 720, -10630 and wrote an `OS IMU` line about twice a second, because `quarter`
  jumped between 3 and null. The picture stood still.
- **The first board** has Rotation fixed at 180 now, so the fault does not show there.

**The fix is not on a board yet.** The new table, right = -x and down = -y, gives rotation 0
for the first position and 90 for the second. Built and host tested only. The owner test in
the [board README](README.md#orientation) is still open.
