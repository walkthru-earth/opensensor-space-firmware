# CoreS3 Arduino development notes

Moved on 2026-12-17 (#111) from
[CoreS3 development](../boards/m5stack-cores3/cores3-development.md). These
notes describe the Arduino-ESP32 and NimBLE-Arduino images of September
2026. They are kept to interpret old bench evidence and are not the current
build or radio implementation.

## Historical resource and debugging evidence

Arduino-ESP32 3.3.11 with M5Unified 0.2.21/M5GFX 0.2.28 and NimBLE-Arduino
2.5.1 supplied the earlier bench images. The September bootstrap measured
7.5 GB for the completed Arduino SDK cache plus 34 MB for Arduino CLI; this is
not a native SDK size or setup-time estimate. The old commands/API shapes and
image-specific heap/jitter observations below are retained for interpreting
historical evidence, not the current build or radio implementation.

## Historical NimBLE-Arduino 2.5.1 integration notes (observed 2026-09-16)

What the [BLE sync service](../shared/ble-sync-protocol.md) needed from the library, recorded so the next radio feature does not rediscover it.

- **2.x API shape.** Server callbacks take `NimBLEConnInfo&` (`onConnect(NimBLEServer*, NimBLEConnInfo&)`, `onDisconnect(…, int reason)`, `onMTUChange(uint16_t, NimBLEConnInfo&)`, `onAuthenticationComplete(NimBLEConnInfo&)`); `onPassKeyDisplay()` **returns** the passkey. Characteristic writes arrive in `onWrite(NimBLECharacteristic*, NimBLEConnInfo&)`; read the bytes with `getValue()` → `NimBLEAttValue` (`data()`, `length()`). `notify(const uint8_t*, size_t, connHandle)` returns `bool` and can refuse when host buffers are full, so retry with a short `vTaskDelay`, never drop the frame. Properties are `NIMBLE_PROPERTY::READ_ENC | READ_AUTHEN | WRITE_ENC | WRITE_AUTHEN | NOTIFY`; security via `NimBLEDevice::setSecurityAuth(bond, mitm, sc)` + `setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY)`.
- **`nimconfig.h` is not the knob on Arduino-ESP32.** Under `ESP_PLATFORM` the library takes `CONFIG_BT_NIMBLE_*` from the core's prebuilt `sdkconfig.h`; the user overrides at the top of `nimconfig.h` only apply to non-ESP targets. So max connections / bonds come from the pinned core, and "one connection at a time" is enforced by application logic (advertising stops on connect, `advertiseOnDisconnect(true)` restarts it) rather than by a config value.
- **Attribute values are capped at 512 bytes** (`BLE_ATT_ATTR_MAX_LEN`); pass `max_len` to `createCharacteristic` for anything larger than the 20-byte default. Set `NimBLEDevice::setMTU(517)` so a phone can negotiate a 514-byte payload; the measured negotiation went 23 → 517.
- **Cost on CoreS3:** +252,856 program bytes and +12,376 static RAM bytes over the same firmware without BLE (589,887 / 26,996 → 842,743 / 39,372). Free internal heap while connected and transferring: ≈198 KB. Well inside the 6 MB OTA slot; note `arduino-cli` prints a 3 MB "maximum" from the default board definition, not from our partition table.
- **Cost of protocol v2 (Wi-Fi STA + lwIP + ESPmDNS + TCP server + log ring), measured 2026-09-16:** program **1,407,435** bytes (v4 842,743 → +≈565 KB), static internal RAM **78,564** bytes (v4 39,372; includes the 8 KiB `oslog` ring, an 8 KiB `LOG_TAIL` staging buffer and the LAN rx/push buffers). The storage worker stack went 16 → 24 KiB after its high-water mark read 1,592 bytes free during a light `GET_CONFIG`. Still ample room in the 6 MB OTA slots. Free internal heap with BLE + Wi-Fi + mDNS + one TCP session active: **82,072** bytes (v4, BLE only: ≈198 KB), measured 2026-09-17. [Bench record](../boards/m5stack-cores3/bench-verified.md#board-1-protocol-v2-configuration-wi-fi-lan-sync-phone)
- **Never touch SD or the display from a NimBLE callback.** They run on the host task. The service turns writes into queue entries for the storage worker, which owns the filesystem and emits notifications itself; `live`/`status` are published from the sampling loop. This kept jitter ≤ 7.5 ms and drops at zero during transfers.
- **Bench from a Terminal window on macOS.** CoreBluetooth aborts a client whose responsible process lacks a Bluetooth usage entitlement (`Abort trap: 6`, no output). Launching the same `pixi run ble-sync` through Terminal.app gets the normal permission prompt.
- **All serial output goes through `oslog`.** `debug_log.h` defines a log writer with a ring (8 KiB in the Arduino era, now a persistent PSRAM ring sized by `CONFIG_OS_LOG_PERSIST_RING_BYTES` (64 KiB default) with a 4 KiB internal fallback) that tees to the console, so `LOG_TAIL` can serve the same lines to a phone. Every `Serial.print*` in the trial was replaced by `oslog`; new code must print through `oslog`, never `Serial`, or the line is invisible over BLE/LAN. Serial **input** is unchanged (`Serial.available()` / `Serial.read()` in the command parser).
