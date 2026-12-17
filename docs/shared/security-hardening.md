# Firmware security and deployment hardening

This boundary applies to both native ESP-IDF 6.1.1 logger adapters. The retained
Waveshare diagnostic starts no BLE/LAN/file-sync service. Native source/build
and host tests establish the controls below; physical native pairing, flash/NVS
retention, radio and storage behavior still require qualification. Historical
Arduino bench results remain tied to their recorded board/image identities.

## Implemented

- BLE uses LE Secure Connections and bonding. Display-equipped CoreS3 devices show a fresh random passkey per pairing attempt. Display-less devices use a random per-device six-digit fixed PIN stored in NVS; operators can replace it with `ble.pin`, and legacy installations that still contain the retired default rotate it at boot, and `SET_CONFIG` refuses the retired default with `ERROR` 12 `detail="ble.pin"`.
- BLE configuration does not return the fixed PIN or Wi-Fi PSK. LAN bearer tokens are 32 random bytes, returned only over an authenticated BLE link, can be rotated, and are never included in CONFIG JSON or normal logs.
- Wi-Fi is off until enabled/provisioned; LAN runs only while connected and `lan.on` is enabled. Driver credentials use RAM storage and `oscfg` alone persists them. Constant-time token comparison and a bounded three-client pool preserve independent sessions; rejected/full-pool challengers do not evict authenticated peers.
- Finalized files are structurally checked and immutable. Interrupted `.partial` files are moved under `/output/quarantine/` at startup or right after a same-boot failure, never silently repaired, published, or deleted. Bounded status counters expose total quarantine files and bytes across boots without exposing filenames.

## Development versus production

The current image is a development/field-trial firmware, not a hardened production image.

- LAN sync is authenticated but plaintext TCP. A bearer token does not provide confidentiality, server identity, forward secrecy, or protection against a LAN sniffer. Use it only on a trusted WPA2/WPA3 network, disable `lan.on` when unnecessary, rotate the token after suspected exposure, and use BLE for provisioning. TLS is not claimed for LAN sync: certificate/trust provisioning and ESP32-S3 memory, latency, and coexistence effects must be designed and measured first. The planned cloud upload (#144, [decision 0006](decisions/0006-upload-to-any-object-storage.md)) uses verified TLS to the object store. It is not built or measured yet.
- Wi-Fi PSKs, BLE PINs, and LAN tokens are stored in NVS. The planned upload secrets (access keys, source.coop keys and SAS strings, NVS namespace `osup`, [decision 0006](decisions/0006-upload-to-any-object-storage.md#threat-model)) will be stored the same way. This board currently has no verified flash encryption, so physical flash access can expose them. Native diagnostics log pairing mode only; random digits are displayed through the pairing UI and the fixed PIN is available only through the explicit physical owner command. Production deployments must restrict physical/serial access.
- `ble.pair=none` is encrypted Just Works without authenticated MITM protection and is for controlled development benches only.
- Six-digit BLE passkeys have limited entropy. Per-device generation removes a universal credential but does not make an unattended, physically exposed device resistant to determined nearby guessing or physical extraction.

## Serial console

The physical serial console needs no credential. Anyone who can reach the
board port can run the documented owner commands in
[OSLogger](../../firmware/common/logger/README.md) and the
[UART owner provisioning](ble-sync-protocol.md#physical-uart-owner-provisioning)
section.

- `parquet wifi-profile` exports the Wi-Fi SSID and password.
- `parquet owner-pin` reads out the fixed owner PIN.
- `parquet config-hex` changes configuration through the SET_CONFIG handler.
- `parquet time` sets the clock.
- `parquet list` and `parquet get` copy finalized files.
- `parquet erase-archive CONFIRM` erases the archive.

Treat physical access to the port as owner access.

## No factory reset

No factory reset exists. A device that is resold or handed on keeps all of
the following until someone removes each one.

- The Wi-Fi password, the LAN token and the BLE PIN in the `oscfg` `cfg` record
- The BLE bonds
- The location cell and country
- The owner text (`owner.title`, `owner.description`, `owner.provider`,
  `owner.url`) and `thing.deployment_id`
- The Thing id in NVS `parquet/thing`
- Any core dump in the `coredump` partition
- The SD archive

Partial tools exist. `ble.clear_bonds` removes the bonds, `lan.rotate_token`
replaces the LAN token, and SET_CONFIG can replace the PIN and clear or replace
the Wi-Fi, location and owner values one key at a time. `parquet erase-archive CONFIRM`
removes the archive and `pixi run coredump-read <board> <port> --erase` clears
the core dump. None of them resets the Thing id, and none of them is one
step. Clearing or replacing a config value does not remove the old bytes from
flash either. The firmware opens NVS in the standard read and write mode, so
NVS only marks the old entry as erased and the bytes stay on the chip until
NVS erases that page to reclaim space, see [#170](https://github.com/walkthru-earth/opensensor-space-firmware/issues/170).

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
