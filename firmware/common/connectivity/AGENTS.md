# Shared ESP32-S3 connectivity

These opt-in native ESP-IDF components implement the shared BLE/LAN transport
contract. ESP-IDF 6.1.1 supplies NimBLE, Wi-Fi, events, netif and SNTP; managed
`espressif/mdns` is pinned to 1.16.0. Its console CLI is off
(`CONFIG_MDNS_ENABLE_CONSOLE_CLI=n` in `tools/idf-sdkconfig.defaults`). Browse is
off too (`CONFIG_MDNS_ENABLE_BROWSE=n`), because the boards only advertise and
answer. Calling `mdns_browse_*` needs that switch back on. Deferred replies are
capped at 32 (`CONFIG_MDNS_TX_QUEUE_MAX`, reasoning beside it, from
esp-protocols issue 1141), so a reflector loop on the LAN cannot fill internal
RAM. `pixi run component-pins-test` ties the mDNS and M5 versions across the
manifests, every board lock, `dependencies.env` and `THIRD_PARTY_NOTICES.md`.
No Arduino APIs or NimBLE-Arduino wrapper.
Wire behavior belongs to `docs/shared/ble-sync-protocol.md`; hardware evidence
remains tied to each board image and is historical until native readback.

- Never include a board trial or its telemetry logger. Firmware passes stable identity strings and a request handler before tasks/radios start.
- A request handler must copy/enqueue synchronously without filesystem, display, sensor or power access. BLE and LAN invoke it concurrently; queue saturation returns false and becomes a busy response on the originating link.
- The board storage worker calls shared `ArchiveSession` and common configuration/log/token control handlers, then executes runtime-specific clock/flush/reboot/status operations. It publishes status/live/advertising snapshots. Keep session generation, frame limits, authentication, token secrecy, and callback threading behavior intact.
- Opcodes and frame types live in `ble_sync.h` (`ble::kOp*`, `ble::kFrame*`). The command worker tries `ArchiveSession::handle`, then `ota::handle` (`ota_lan.h`), then `handle_common_control` in `control_sync.h` (GET/SET_CONFIG, LOG_TAIL, GET_DIAG, idle ABORT, GET_TOKEN, GET_DESCRIPTOR, busy WIFI_SCAN). SET_TIME, FLUSH, STATUS and REBOOT stay runtime operations in OSLogger. GET_TOKEN is BLE only and OTA_BEGIN to OTA_CANCEL (0x12 to 0x15) are LAN only, the other link gets ERROR 13. A new op or frame updates the protocol doc and `tools/ble_sync.py` together, and a read op or frame the public client uses updates `tools/opensensor_client/wire.py`.
- `ota_lan.cpp` is the only LAN OTA and boot self test glue (#40). It wraps `esp_ota_*`, writes the inactive slot, and activation or revert rewrites otadata through `esp_ota_set_boot_partition`. It never touches NVS or the SD archive. The rules stay pure in `firmware/common/src/ota_transfer.h`. A reboot stays a separate REBOOT request. OTA_END reads the whole image back on the worker, so it calls `ControlReplies::progress` on both sides of each long step and once per `kProgressBytes`. A staged image is cancelled only by its own session while that session is open (`release_due`). The version rule refuses an older image or one whose version does not parse, and is off (logged as `OTA VERSION rule=off reason=running-untagged`) when the running version does not parse. `ota_lan.cpp` passes the running version from `esp_app_get_description` and reads the staged one from the slot with `esp_ota_get_partition_description` before `activate`, and the Semantic Versioning and git describe order stays pure in `ota_transfer.h`.
- `ArchiveSession` runs LIST as a job. `handle()` starts it, the worker calls `step()` once per pass, and each step reads at most `kListStepEntries` entries through the resumable `ArchiveHooks::list` hook, checking ABORT first. The worker holds back requests `must_wait_for_list()` names. Keep long archive work in bounded steps like this, never one call that walks the whole card.
- Native NimBLE owns pairing, bonding and GATT/GAP. Preserve encrypted and
  authenticated characteristic permissions in random/fixed modes, callback
  delivery of per-attempt random or per-device fixed PINs, the public address,
  UUIDs, MTU bounds, long reads and ordered responses. Existing Arduino-era
  bonds are not assumed compatible; qualify bonded reconnect or re-pairing on
  hardware without erasing Thing/config NVS.
- A BLE link still not secure at its deadline closes as `handshake-timeout`
  (#258). The rule is pure in `ble_link_auth.h` (30 s from connect, 60 s from
  a shown passkey, 120 s cap) and the host task timer asks NimBLE's live
  state before it closes. `clear_bonds()` waits at most 5 s per step and never
  with `portMAX_DELAY`. One LAN address holds at most one pending handshake.
- Preserve the ESP32-S3 `TWO` universal-MAC policy from both prior board images:
  Bluetooth uses the factory base + 1. IDF's `FOUR` default changes it to base +
  2, preventing the stored local IRK lookup and breaking phone identity matches.
  Do not change this policy or clear keys to silence migration warnings.
- Native Wi-Fi uses RAM driver storage; `oscfg` alone persists credentials.
  Event callbacks publish state only; the LAN task owns reconnects, scans,
  mDNS and sockets. Use `esp_netif_sntp` for safe TCP/IP marshaling and publish
  UTC only on a successful sync callback. Never log a PSK or LAN token.
- The LAN task (`os-lan`, priority 4, 8 KiB internal stack) runs above the storage worker (3) and board task (2). Its stack stays internal because `esp_wifi_start` may write PHY calibration to NVS. Scans are asynchronous (`esp_wifi_scan_start` non-blocking, `SCAN_DONE` event, 15 s timeout) so sockets keep moving while a scan runs. Never reintroduce a blocking scan on this task. A BLE scan reply leaves through `ble::try_send_response`, which never waits and never takes the NimBLE host lock, a few frames per step. On a link whose authenticated flag is not latched yet it returns Full, and the reply retries until the host task latches the flag or the 15 s stall drop. Never call `ble::send_response` from this task.
- LAN sockets enable TCP keepalive from `lan::Options` (30 s idle, 5 s interval, 3 probes). An expired keepalive or retransmission surfaces as `ECONNABORTED` and closes as `KeepaliveFailed` without BYE.
- Power: while at least one LAN peer is authenticated, Wi-Fi uses `WIFI_PS_NONE` and the task holds an `ESP_PM_CPU_FREQ_MAX` lock (an APB lock does not raise the S3 CPU above 80 MHz). Otherwise the station uses `WIFI_PS_MIN_MODEM` and the lock is released, so BLE-only sessions and scans run under DFS. Boards opt into DFS through `CONFIG_PM_ENABLE` and OSRuntime `opensensor::power::configure_dfs()`.
- Radio ownership belongs to this module once started. No second Wi-Fi/NimBLE initializer in a consuming trial. Configuration/logging live in the opt-in OSRuntime component; pure encoding/helpers live in OSCommon.
- Every session close carries a typed `ble::DisconnectReason` (`disconnect.h`). Record it once through `record_disconnect`. LAN sends best-effort `BYE` before closing a usable socket, except on peer close, receive/send failure or failed keepalive. BLE has no BYE. New reasons append codes and update the protocol doc, `tools/opensensor_client/wire.py` and the DIAG counter count together.
- LAN transmit goes through each peer's `ossync::FrameRing`. Only the LAN task writes LAN sync sockets, non-blocking. The upload task (#144, decision record 0006) alone writes the upload socket. Never add a blocking send or a socket write from the worker. The worker uses `lan::deliver` with a wait-step hook that services samples and stops data frames on ABORT. The wait gives up after `2 * slow_peer_ms` without a space wake, as BLE does with `progress_timeout_ms`, because the wait step stamps the worker heartbeat and only the LAN task runs the slow-peer rule. Ring size, slow-peer timeout and queue depths come from `ossync::ServiceConfig`, never a board `#if`.
- BLE `response` frames go through notify credits (`ble_policy.h`). Only the NimBLE host task notifies. The worker uses `ble::deliver` with the same wait-step hooks as LAN. A credit returns when the host accepts the frame (NOTIFY_TX fires inside `ble_gatts_notify_custom`), and a refused frame is retried by a host callout, never by a worker sleep. Every queue clear starts a new epoch so a late publish is rejected, a Response unsubscribe closes the stream and a resubscribe bumps the generation. A slow-peer terminate that gets `BLE_HS_EALREADY` keeps the pending reason and stops retrying. Advertising, link parameter requests and credit limits come from `ble::Options` in `ossync::ServiceConfig`, never a board `#if`.
- Transports stamp every request with `ossync::abort::stamp` before queueing. Long worker loops check `abort::pending`, end with ERROR 16 and call `note_stopped`.
- Shared source compilation and host codec tests are distinct from on-board radio/coexistence measurements. Do not relabel CoreS3 bench results as another board's results.
