# Firmware security and deployment hardening

This boundary applies to both native ESP-IDF 6.1.1 logger adapters. The retained
Waveshare diagnostic starts no BLE/LAN/file-sync service. Native source/build
and host tests establish the controls below; physical native pairing, flash/NVS
retention, radio and storage behavior still require qualification. Historical
Arduino bench results remain tied to their recorded board/image identities.

## First flash image

A release holds one first flash image per board for factory boards
([First flash](first-flash.md)). It carries the bootloader, partition table,
blank otadata and app of the CI build and no byte of NVS, `app1`, the core dump
or the flash archive, so it ships no setting and no per device secret. A new
board makes its own PIN, LAN token, Thing id and device id salt on first boot.
`tools/first_flash.py` fails the build on a key, token or build path shape in
the bytes. The image is not signed. `SHA256SUMS` and the build attestation are
its only proof of origin. Writing it erases the whole flash, so the
`first-flash` task reads the board itself and refuses one whose flash shows an
OpenSensor settings namespace or firmware identity. The backup, the comparison
of the whole flash with it and the erase share one connection with no reset. That guard stops mistakes. It does not stop a
person who holds the cable.

## Implemented

- BLE uses LE Secure Connections and bonding. Display-equipped CoreS3 devices show a fresh random passkey per pairing attempt. Display-less devices use a random per-device six-digit fixed PIN stored in NVS; operators can replace it with `ble.pin`, and legacy installations that still contain the retired default rotate it at boot, and `SET_CONFIG` refuses the retired default with `ERROR` 12 `detail="ble.pin"`.
- BLE configuration does not return the fixed PIN or Wi-Fi PSK. LAN bearer tokens are 32 random bytes, returned only over an authenticated BLE link, can be rotated, and are never included in CONFIG JSON or normal logs.
- Wi-Fi is off until enabled/provisioned; LAN runs only while connected and `lan.on` is enabled. Driver credentials use RAM storage and `oscfg` alone persists them. Constant-time token comparison and a bounded three-client pool preserve independent sessions; rejected/full-pool challengers do not evict authenticated peers.
- Finalized files are structurally checked and immutable. Interrupted `.partial` files are moved under `/output/quarantine/` at startup or right after a same-boot failure, never silently repaired, published, or deleted. Bounded status counters expose total quarantine files and bytes across boots without exposing filenames.

## Development versus production

The current image is a development/field-trial firmware, not a hardened production image.

- LAN sync is authenticated but plaintext TCP. A bearer token does not provide confidentiality, server identity, forward secrecy, or protection against a LAN sniffer. The client sends the token first and in clear text, before the board has proved anything. So any device that answers at the expected address, or that copies the mDNS announcement with its `thash`, receives a token that also allows SET, reboot and OTA. Take the address from an authenticated Bluetooth link and reserve it in the router, see [Find the address](client.md#find-the-address). Use it only on a trusted WPA2/WPA3 network, disable `lan.on` when unnecessary, rotate the token after suspected exposure, and use BLE for provisioning. TLS is not claimed for LAN sync: certificate/trust provisioning and ESP32-S3 memory, latency, and coexistence effects must be designed and measured first. Cloud upload (#144, [decision 0006](decisions/0006-upload-to-any-object-storage.md)) uses verified TLS to the object store, with one exception, plain HTTP to a private IPv4 address behind an explicit owner flag. It is off until the owner sets a target, and only CoreS3 has upload bench evidence (#297).
- Wi-Fi PSKs, BLE PINs, and LAN tokens are stored in NVS. The upload secrets (access keys, source.coop keys and SAS strings, NVS namespace `osup`, [decision 0006](decisions/0006-upload-to-any-object-storage.md#threat-model)) are stored the same way. This board currently has no verified flash encryption, so physical flash access can expose them. Native diagnostics log pairing mode only; random digits are displayed through the pairing UI and the fixed PIN is available only through the explicit physical owner command. Production deployments must restrict physical/serial access.
- `ble.pair=none` is encrypted Just Works without authenticated MITM protection and is for controlled development benches only.
- Six-digit BLE passkeys have limited entropy. Per-device generation removes a universal credential but does not make an unattended, physically exposed device resistant to determined nearby guessing or physical extraction.

## Serial console

Anyone who can reach the board port can run the documented owner commands in
[OSLogger](../../firmware/common/logger/README.md) and the
[UART owner provisioning](ble-sync-protocol.md#physical-uart-owner-provisioning)
section. The commands that destroy data or change the configuration need the
six digit device PIN (`ble.pin`) since #171.

- `parquet erase-archive <pin>` erases the archive.
- `parquet factory-reset <pin>` runs the [factory reset](#factory-reset).
- `parquet config-hex <pin> <hex>` changes configuration through the
  SET_CONFIG handler.
- `parquet wifi-profile` prints the Wi-Fi SSID and password only in an owner
  build with `CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE=y`. The option is off in
  every shipped image, where the command answers
  `OS WIFI_PROFILE ERROR reason=disabled`.
- `parquet owner-pin` still reads out the fixed owner PIN with no credential,
  on boards in fixed pairing mode only. A headless owner has no other way to
  learn the PIN the commands above ask for.
- `parquet time` sets the clock, and `parquet list` and `parquet get` copy
  finalized files, with no credential.

The PIN is compared in constant time over all six digits and is never echoed.
A refusal logs `OS PIN ok=0 command=<verb> reason=malformed|wrong|locked
failures=N retry_after_s=N`. Three failures in a row are free, then every
further attempt waits a lockout of 30 s that doubles per failure up to 15 min.
A locked attempt is refused without a compare and does not count. The count
lives in RTC_NOINIT memory with a magic and a check word, and a boot that
finds the magic and the check word intact keeps the count and starts the
lockout again in full. A power cycle clears it. It is never written to NVS,
which would wear the flash. A good PIN or a factory reset clears it.

Whether the count survives a reset from the cable is not proven yet. The
ESP-IDF guide promises RTC_NOINIT contents only across deep sleep, and
`esp_attr.h` says the data is kept after a restart. On a board whose USB to
UART bridge drives EN from DTR and RTS (Waveshare V2, CrowPanel) that reset
is a chip reset like the EN button, and the RTC slow memory may or may not
keep its bytes through it. Until bench step 3 of #277 has passed on one bridge
board and one USB-Serial-JTAG board (CoreS3, Waveshare ePaper-3.97), treat the
lockout as lasting only until the next reset. The host test proves only that
an intact block is kept and that a bad magic or check word starts at zero.

**Threat model.** The PIN gate stops accidents and casual use of a borrowed or
found cable, such as a bench script that sends the wrong command or a visitor
who types `erase-archive`. It does not stop a person who holds the cable on a
fixed mode board, since `parquet owner-pin` prints the PIN for that board, and
it does not stop anyone who can run `esptool read_flash`, since NVS holds the
PIN, the PSK and the token in plain bytes while flash encryption is off.
Treat physical access to the port as owner access.

**Secrets in RAM.** A serial line or a SET_CONFIG request that carries the
PIN, a PSK or a token never enters the FreeRTOS command queue, whose slots
keep their bytes after `xQueueReset`. It waits in one worker owned slot, the
queue carries only a marker, and the slot is wiped once served, or when an
archive erase or a factory reset drops its marker. The slot values live in
PSRAM. A console line goes from the console buffer straight into its slot,
with no copy on a task stack. When the PSRAM allocation for the slots fails
at boot (`PARQUET ERROR operation=allocate mem=psram ... purpose=serial-secret`
or `purpose=control-secret`), every secret line and every SET_CONFIG is
refused for that boot. A board that is not set up yet then cannot be set up
over BLE or with `parquet config-hex` until a restart allocates the slots.
Every wipe goes through the one helper
`opensensor::wipe_bytes` (`firmware/common/src/os_wipe.h`), whose volatile
stores the compiler cannot drop. `pixi run privacy-test` fails when another
file defines its own wipe loop.

**TLS session material in PSRAM.** Every telemetry image sets
`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` (#297), because internal DRAM next to
Wi-Fi, NimBLE and the SD DMA reservation cannot hold the TLS buffers. mbedTLS
then allocates its contexts and record buffers in PSRAM
(`heap_caps_calloc` with `MALLOC_CAP_SPIRAM` in `components/mbedtls/port/esp_mem.c`),
so the TLS session keys and the plaintext of each upload request, its
authorization header or SAS query included, sit there while a session runs. The `MBEDTLS_MEM_ALLOC_MODE`
Kconfig help in ESP-IDF 6.1.1 (`components/mbedtls/Kconfig`) recommends
internal memory from a security view, and calls external PSRAM a safe choice
on the ESP32-S3 only when hardware flash encryption is on, which also
encrypts PSRAM (`docs/en/security/flash-encryption.rst`, External RAM).
Flash encryption is off on every board here, so PSRAM is not encrypted and a
person with a probe on the PSRAM bus could read that material. This adds
little to the exposure above, because NVS already holds the PSK, the PIN, the
LAN token and the upload secrets in plain bytes that `esptool read_flash`
reads with no probe at all. Treat physical access as owner access here too.

## Factory reset

`parquet factory-reset <pin>`, on the physical serial port only, returns a
device to first boot setup for a resale or a hand over (#170). It runs in the
storage worker, in this order.

1. Finishes the open Parquet file under the old Thing id. A file that cannot
   finish stays `.partial` and the next boot quarantines it.
2. Stops acquisition and cancels the flash copy back.
3. Clears the BLE bonds. While BLE runs the NimBLE host clears its store.
   When BLE never started, or failed to start, the bonds are still in NVS
   `nimble_bond`, because the boards build with
   `CONFIG_BT_NIMBLE_NVS_PERSIST=y`, so the reset erases that namespace
   directly. BLE off is never a skip. A clear that finds the host busy or
   not done within 5 s is a failed step.
4. Wipes the RAM copies of the settings and erases every key of NVS `oscfg`
   (the `cfg` record with the Wi-Fi SSID and PSK, the PIN and the LAN token,
   the `owner` and `setup` records and any older single keys), of `osup`
   (the upload target and its secrets, [decision 0006](decisions/0006-upload-to-any-object-storage.md))
   and of `nvs.net80211`. The last is the Wi-Fi driver's own store, where a
   driver running with `WIFI_STORAGE_FLASH` keeps the station SSID and PSK
   (ESP-IDF v6.1.1 example `examples/wifi/wifi_nvs_config` names the keys
   `sta.ssid` and `sta.pswd`). This firmware runs the driver with
   `WIFI_STORAGE_RAM`, but an image flashed before it may have left a PSK
   there. Each is a namespace erase with `nvs_erase_all`, never a raw
   partition erase, and every namespace is tried even after one fails.
5. Removes every file in `/flash/osup/`, the upload CA slot files.
6. Writes a new Thing id to NVS `parquet/thing` and a new device_id salt to
   `parquet/devsalt`, and clears the PIN gate count.
7. Logs `OS FACTORY_RESET ok=0|1 bonds=cleared|erased|busy|timeout|error
   settings=erased|config|upload|wifi ca=none|removed|error
   thing=renewed|<stage> device=renewed|<stage> file=closed|partial
   reboot=1`. `ok=1` only when the bonds, the settings, the CA files, the
   Thing id and the salt all worked. A `.partial` file is not a failure,
   its rows are kept. A failed step does not stop the later ones.
8. Waits 500 ms for the line to leave, wipes both secret slots and any parked
   request, since PSRAM keeps its bytes over a software restart, and restarts.

The order is fixed in `firmware/common/logger/src/os_logger_factory_reset.h`.
`pixi run privacy-test` runs it with a fake and checks that the device steps
call the real functions and that no step removes a file outside `/flash/osup/`.

The next boot is a first boot. It makes a new PIN and LAN token, starts with
Wi-Fi off and location unset, and waits for setup before it stores a row
(decision record 0005). It keeps the SD archive, the flash fallback files,
finalized Parquet and the quarantine, which hold owner data under the old
Thing id, and erases none of them. `parquet erase-archive <pin>` removes the
card archive as a separate step. The reset leaves NVS `osflash` and `osdump`
and the core dump alone. Clear the dump with
`pixi run coredump-read <board> <port> --erase`. The RAM log ring that feeds
`LOG_TAIL` survives a chip reset, so power cycle the board after a reset to
drop older lines.

NVS only marks the erased entries as erased, so the old bytes stay on the chip
until NVS reclaims their page. A reset does not protect the old PSK or token
from someone who reads the flash before that happens. Rotate the Wi-Fi
password when that matters.

## Identity on the wire

- `device_id` in rows, footers, `info` and `HELLO` is the first six bytes of
  SHA-256 over `opensensor-device-id-v1`, a 16 byte random salt in NVS
  `parquet/devsalt` and the Wi-Fi MAC (#172). A published file no longer
  names the factory MAC, and two devices never share an id. A factory reset
  makes a new salt. The BLE public address is still the factory Bluetooth
  address, so a radio observer in range can still read the hardware address.
- The mDNS `_ossync._tcp` TXT record holds `proto`, `thash` and `fw`. `thash`
  is the first eight hex digits of SHA-256 over `opensensor-mdns-thing-v1` and
  the Thing id, so the LAN no longer sees the Thing id or the MAC. A LAN peer
  that already knows a Thing id can compute its `thash`, so the record hides
  the id but does not make the service unlinkable to it.

## Not implemented or verified

This repository does **not** claim secure boot, flash encryption, signed OTA, anti-rollback, protected key storage, remote attestation, sensor calibration, SD-card encryption, or power-loss endurance. The logger has an authenticated LAN OTA (#40), but images are not signed and rollback is off, see [OTA](#ota). Do not burn eFuses as part of normal development; irreversible provisioning needs a separate production design, recovery plan, and hardware verification.

The owner can already sign app images with a local key that never leaves the owner machine, see [local app signing](development.md#local-app-signing). Devices do not check those signatures until #40 enables it with an owner-approved bootloader reflash.

## OTA

The logger takes a new app image over an authenticated LAN session (#40). The
wire rules are in [LAN OTA](ble-sync-protocol.md#lan-ota). This section covers
what that does and does not protect.

- The LAN bearer token is the only authentication. Anyone with the token can
  stage an image. The device checks the chip, the project name, the app
  version, the ESP-IDF image check and a SHA-256 that the sender declares.
  None of these prove who built the image. Treat the token like a flashing
  cable.
- Images are not signed, and the device does not check signatures. Signed apps
  (`CONFIG_SECURE_SIGNED_APPS_*`) or Secure Boot change the bootloader, so they
  wait on an owner approved bootloader reflash.
- Rollback is off. `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` changes the
  bootloader too, so it waits on the same reflash. Without it the bootloader
  boots a staged image even when it crashes, and a crash loop needs USB to
  recover. In ESP-IDF 6.1.1 the rollback transitions exist only under that option
  (`bootloader_utility.c` lines 392 to 448).
- The boot self test still marks a healthy app valid. This is safe with
  rollback off. In ESP-IDF 6.1.1 `esp_ota_set_boot_partition` writes the new
  otadata entry as `ESP_OTA_IMG_UNDEFINED` (`esp_ota_ops.c` lines 127 to 135),
  and `esp_ota_mark_app_valid_cancel_rollback` only rewrites the running
  slot's state to `ESP_OTA_IMG_VALID` (lines 1179 to 1222). After a USB flash
  otadata is blank, `esp_ota_get_state_partition` returns `ESP_ERR_NOT_FOUND`
  (lines 1282 to 1312), and the self test skips the mark. Once rollback is on
  the same mark keeps a healthy image.
- `esp_ota_begin` refuses the running slot (lines 155 to 230), so an upload
  never overwrites the app that is running. NVS, otadata outside the boot
  pointer and the SD archive are never written.
- The Waveshare logger and diagnostic images share the project name
  `opensensor_waveshare`. A diagnostic image pushed to a logger is accepted.
  The diagnostic has no LAN, so that board needs USB to get back.
- An image older than the running app is refused (#40). The device reads
  both app versions (`esp_app_desc_t::version`, from `git describe` of a
  release tag such as `v1.2.0`, or `v1.2.0-3-gabc1234` for a later commit)
  and orders them as Semantic Versioning 2.0.0 plus the commit count, in the
  first chunk and again from the slot before the boot partition moves. An
  equal version is allowed and an image version that does not parse is
  refused. A board running an untagged build has no version to order against,
  so it takes any image and logs that the rule is off, see
  [LAN OTA](ble-sync-protocol.md#lan-ota). This guards against a mistaken
  downgrade only. Images are not signed, so a token holder can write any
  version string into an older image. Enforced anti-rollback needs signed
  images and `secure_version` in eFuse, which needs the bootloader reflash
  and eFuse writes. Both wait on an owner decision.
- A staged image can be cancelled only by the session that staged it while
  that session is open. Once it closed, any token holder may cancel it.
- There is no LAN or BLE core dump endpoint. A core dump holds each task's
  TCB and the live part of its stack, from the saved stack pointer up, which
  can hold the Wi-Fi PSK, the LAN token or the device PIN. It does not hold
  .bss, .data or the heap, because `CONFIG_ESP_COREDUMP_CAPTURE_DRAM` stays
  off and `tools/check_idf_target.py` fails a board build that turns it on.
  `pixi run coredump-read` reads it over USB serial only and prints the backtraces
  without memory. esp_coredump writes the flash read to a temporary file and
  leaves it behind when decoding fails, so the tool points TMPDIR at a private
  0700 folder and removes it on every path. The partition stays on the board
  unless the owner passes `--erase`, and the erase runs only after a good
  read.
- The GNSS reader keeps raw coordinates out of the dump (#172). Only Waveshare
  V2 runs it. The reply line lives in a .bss buffer, and the UART driver ring
  buffer is on the heap. The only parse runs in `parse_line`, which zeroes its
  `Reading` on every exit, and `line_fix` then calls `scrub_stack` from the
  same frame, which zeroes 2 KiB of the dead parse and H3 frames before the
  task reads or blocks again. `pixi run stack-budget --check` fails a board
  build whose scrub frame no longer covers the `parse_line` subtree with a
  256 B margin (2080 B over 1472 B on the 2026-11-21 build), and
  `pixi run gnss-test` checks the source with mutants. A dump can still hold
  a position when the panic hits during a parse, in the reader task or in a
  task on the other core while the reader parses. The 32 B at the top of the
  scrub frame are register save area and are not zeroed. No board run has
  decoded a dump to confirm any of this yet.

Before production, define a manufacturing/provisioning ceremony, unique device ownership transfer and reset behavior, debug-port policy, TLS trust lifecycle, update signing/rollback, secret rotation/revocation, and destructive power-cut/full-card/removal tests on the exact board and card SKUs.
