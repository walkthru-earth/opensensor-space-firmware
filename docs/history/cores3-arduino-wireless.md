# CoreS3 Arduino wireless notes

Moved on 2026-12-17 (#111) from
[CoreS3 wireless](../boards/m5stack-cores3/cores3-wireless.md). These
notes describe the Arduino-ESP32 Wi-Fi, ESPmDNS and NimBLE-Arduino trial of
September 2026. The native app uses the shared
[wifi_link.cpp](../../firmware/common/connectivity/src/wifi_link.cpp) and
managed mDNS, and its mDNS TXT key is `thing`, not `station`.

The historical Arduino trial logged Parquet to SD without ESP-NOW, NTP or object-storage upload; since 2026-09-16 it runs a BLE GATT sync service ([contract](../shared/ble-sync-protocol.md), [measurements](../boards/m5stack-cores3/bench-verified.md#board-1-bluetooth-le-sync)) and since protocol v2 an optional Wi-Fi station with a LAN sync server ([below](#wi-fi-station-and-lan-sync-in-the-arduino-trial)). Its UTC comes from an explicit USB host or phone command, not a network clock. Separate acquisition/storage tasks and available internal heap do not establish headroom under TLS/radio traffic or a dual-core speedup. When upload is added, preserve immutable file identities, read SD in bounded chunks, release the display/SD mutex before network waits, and remeasure jitter, drops and memory under reconnect/coexistence load. The acknowledgement/retention design is still planned in the [telemetry pipeline](../shared/telemetry-pipeline.md#upload-and-cloud-layout).

## Wi-Fi station and LAN sync in the Arduino trial

Source-checked 2026-09-17 against the historical board-local Wi-Fi implementation (current native replacement: [shared wifi_link.cpp](../../firmware/common/connectivity/src/wifi_link.cpp)) (protocol v2, [contract](../shared/ble-sync-protocol.md#lan-transport-v3)). Measured scope (2026-09-17): scan, STA join and rejoin, mDNS, TCP sync from a Mac and an Android phone, session takeover, BLE+Wi-Fi coexistence cost; see [bench-verified](../boards/m5stack-cores3/bench-verified.md#board-1-protocol-v2-configuration-wi-fi-lan-sync-phone).

- **Off by default.** The STA radio comes up at runtime only when `wifi.on=1` and an SSID are stored in NVS (`oscfg`, via `SET_CONFIG`); otherwise it stays `WIFI_OFF` and `GET_CONFIG` reports an all-zero MAC. Start sequence: `WiFi.persistent(false)` (NVS holds the credentials, not the driver), `WiFi.mode(WIFI_STA)`, `WiFi.setSleep(true)` (modem sleep, deliberately kept **on** for BLE coexistence), `WiFi.setAutoReconnect(false)`, then `WiFi.begin(ssid, psk)`. [Arduino WiFi API][arduino-wifi], [WiFi library 3.3.11][arduino-wifi-src]
- **Own reconnect state machine** on the `os-lan` task (100 ms tick), not the driver's auto-reconnect: 30 s connect timeout → `failed`, 30 s retry while `wifi.on`; a lost link stops the server and reconnects immediately. Serial/`LOG_TAIL` lines: `WIFI CONNECT ssid=`, `WIFI CONNECTED ssid= ip= rssi=`, `WIFI LOST`, `WIFI FAILED ssid= status= retry_s=`, `WIFI OFF reason=`. `wifi.state` in `CONFIG` mirrors these.
- **mDNS** via ESPmDNS once connected and `lan.on`: `MDNS.begin(os-xxxx)`, `addService("ossync","tcp",47390)`, TXT `proto`, `station`, `dev`, `fw` (the native `wifi_link.cpp` writes `thing` in place of `station`); torn down with `MDNS.end()` when the link drops. `LAN LISTEN port= host=os-xxxx.local mdns= service=_ossync._tcp` confirms it. [ESPmDNS 3.3.11][espmdns], [ESP-IDF mDNS component][idf-mdns]
- **Scans** (`WIFI_SCAN`) run on the LAN task, never the storage worker; when the radio is off it is brought up as `WIFI_STA` for the scan and returned to `WIFI_OFF` afterwards. `WiFi.scanNetworks()` is blocking (2 to 4 s per the contract; the bench run found 7 APs but did not time it), then `scanDelete()`; hidden SSIDs skipped, duplicates collapsed to strongest RSSI, ≤ 48 entries.
- **BLE and Wi-Fi run together.** NimBLE keeps advertising/serving while the STA is up. Coexistence is **source-expected only**: the pinned Arduino core's prebuilt config has `CONFIG_ESP_COEX_SW_COEXIST_ENABLE 1` (`esp32s3-libs/3.3.11/qio_qspi/include/sdkconfig.h`, [prebuilt libs][arduino-libs]) and pins the BT controller, NimBLE host **and** the Wi-Fi task all to core 0 (`CONFIG_BT_CTRL_PINNED_TO_CORE 0`, `CONFIG_BT_NIMBLE_PINNED_TO_CORE 0`, `CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_0 1`), so the core split suggested in [BLE coexistence and scheduling](../boards/m5stack-cores3/cores3-wireless.md#ble-coexistence-and-scheduling) is not what the packaged core ships. Its effect on sampling jitter, notification drops and internal heap with STA + mDNS + TCP active is **not measured**; the v4 jitter/drop numbers were taken with Wi-Fi off. Record the first coexistence run in [bench-verified](../boards/m5stack-cores3/bench-verified.md#still-unverified-on-hardware) before relying on it.

[arduino-wifi]: https://docs.espressif.com/projects/arduino-esp32/en/latest/api/wifi.html
[arduino-wifi-src]: https://github.com/espressif/arduino-esp32/tree/3.3.11/libraries/WiFi/src
[espmdns]: https://github.com/espressif/arduino-esp32/tree/3.3.11/libraries/ESPmDNS
[idf-mdns]: https://docs.espressif.com/projects/esp-protocols/mdns/docs/latest/en/index.html
[arduino-libs]: https://github.com/espressif/esp32-arduino-libs
