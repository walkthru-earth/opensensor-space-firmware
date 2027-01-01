# Device and phone sync over BLE and LAN


> **Board scope:** OSCommon, OSRuntime, OSConnectivity and OSLogger implement this shared contract for the CoreS3 and Waveshare V2 logger adapters. `info` identifies the board-owned schema, dictionary and firmware; a `cores3-*` identity or CoreS3 measurement must not be relabeled as Waveshare evidence. The retained Waveshare UART/TF diagnostic does not start these services.

Load when implementing or debugging BLE, the local Wi-Fi/TCP server, or a phone
client. Current firmware reports **proto 3** on BLE info, LAN HELLO and mDNS.
Mobile rejects earlier protocols. The STAC sidecar names in `LIST` (#143) did
not bump it, because the protocol number feeds `proto_min` in every board
template and a bump moves the description digest. A matched app build and a
reflash ship the change instead, see [mobile-migration.md](mobile-migration.md). STATUS/LIVE JSON is bounded to 480 bytes and
BLE response frames to 512 bytes. The historical v2.1 advertising layout still
applies, with the UUID list in the scan response. Hardware evidence and limits belong to
the [CoreS3 bench](../boards/m5stack-cores3/bench-verified.md) and
[Waveshare bench](../boards/waveshare-esp32-s3-sim7670g/bench-verified.md).
CoreS3-specific radio constraints remain in its
[wireless note](../boards/m5stack-cores3/cores3-wireless.md); the shared row/file
contract is in [telemetry-pipeline](telemetry-pipeline.md).
Configuration/control, pairing modes and token-authenticated LAN remain part of
the contract. Sensor identity uses authenticated CONFIG, while LIVE stays raw. See
[background sync triggers](background-sync-triggers.md) for phone use of
advertising hints.

The current source uses pure **ESP-IDF 6.1.1** native NimBLE GATT/GAP and native
Wi-Fi/netif/SNTP with managed mDNS. Native board and generic builds plus host
contracts establish implementation compatibility. A short native CoreS3 USB/SD
readback has dated evidence, while proto 3 phone transfers, bonded reconnect,
radio coexistence and durability still need image-specific qualification. Wire UUIDs,
archive semantics and board dictionaries are preserved. Arduino-era
bond-store compatibility is not guaranteed; qualify reconnect/re-pairing while
retaining config NVS. [Migration validation](development.md#native-migration-validation-2026-10-09).

**Protocol 3** (issue #1, 2026-10-11) is a breaking contract with no backward
compatibility. Mobile refuses a device that reports `proto` below 3. It adds
typed disconnect reasons, best-effort LAN `BYE` on usable sockets,
`GET_DIAG`/`DIAG`, `ABORT`/`ABORTED`, a 32-bit `LIST_END.count`, STATUS `dc`
and `dr` (next to `sd_state`), a 65535-byte `LOG_TAIL` and a persistent PSRAM log. See
[Protocol 3 contract](#protocol-3-contract). Since issue #2 firmware reports
`info.proto=3`, `HELLO.proto=3` and TXT `proto=3`, writes LAN frames through a
non-blocking per peer ring, closes LAN sockets with the BYE close sequence and
lets `ABORT` stop a running `LIST`, `READ` or `LOG_TAIL`.

## Purpose and non-goals

The system is **offline-first**: the card is the data origin, and a local archive on a phone, laptop or hub is its first copy. Logging and local sync work with no internet. Any link between device and phone, BLE today, Wi-Fi or LoRa device-to-device later, is a sync transport, and if the device or the phone happens to have Wi-Fi or a SIM, that is welcome but never required. [Cloud upload](#upload-target) is a separate opt-in step, off by default, and it never replaces local sync. This document covers the BLE transport. A phone within Bluetooth range must be able to, without internet or any server:

1. identify the device and its schema,
2. watch the latest readings,
3. give the device UTC once per boot,
4. list every finalized Parquet file on the microSD,
5. copy those files, byte-exact and verified, into the phone's own storage.

The device **never** deletes, rewrites or renames a finalized file because of the phone. Sync is a pull of immutable files; deduplication happens on the phone. There is no SQL, no query pushdown, no row-level API. The phone holds whole files, exactly as the USB-serial `parquet list` / `parquet get` path delivers them today (`tools/export_parquet.py`).

## Transport summary

| Item | Value |
| --- | --- |
| Role | Device = GATT server / peripheral. Phone = central. One connection at a time. |
| Advertising | Connectable, legacy PDUs, public address (the ESP32-S3 factory Bluetooth address, never a resolvable private address, see [address stability](#advertising-payload-v21)). **ADV**: flags + 10-byte [service data](#advertising-payload-v21) under the service UUID (31 bytes exactly). **Scan response**: complete local name `OS-xxxx` (`xxxx` = last four hex digits of the salted `device_id`) + complete 128-bit service UUID list. Before 2.1 the UUID list was in the ADV and there was no service data; Android, CoreBluetooth and bleak all merge both PDUs into one record, so a UUID filter finds the device either way. |
| MTU | Device accepts up to 517. Phone MUST request ≥ 247 before using `control`; request 517 where supported. MTU ≥ 483 carries the maximum 480-byte STATUS/LIVE JSON in one notification. When an actual JSON value exceeds MTU − 3, its notification is omitted; use characteristic long reads for the complete cached snapshot. Frame sizes derive from the negotiated MTU: `payload_max = min(MTU − 3, 512)`. The 512 cap is the GATT attribute-value limit; Android silently drops notifications above it (measured 2026-09-17), macOS does not, so a device that sends 514-byte frames works from a laptop and fails from a phone. |
| Security | LE Secure Connections, bonding. Pairing mode is configurable (below); the default is chosen at first boot from whether a display is present, the way Meshtastic does it. In `random` and `fixed` modes every characteristic requires an encrypted **and authenticated** link (MITM); in `none` mode encrypted only. After the first bond, reconnects are silent. Unbonding is done on the phone, or with `ble.clear_bonds`; the device keeps up to 3 bonds and evicts the oldest. |
| Endianness | Every multi-byte integer is **little-endian**. |
| Text | UTF-8, no terminator, length implied by frame length. JSON where stated, ASCII-only keys. |

### Pairing modes

| `ble.pair` | Passkey | Default when | Notes |
| --- | --- | --- | --- |
| `random` | fresh 6 digits per attempt, shown on the pairing display; diagnostics record only `passkey=random` | a display is detected at first boot | Physical ownership is proven by reading the screen. This is the v1 behaviour and stays the CoreS3 default. |
| `fixed` | `ble.pin`, random **per-device** 6-digit value at first boot | no display is detected at first boot (bare ESP32-S3 PCB) | Same phone UX (Android asks for six digits). The owner obtains it with physical serial `parquet owner-pin` (or an attached pairing display), or configures another value before deployment. This owner reply is excluded from LOG_TAIL and is not printed at boot. Firmware does not ship a universal PIN. Existing installations that still stored the retired default rotate it once at boot, and `SET_CONFIG` refuses the retired default with `ERROR` 12 `detail="ble.pin"` (#177). |
| `none` | Just Works | never by default | Encrypted, unauthenticated, no prompt. For lab benches only; must be enabled deliberately. Characteristics drop the `AUTHEN` requirement in this mode so reads succeed. |

The mode and PIN are stored in NVS (`oscfg` namespace) and are **applied at the next boot**, because the NimBLE security parameters are fixed at stack start; `SET_CONFIG` answers with `reboot_required` set and the phone offers `REBOOT`. The first-boot auto-detection result is stored, so removing the display later does not silently change the mode (again like Meshtastic, change the mode before removing the screen). A lost phone is handled by re-pairing or by `ble.clear_bonds=1`.

The `oscfg` namespace replaced the old settings namespace in #93 with no
migration. It starts empty after that reflash, so the pairing mode and PIN, the
display flag, Wi-Fi on, the SSID and password, the `lan.on` switch (back to its
default of on), the LAN sync token, the sensor identity (`sensor.vendor`,
`sensor.model`, `sensor.serial`), the location and
the NTP settings must be provisioned again, as on a new board. Until the sensor
identity is set again, Waveshare files carry no sensor identity. Bonds survive
the reflash and the phone may cache the old GATT table, so forget the board in
the phone's Bluetooth settings and send `ble.clear_bonds=1` before pairing
again. The old settings and crash log namespaces stay in flash with the old
Wi-Fi password and LAN token, and only a full flash erase removes them. The
`parquet` namespace stays. Since #83 the Thing UUID is its `thing` key, and the
old `station` key stays unread.

The native server handles `BLE_GAP_EVENT_PASSKEY_ACTION` and supplies display
passkeys with `ble_sm_inject_io`: random mode generates per-attempt digits,
fixed mode uses the stored per-device PIN. Pairing UI state is updated in that
callback. Diagnostics log only the mode and never the numeric PIN. The native
host also owns submissions, bond clearing and cached snapshot notifications.

A link that does not turn secure is closed (#258). The device has one BLE
link, so a central that connects and never pairs would otherwise keep the
owner out of pairing and `GET_TOKEN` for as long as it stayed. The link must
be encrypted, and in the passkey modes also authenticated, within 30 s of
connecting. Once a passkey is shown the deadline moves to 60 s after it, the
time the pairing display shows it, and no link stays insecure past 120 s from
its connect. At the deadline the device logs `BLE AUTH result=timeout
action=disconnect waited_ms=N passkey=0|1` once per link and closes it with
[`handshake-timeout`](#disconnect-reasons) (2). A bonded phone encrypts within
about a second and a new phone asks to pair on its first read, so the
companion app never meets the deadline. Before it closes, the device checks
NimBLE's live security state, so a secure link whose `ENC_CHANGE` event went
missing (#51) is kept. The rules are pure and host tested in
[`ble_link_auth.h`](../../firmware/common/connectivity/src/ble_link_auth.h)
(`pixi run ble-policy-test`).

`ble.clear_bonds=1` runs on the NimBLE host task. The storage worker waits at
most 5 s for the host to take the request and 5 s more for it to finish. If
the host does not answer, the device logs `BLE ERROR operation=clear-bonds
waited_ms=5000 state=busy|queued` and still answers the `SET_CONFIG` with
`CONFIG`. After `state=queued` the clear runs once the host task frees.
`state=busy` queued nothing, so the owner sends the clear again. `ble.bonds` in
that `CONFIG` then still counts the old bonds, and a later `GET_CONFIG` shows
0 once the clear ran.

The historical NimBLE-Arduino 2.5.1 wrapper used `onPassKeyDisplay`; its
nondefault static `setSecurityPasskey` bypassed that callback. This explains
older fixed-PIN bench/debug notes and is not a current API requirement.

### Advertising payload (v2.1)

Service data AD (type `0x21`) under the service UUID `255f595e-0001-…`, in the ADV PDU, refreshed in place (one HCI command) whenever a field changes, at most once per sample tick, in practice a few times per file window. A phone never has to connect to learn any of it, and a phone's offloaded scan filter (`deviceAddress` **and** `serviceData` with a mask on byte 1) can wake its app on a bit flip while it sleeps. Everything here is public to anyone in range: presence, counters, health bits, nothing more.

| Offset | Field | Meaning |
| --- | --- | --- |
| 0 | `ver` u8 | payload version, **1**; a phone ignores payloads with another version |
| 1 | `flags` u8 | bit 0 `no_utc`, no UTC anchor this boot (`status.utc == 0`). Rows wait in RAM and a reset drops them (decision record 0005), so a phone in range should send `SET_TIME` now · bit 1 `new_files`, a file finalized since the last `LIST` answered on any link · bit 2 `sd` (`status.sd`) · bit 3 `lan`, Wi-Fi connected and the mDNS/TCP server up, so a woken phone knows whether the LAN browse is worth its 10 s · bit 4 `fail` (`status.fail`) · bit 5 `clk_restored`, `status.clk == 2`, dated from the RTC only, a time refresh is welcome but not urgent · bit 6 `setup`, `config::setup_pending()`, the Thing stores no row until the setup wizard finishes, so any phone in range should offer it (GET_CONFIG page 1 `thing.setup`) · bit 7 reserved, 0 |
| 2–5 | `fin` u32 | `status.fin`, files finalized this boot |
| 6–7 | `boot16` u16 | the last four hex digits of `info.boot`, so a phone notices a reboot (`fin` restarts at 0) |
| 8–9 | reserved | 0. **Never an IP address or port**: advertisements are unauthenticated, and a forged one would send the phone's LAN token to an attacker's socket. Discovery stays mDNS |

Rules: `new_files` is set when a window closes or a `FLUSH` finalizes a file and cleared when a `LIST` has been answered on any link and no file finalized during its walk (that phone now knows the file exists; a phone that then fails its download is covered by its own periodic run). `no_utc` and `clk_restored` are mutually exclusive; both clear after a host `SET_TIME`. `setup` is derived, never stored. It is set while `thing.mobility` is `fixed` and `location.cell` is empty, and clears as soon as a `SET_CONFIG` sets a cell or `thing.mobility=moving`. A moving Thing never sets it. Advertising runs in two stages (see [link parameters](#link-parameters-and-notify-flow)): fast (30 to 60 ms) for 30 s after enable, disconnect or a wake, and for 60 s after any flag flips, so a low-power scanner filtering on the flag byte still sees the change within a minute. It is slow (1 to 1.28 s) otherwise. `pixi run ble-sync scan` prints the decoded payload (`adv_ver= flags= fin= boot16=`).

### Link parameters and notify flow

These are `ble::Options` defaults, set per board through `ossync::ServiceConfig::ble`.

| Item | Device behavior |
| --- | --- |
| Advertising | Fast 30 to 60 ms for `fast_window_ms` (30 s) after the stack starts, after every disconnect and after `ble::wake_advertising()`, and for `flag_window_ms` (60 s) after an advert flag byte changes. A change to `fin` alone does not speed it up. The first advert the logger publishes after boot sets the baseline and is no flip, so a boot advertises fast for 30 s, not 60 s. The logger publishes it as soon as the stack starts, before any peer can send SET_CONFIG, so a setup change right after boot still gets its 60 s. Then slow 1000 to 1280 ms with no end. The serial log records `BLE ADV mode=fast` or `mode=slow`. There is no separate pairing window, because passkey pairing happens on a connection. |
| Data length | Once the link is encrypted and authenticated, the device requests LE data length 251 octets (2120 µs), unless the central already set 251. The device sends no link request while it processes the connection, because a request there timed out while a bonded phone started encryption and the host reset that followed crashed the board. |
| PHY | 2 s after the data length request, the device prefers LE 2M for TX and RX. An MTU exchange, connection update or PHY update from the central starts the 2 s over, and a link already on 2M both ways gets no request. The central decides, and 1M stays valid. |
| Connection interval | After the PHY update completes (or 2 s without one, or at once when the PHY step sent no request), the device requests 15 to 30 ms, latency 0, 4 s supervision timeout, unless the central already chose an interval in that range. PHY and interval requests never overlap, because both carry an instant and the ESP32-S3 controller asserted when a central's own update crossed them. After 60 s with no `control` write and no `response` frame it requests 100 to 200 ms, latency 4, 4 s. The next `control` write requests the active values again. A request the stack refuses because another procedure is running is tried again every second. Both sets meet Apple's accessory limits. The central decides, so a phone must never assume either. |
| MTU | Unchanged. The phone requests 517 and must not cap it below 247. A small MTU wastes the 251-octet data length. |
| Response credits | The device holds at most `notify_credits` (4) `response` frames queued for the host. The worker takes a credit per frame and waits in 200 ms steps while none is free, taking samples between steps. A credit returns when the NimBLE host accepts the notification, not when the phone receives it. The host can refuse a frame for lack of buffers, and the device then offers the same frame again every 10 ms, so no frame is skipped or reordered. A frame outstanding with none sent for `progress_timeout_ms` (15 s) closes the link with [`slow-peer`](#disconnect-reasons) (5). Any other notify error closes it with `send-error` (14). If a close is already pending for another reason, such as a reboot, that reason stands and the device stops retrying the frame. |
| Response subscription | Turning `response` notifications off ends the response stream at once, and queued frames are dropped. Turning them on again on the same link starts a new connection generation. A request in flight then ends with no further frames, and a handle opened earlier answers ERROR 5 (bad handle), so the phone opens it again. An upload target request the device has not judged yet counts as not authenticated, and the `up.` draft of the old generation is dropped, so the app reads page 8 and starts the draft again (see [Upload target rules](#rules)). The first subscription after connect changes nothing. A subscription NimBLE restores from the bond counts the same as a CCCD write, also when the central encrypts before the board has processed the connection, so a bonded client need not write the CCCD again. A frame refused because `response` is not subscribed is logged as `BLE REFUSE reason=unsubscribed`, and one refused because the link is not secure as `BLE REFUSE reason=insecure`, each once per session. |
| Snapshots | `status` and `live` notifications wait until no `response` frame is queued, so they never slow a transfer. Long reads always return the latest value. |

The serial log records the requests (`BLE LINK request`, `BLE CONN request`) and what the central chose (`BLE CONN itvl= lat= to=`, `BLE PHY tx= rx=`, `BLE DLE tx= rx=`). A link request the stack refuses or the controller fails is logged as `BLE HCI fail cmd= op= rc= timeout=`, where `timeout=1` (rc 19) means the controller did not answer within 2 s and the BLE host resets. A connection update retried while it keeps failing with the same `rc` logs only the first failure. Values are in Bluetooth units: interval 1.25 ms, timeout 10 ms, PHY 1 = 1M and 2 = 2M.

**Address stability.** Both the Android Companion Device Manager and per-device scan filters key on the advertised address. NimBLE uses the public address derived from the factory MAC; do not enable NimBLE privacy / resolvable private addresses on this device. Every presence mechanism would silently stop matching.

## Service and characteristics

Base UUID `255f595e-XXXX-47ed-8e0d-59994199b680`; the 16-bit field selects the attribute.

| Attribute | UUID | Props | Payload |
| --- | --- | --- | --- |
| **Service** OpenSensor Sync | `255f595e-0001-47ed-8e0d-59994199b680` | none | none |
| `info` | `…-0002-…` | read | JSON, ≤ 399 bytes, static for a boot |
| `status` | `…-0003-…` | read, notify | JSON, ≤ 480 bytes |
| `live` | `…-0004-…` | read, notify | JSON, ≤ 480 bytes |
| `control` | `…-0005-…` | write (with response) | binary request, ≤ 512 bytes |
| `response` | `…-0006-…` | notify | binary frames, ≤ `payload_max` (≤ 512) |

`status` and `live` are ≤ 480 bytes; their characteristic capacities are 496 bytes and the BLE frame cap remains 512 bytes. MTU ≥ 483 is required to carry the largest JSON snapshot in one notification. Each publisher caches the complete JSON value first, then omits its notification when the actual value exceeds negotiated MTU − 3. No partial JSON notification is sent. Clients with smaller MTUs must perform characteristic long reads for complete snapshots; STATUS may update its cache without emitting a notification. `info` may also exceed one PDU and uses a normal long read. All `response` traffic for one request is emitted in order on the single `response` characteristic. CONFIG replies that exceed the ATT payload use ordered `CONFIG_CHUNK` frames over BLE.

### `info` (read)

```json
{"proto":3,"fw":"idf-cores3-parquet-v6.51","schema":"cores3-telemetry-v7","cols":38,
 "dict":"<64 hex, SHA-256 of telemetry_fields.inc>","desc":"<first 16 hex of desc>",
 "thing":"<uuid>","dev":"<12 hex device_id>","boot":"<32 hex boot id>","max_read":16384}
```

`schema`, `cols`, `dict` and `fw` describe the consuming board image. The example
is CoreS3, while Waveshare advertises its own 50-column schema
`waveshare-sim7670g-telemetry-v8`, dictionary `waveshare-sim7670g-telemetry-v11`
and firmware `idf-waveshare-parquet-v2.45`. Clients use that identity to interpret shortened LIVE keys. `thing`, `dev`
and `boot` match the archive identities. `dev` is the salted `device_id`
(#172), the first six bytes of SHA-256 over `opensensor-device-id-v1`, the
device salt in NVS `parquet/devsalt` and the Wi-Fi MAC, never the MAC itself. `max_read` is the largest `length` the
device honours per `READ`. Firmware reports `proto=3` and older framing is incompatible.

`desc` is the first 16 hex characters of the board descriptor digest, the
SHA-256 of the exact template bytes that [GET_DESCRIPTOR](#get_descriptor)
serves. It sits after `dict` and is always present. The phone fetches the
template again only when this prefix changes. The key order is fixed and the
document stays under 400 bytes. With the longest values a board can report
(a 36 character Thing id, 999 columns, 64 hex `dict`) CoreS3 is 312 bytes and
Waveshare 327, checked by `pixi run ble-advert-test` with 48 bytes of headroom.

### `status` (read, notify)

Notified after every sample (every 10 s), stored, held or skipped, and after any `control` request that changes state.

```json
{"up_s":12345,"buf":12,"fin":764,"drop":0,"err":0,"miss":0,
 "fail":0,"codec":"LZ4_RAW","utc":1,"gen":1,"clk":2,"rtc":1,"sd":1,
 "sd_state":0,"sd_kib":31166976,"sd_used_kib":34176,"heap":180000,"part":0,"open":180,
 "open_rg":2,"dc":3,"dr":12}
```

| Key | Meaning |
| --- | --- |
| `up_s` | seconds since boot |
| `buf` | rows buffered in RAM, not yet in any file. Since decision record 0005 it includes rows waiting for the first UTC anchor |
| `open` / `open_rg` | firmware v6: rows and row groups already written and synced into the open `.partial` file whose footer is still pending; they become listable after the window closes or a `FLUSH`. Absent on v5 |
| `fin` / `drop` / `err` / `miss` | same counters as `PARQUET STATUS`. The last three are also in `health` of the file footer, as `rows_dropped`, `storage_errors` and `sample_deadlines_missed` |
| `fail` | 1 when the storage worker is not writing. Since #5 this follows `sd_state`, so it is 1 for `full` and `retry` |
| `sd_state` | SD space governor, additive since #5. 0 ready, 1 degraded (below the high mark, still writing), 2 full (below the hard reserve, rows wait in RAM until the batch or window is full, later rows are dropped and counted in `drop`, nothing is deleted), 3 retry (a write, close, rename or mount failed, the card stopped answering its 5 s status check, or no card yet, probes back off from 10 s to 10 min). Logging resumes by itself once space returns or the card answers. Absent on older firmware |
| `utc` / `gen` | 1 when a UTC anchor is set; discontinuity generation, which goes up by one with each new clock epoch |
| `utc_ms` / `clk_age_s` | CoreS3 v6.10 / Waveshare v2.4: current UTC estimate in milliseconds and whole seconds since the latest accepted anchor, measured at STATUS construction. Both null without an anchor; absent on older firmware. These are current snapshots, not the last ten-second sensor row. Phone comparisons account for request round-trip delay; they are policy evidence, not measured accuracy. |
| `clk` / `rtc` | firmware v6.2. `clk` is the anchor source, same codes as the column `time_source`: 0 none, 1 host time set on this boot, 2 restored at boot from the RTC (an earlier external sync, whole seconds plus drift), 3 network SNTP. `rtc` is the RTC chip state: 0 not read, 1 in use or written, 2 unusable (absent, voltage-low, invalid calendar). Absent on ≤ v6.1. Both are small unsigned codes (the formatter prints them as u8). The common Android/iOS session decides once per connection, before archive listing, whether to send SET_TIME. It sets a missing or RTC restored clock, keeps any anchor under six hours old, never replaces a network anchor that differs by more than a minute and refreshes an older anchor. The full rule, and the firmware floor and one day jump rule, are in [the clock rule](time-and-location.md#clock-rule) |
| `sd` | 1 when the card is mounted and the output directory exists |
| `part` | retained `.partial` files seen at the last listing |
| `qf` / `qb` | retained quarantine file count / bytes after startup quarantine; includes earlier boots |
| `ls` | `LIST_SINCE` mount epoch, the FAT volume serial of the mounted card as a u32 (stepped by one per file copied back from flash, a count kept in NVS over the life of the board), 0 while no card is mounted, the serial is unknown or that count cannot be read. A phone compares it with the `mount_epoch` of its saved cursor to know before listing whether the cursor still applies. Absent on older firmware |
| `nt` | notice bits, a u16 (decision record 0005, CoreS3 v6.35, Waveshare v2.28, CrowPanel and ePaper-3.97 v0.3). Bit 0 `setup_needed`, nothing is recorded until the setup wizard finishes. Bit 1 `storage_stopped`, rows reach no file. Bit 2 `time_needed`, no UTC anchor yet and rows wait in RAM. Bit 3 `hold_full`, still no UTC and the oldest waiting rows drop, raised only while bit 2 is. Bit 4 `flash_fallback` (#216), new rows go to the internal flash volume because the card cannot take them, raised only once the worker has decided on storage and never beside bit 1. Bit 5 `battery_low` (#167, CoreS3 v6.37, Waveshare v2.30, ePaper-3.97 v0.5), a critical battery on no external power, nothing is recorded until the cell reads ok or external power returns. Bit 6 `upload_stopped` (#144), the uploader is in [page 11](#upload-status-page-11) state `stopped` and waits for a new target commit or `up.retry`, every row is still on the card. Priority is not bit order, it is bit 5, 0, 1, 3, 2, 4, 6. A board screen shows the raised bit with the highest priority, and a phone should show the same. Bit 1 rises only once the worker has decided on storage, and a board spooling to its flash fallback is not stopped, it raises bit 4. Bits are fixed and never reused, other bits are 0 |
| `dc` / `dr` | proto 3. `dc` counts BLE and LAN sessions closed since boot, including refused LAN clients, saturating at 65535. `dr` is the newest [disconnect reason](#disconnect-reasons) code, or null while `dc` is 0 |

A board without an enabled RTC adapter reports `rtc=2`. Each boot starts with
`utc=0` and `clk=0`, and its rows wait in RAM (decision record 0005) until automatic host SET_TIME or successful Wi-Fi SNTP. It cannot restore a
previous host anchor from hardware. CoreS3 can restore the earlier host-written
BM8563 value as `clk=2`; a fresh host sync is still welcome.

### `live` (read, notify)

Notified once per sample. Each board declares a short `live_key` next to the fields it publishes, and the shared logger emits those keys in the board's field-table order.

**LIVE rule.** Every LIVE key the board declares is present in every LIVE object. Its value is a number, or JSON `null` when the sample has no usable reading for it. That covers a value that is invalid or unavailable, a non-finite float (NaN or Inf), a value whose printed text is 32 characters or longer (at the decimals the boards use today, only a float of magnitude 1e27 or more gets there). Null is never sent as zero. An absent key means only that the board has no such field. The set of keys a board can send comes from its dictionary, the `live_key` in its `telemetry_fields.inc` (later the template `firmware.live_keys`). Clients parse the object by key name and ignore keys they do not know. Breaking changes are listed in [mobile-migration.md](mobile-migration.md).

Each field's `live_key` and `decimals` are part of the board's `telemetry_fields.inc`, so the `info.dict` digest covers the LIVE key map and how each float prints. The current digests are CoreS3 `66a8ddb5…`, Waveshare V2 `af5cb12e…`, CrowPanel `4d346d34…` and Waveshare ePaper-3.97 `158c62c6…`. The full values are in [`templates/index.json`](templates/index.json). The digest hashes raw bytes, so a comment, whitespace or line ending edit to `telemetry_fields.inc` moves it. A client reads what each key means from the board template, `firmware.live_keys` and the column it names, and may show LIVE for any template whose SHA-256 it has verified, see [LIVE key stability](#live-key-stability).

**Float precision.** Integers print with no point. A float prints rounded to the `decimals` its field declares, chosen from the sensor resolution, so `1.00` and `1.0` are both possible and both mean the number one. Today CoreS3 prints `imu_t` with one. Waveshare V2 and the e-paper boards print `t` and `rh` with one. A PM value of a Plantower prints with none, since the sensor reports whole ug/m3, and one of a SEN63C or SPS30 with one. Clients parse the value as a number and keep their own display rounding.

```json
{"utc":1757990410000000,"seq":15021,"st":4,"pm1":5,"pm25":7,"pm10":9,
 "c1":5,"c25":7,"c10":9,
 "n03":900,"n05":250,"n1":30,"n25":2,"n5":0,"n10":0,
 "imu_t":31.4,"als":120,"lst":3,"vbus":5000,"bat":4100,"pct":80,"chg":0}
```

| Key | Dictionary field |
| --- | --- |
| `utc`, `seq` | `event_time_utc_us` (null when unsynchronized) and `sequence`. `utc` is in microseconds, the same value as the file column |
| `st` | `sensor_status`, the main sensor on every board, a PMSA003 on CoreS3, a PMS5003T on Waveshare V2 and a SEN63C on the e-paper boards: 0 absent, 1 warming, 2 stale, 3 sensor error, 4 valid. Waveshare V2 adds 5 model mismatch and 6 sleeping. Code 6 is reserved for the PMS duty cycle (#39) and no image writes it yet. A SEN63C fan speed warning alone stays 4 |
| `pm1`,`pm25`,`pm10` | `pm1_ug_m3`, `pm25_ug_m3`, `pm10_ug_m3` of the main sensor on every board, the values to display. Null unless `st == 4` |
| `pm4` | CrowPanel and ePaper-3.97 `pm4_ug_m3`. Null unless `st == 4` |
| `c1`,`c25`,`c10` | `pm*_cf1_ug_m3` |
| `n03`,`n05`,`n1`,`n25`,`n5`,`n10` | `particles_gt*_per_01l`; PMS5003T exposes only `n03`, `n05`, `n1`, `n25`. It has no `n5`/`n10` measurements |
| `t` | `ambient_temperature_c`, ambient air temperature only, from the PMS5003T on Waveshare V2 and the SEN63C on the e-paper boards. CoreS3 has no ambient sensor and does not send `t` or `rh` |
| `rh` | `relative_humidity_percent`, null when unavailable |
| `imu_t` | CoreS3 `imu_temperature_c`, IMU die temperature. Never show it as air temperature |
| `bat`,`pct`,`chg`,`vbus` | `battery_mv`, `battery_percent`, `charging_status`, `vbus_mv` when valid. CoreS3 reads the AXP2101 and AW9523 registers with their read status, so a failed read leaves `bat`, `pct` or `vbus` null, and `bat` is null outside 2500 to 4500 mV. `chg` still comes from the M5Unified charge state, so a failed read there gives code 2 unknown, never null. CoreS3 `pct` is null whenever `bat` is, as the gauge reads 0 with no battery. Images up to v0.2.0 send that 0. Waveshare leaves battery fields null without an initialized, valid gauge/battery source; USB-only operation does not imply a battery measurement. Waveshare checks VCELL and SOC on their own, so `bat` can hold a value while `pct` is null and the reverse. Its `pct` is the gauge value with no cap and can pass 100 |
| `bstate` | Waveshare `battery_health_state` code: 0 unknown, 1 external power likely, 2 ok, 3 low, 4 critical, 5 settling after a gauge reset. Inferred from cell voltage only, thresholds are uncalibrated |
| `als` | CoreS3 `light_ch0_raw`. Null unless `lst == 3` |
| `lst` | CoreS3 `light_status` code: 0 unavailable, 1 not fresh, 2 invalid, 3 valid, 4 I/O error. Always sent |
| `sen` | Waveshare V2 `sen6x_status`, the SEN63C as a second sensor: 0 absent, 1 warming, 2 stale, 3 sensor error, 4 valid. A fan speed warning alone stays 4 |
| `m1`,`m25`,`m4`,`m10` | Waveshare V2 `sen6x_pm1_ug_m3`, `sen6x_pm25_ug_m3`, `sen6x_pm4_ug_m3` and `sen6x_pm10_ug_m3`, SEN63C mass concentration. Null unless `sen == 4` |
| `co2` | CrowPanel, ePaper-3.97 and Waveshare V2 `co2_ppm`, SEN63C CO2 in ppm. Null unless the status of the SEN63C is 4, `st` on the e-paper boards and `sen` on Waveshare V2, and null while the sensor reports no value, as in the first 24 s after a start |
| `sps` | Waveshare V2 `sps30_status` code: 0 absent, 1 warming, 2 stale, 3 sensor error, 4 valid. An SPS30 fan speed warning alone stays 4 |
| `s25` | Waveshare V2 `sps30_pm25_ug_m3`, SPS30 PM2.5 mass concentration. Null unless `sps == 4` |

PM keys hold values only when the status of their own sensor is 4 (`st`, `sen` or `sps`) and are null otherwise. On the Waveshare V2 `t` and `rh` are always the PMS5003T. The snapshot is the same row that was queued for storage; it is a display convenience, not a substitute for the stored file.

The whole object must fit 480 bytes. The firmware never sends a truncated object. When a row would need more, the device publishes the object with every declared key set to `null` for that sample over BLE and LAN, instead of keeping the previous snapshot. A phone gets that all-null object as its LIVE notification and as the cached value, so it never shows an old sample as current. The next row that fits restores the full object. The device logs `PARQUET LIVE overflow bytes=<n> max=480` to serial and `LOG_TAIL`, where `n` is the exact size the full object needed without the terminating NUL. The line repeats at most once an hour while overflows continue. The host contract tests build each board's widest real row, every declared key at the widest value its producer can write or at `null` where null is wider, with `utc` at INT64_MAX, 19 digits, and `seq` at INT32_MAX. Measured 2026-12-23 with per field decimals it is 283 bytes on CoreS3, 330 bytes on Waveshare V2 and 142 bytes on the CrowPanel and the ePaper-3.97. The all-null object is 244, 284 and 109 bytes. The tests fail if any of them passes 480.

#### LIVE key stability

- A LIVE key never changes meaning once released. Meaning is the quantity, the unit, the source (board or ambient air) and what each existing code value means. Adding a new code value is allowed and counts as a layout change below. Changing what an existing code value means is not allowed. A new meaning gets a new key. A retired key is never reused. The first release is [v0.1.0](https://github.com/walkthru-earth/opensensor-space-firmware/releases/tag/v0.1.0), so this holds for every key in it. Before that release a key could change meaning, in lockstep with the app, with a [mobile-migration.md](mobile-migration.md) entry that says **needs app update**. LIVE `utc` moved from nanoseconds to microseconds this way. Decision 0008 retired `mono` and `pms`, and moved `pm1`, `pm25`, `pm10`, `m1`, `m25`, `m4`, `m10`, `sen`, `t` and `rh` to the boards and columns above.
- Each key in the table above means the same thing on every board. `imu_t` is always the IMU die temperature, never air. `t` is always ambient air temperature. A board that declares a key and has no valid value for it sends the key as null.
- Firmware may add or drop keys. Clients read keys by name and ignore keys they do not know. A phone may show LIVE for any board template it has verified as in [How a phone checks it](#get_descriptor), the full 64 hex SHA-256 matching the footer `template.sha256` or the template link `file:checksum`, and starting with the 16 hex `desc` the device serves. The short `desc` alone never verifies a template. The phone maps each key through the template `firmware.live_keys` to its column, and filters each value by that column's `opensensor:plausible_range` and `opensensor:valid_when`. When the `valid_when` column has no LIVE key the phone cannot check the gate and does not show that value. The template stays valid and the value stays in the file. No shipped board has such a value. CoreS3 `als` is gated on `light_status`, which is LIVE as `lst`. There is no reviewed digest list ([decision 0003](decisions/0003-metadata-driven-apps.md), owner decision 2026-11-17, replacing opensensor-space-mobile #184). A phone that cannot verify a template still syncs files and shows no LIVE. It never guesses a meaning from a device name, a firmware string or a value.
- Older CoreS3 builds that sent the IMU die temperature as `t` predate this rule and are not supported. No release may do the same.
- Every firmware release whose LIVE layout changes says **needs app update** in its release notes and in its [mobile-migration.md](mobile-migration.md) entry. A layout change is a key added, removed or renamed, a new code value, or a change in the decimals a float prints with. A digest that moves without a layout change still gets a fixture in `tools/fixtures/live_keys/` and a migration entry. The app reads the new layout from the new template, and file sync is unaffected.

### `control` (write) and `response` (notify)

First byte is the opcode. Unknown opcode → `ERROR` code 11.

Opcodes and response frame types are separate number spaces. Opcode `0x10`
is `LIST_SINCE` and frame type `0x10` is `FILE`, and a phone tells them apart
by direction.

| Op | Name | Request body | Response frames |
| --- | --- | --- | --- |
| `0x01` | `LIST` | none | `FILE` × n, then `LIST_END` on a complete scan, or `ERROR` |
| `0x02` | `OPEN` | `name` utf8 (rest of packet) | `OPENED` or `ERROR` |
| `0x03` | `READ` | `handle` u16, `offset` u32, `length` u32 | `CHUNK` × n, then `READ_END` |
| `0x04` | `CLOSE` | `handle` u16 | `CLOSED` |
| `0x05` | `SET_TIME` | `epoch_s` i64, optionally `subsecond_us` u32 | `TIME_SET` or `ERROR` 9; `status` notify |
| `0x06` | `FLUSH` | none | `FLUSHED` or `ERROR` 10; `status` notify |
| `0x07` | `STATUS` | none | `status` cache/notify only; **no `response` frame**, so the phone must not wait on `response` for it. If the value exceeds MTU − 3 the notification is omitted and the phone reads the cached characteristic. Over LAN this produces a `STATUS` push frame, so it doubles as a keep-alive ping. |
| `0x08` | `GET_CONFIG` | empty or one page byte `0..12`, `8..12` for the [upload target](#upload-target) | `CONFIG` or BLE `CONFIG_CHUNK` sequence |
| `0x09` | `SET_CONFIG` | `key=value` lines, utf8, `\n`-separated (see [configuration](#device-configuration-v2)) | `CONFIG` or BLE `CONFIG_CHUNK` sequence; `ERROR` 12 with a `detail` that is a key the firmware knows or a fixed word, never request text, see [ERROR details](#error-details) |
| `0x0A` | `WIFI_SCAN` | none | `WIFI_AP` × n (at most 48), then `WIFI_SCAN_END`, whose `status` is 15 if the radio cannot scan. `ERROR` 7 `detail="scan-pending"` while another scan is queued |
| `0x0B` | `REBOOT` | none | `REBOOTING`, then the device finalizes any RAM batch and restarts |
| `0x0C` | `LOG_TAIL` | `max_bytes` u16 (device clips to the bytes it retains, at most 65535) | `LOG` × n, then `LOG_END` |
| `0x0D` | `GET_TOKEN` | none | `TOKEN`; **BLE only**, `ERROR` 13 over LAN |
| `0x0E` | `GET_DIAG` | empty (any body is `ERROR` 1) | `DIAG`, or `ERROR` 7 `detail="mtu"` when `payload_max` is below 38 |
| `0x0F` | `ABORT` | empty (any body is `ERROR` 1) | `ABORTED` with the op it stopped, `op=0` when idle |
| `0x10` | `LIST_SINCE` | cursor, 32 bytes. See [LIST_SINCE](#list_since) | `FILE` × n, then `LIST_SINCE_END`, or `ERROR`. Older firmware answers `ERROR` 11 |
| `0x11` | `GET_DESCRIPTOR` | `offset` u32, `length` u16. See [GET_DESCRIPTOR](#get_descriptor) | one `DESCRIPTOR_CHUNK`, or `ERROR` 1, 6, 7 or 17 |
| `0x12` | `OTA_BEGIN` | `size` u32, `sha256` 32 bytes. **LAN only**. See [LAN OTA](#lan-ota) | `OTA_STATE` or `ERROR` |
| `0x13` | `OTA_WRITE` | `offset` u32, then 1 to 507 image bytes. **LAN only** | `OTA_STATE` or `ERROR` |
| `0x14` | `OTA_END` | empty. **LAN only** | `OTA_STATE` with phase `ready`, or `ERROR` |
| `0x15` | `OTA_CANCEL` | empty. **LAN only** | `OTA_STATE` with phase `idle`, or `ERROR` |

| Frame | Type | Body |
| --- | --- | --- |
| `FILE` | `0x10` | `bytes` u32, `name` utf8 |
| `LIST_END` | `0x11` | `count` u32, `partials` u16, `sd_kib` u32, `sd_used_kib` u32. 15 bytes with the type (proto 3, was 13 with a u16 count) |
| `OPENED` | `0x20` | `handle` u16, `size` u32, `crc32` u32, `name` utf8 |
| `CHUNK` | `0x21` | `handle` u16, `offset` u32, `payload` (≤ `payload_max − 7`) |
| `READ_END` | `0x22` | `handle` u16, `next_offset` u32, `status` u8 (0 = ok, else error code) |
| `CLOSED` | `0x23` | `handle` u16 |
| `TIME_SET` | `0x30` | `epoch_s` i64, `monotonic_us` i64, optional `subsecond_us` u32 matching the request |
| `FLUSHED` | `0x31` | `rows` u16 written, `fin` u32 files finalized so far |
| `CONFIG` | `0x40` | `flags` u8 (bit 0 = reboot required for a pending `ble.*` change), JSON ≤ 480 bytes |
| `WIFI_AP` | `0x41` | `rssi` i8, `auth` u8 (0 open, 1 WEP, 2 WPA, 3 WPA2, 4 WPA/WPA2, 5 WPA2-Enterprise, 6 WPA3, 7 WPA2/WPA3, 255 other), `channel` u8, `ssid` utf8 |
| `WIFI_SCAN_END` | `0x42` | `count` u16, `status` u8 (0 ok, else error code) |
| `REBOOTING` | `0x43` | `delay_ms` u16 |
| `LOG` | `0x44` | utf8 text, a slice of the serial log ring in order |
| `LOG_END` | `0x45` | `total` u32 bytes logged since boot, `returned` u16 |
| `TOKEN` | `0x46` | `port` u16, `token` 32 bytes |
| `HELLO` | `0x47` | LAN only: `proto` u8, `payload_max` u16, info JSON (same document as the `info` characteristic) |
| `STATUS` | `0x48` | LAN only, push: status JSON |
| `LIVE` | `0x49` | LAN only, push: live JSON |
| `BYE` | `0x4B` | `reason` u8, `generation` u32, `err` i16, `queued` u16, `uptime_s` u32. 14 bytes with the type, 16 on the LAN wire. See [BYE](#bye) |
| `DIAG` | `0x4C` | `boot_seq` u16, `counts` 17 × u16, `n` u8, then `n` × 16-byte events. 38 + 16n bytes. See [DIAG](#get_diag-and-diag) |
| `ABORTED` | `0x4D` | `op` u8, the opcode that was stopped, 0 when nothing was running |
| `LIST_SINCE_END` | `0x4E` | the 14 `LIST_END` body bytes, `flags` u8, then the next cursor (32 bytes). 48 bytes with the type. See [LIST_SINCE](#list_since) |
| `DESCRIPTOR_CHUNK` | `0x4F` | `total` u32, `offset` u32, then template bytes. Only ever a reply to `GET_DESCRIPTOR`, never sent unsolicited. See [GET_DESCRIPTOR](#get_descriptor) |
| `OTA_STATE` | `0x50` | `phase` u8 (0 idle, 1 receiving, 2 ready), `next` u32, `size` u32, `slot_bytes` u32, `max_chunk` u16. 16 bytes with the type. See [LAN OTA](#lan-ota) |
| `CONFIG_CHUNK` | `0x4A` | BLE only: `flags` u8 (same as CONFIG), `total_json_bytes` u16 LE, `offset` u16 LE, then a raw UTF-8 JSON slice. The header is 6 bytes; slices are at most 128 bytes and frames never exceed negotiated `payload_max`. A UTF-8 character may cross frames, so assemble bytes before decoding JSON. Require contiguous offsets from zero until `offset + slice_bytes = total_json_bytes`, with identical flags and total length on each chunk. There is no terminal frame; abandon an incomplete answer and make a fresh GET_CONFIG request |
| `ERROR` | `0x7F` | `op` u8, `code` u8, `detail` utf8 |

The status JSON remains bounded to 480 bytes. The actual formatter retains every key at 459 bytes with the widest representable values, including `sd_state`, `dc=65535`, `dr=255`, `nt=65535`, `clk`/`rtc` at their u8 limit, `ls` at its u32 limit, and the clamped `utc_ms`, `clk_age_s` and `miss` (454 for LZ4), checked by `pixi run logger-status-test`, which also requires 2 bytes of headroom. A new key may use at most the 19 bytes that `int_s` left. In addition to the existing counters, `part` is the number of retained `.partial` files found by the startup/list scan, while `qf` and `qb` are the total file count and total bytes currently under `/output/quarantine/` after startup quarantine completes. `qf` and `qb` include files preserved by earlier boots, not only files moved during the current boot; both saturate at their unsigned integer limits rather than wrapping.

`ERROR.op` echoes the **first byte of the request** as received, even when that byte is not a known opcode (code 11); an empty write is reported as `op=0x01 code=1 detail="empty"`. `OPENED.name` is the requested name in full; the device does not shorten it (names are 9 to 384 bytes, so on an MTU-517 link every `OPENED` fits one PDU, another reason the phone must negotiate 517). A `FILE` entry whose name would not fit `payload_max − 5` aborts LIST with error 7 (`detail="mtu"`) and is logged on serial as `BLE LIST SKIP`. An archive exceeding the u32 count capacity aborts LIST with error 7 (`detail="count"`). Filesystem enumeration failures (including an SD read failure after earlier entries) abort LIST with error 8. Neither case produces `LIST_END`. Clients commit a replacement listing only after a valid `LIST_END`; preceding `FILE` entries alone are an incomplete snapshot. The device clears its `new_files` hint only after a complete scan and accepted `LIST_END` delivery. `READ_END.next_offset` always equals `offset + bytes actually delivered in CHUNK frames`; a phone that received fewer bytes has lost a notification and must treat the **window** as failed, never trust `next_offset` over its own count, and a failed window is retried with a new `READ` from the phone's own offset, not an aborted sync. Measured 2026-09-17: an Android phone's Bluetooth stack dropped runs of 16 to 18 consecutive notifications at the start of a window while the board's Wi-Fi was active (the same windows reached a Mac intact), so clients should keep reading until that request's `READ_END` before re-issuing, and are advised to use ≤ 4 KiB windows over BLE (16 KiB over LAN).

Error codes: 1 malformed request · 2 invalid name · 3 not a finalized file (a Parquet, or a STAC sidecar beside its Parquet, see the sidecar rule below) · 4 open failed · 5 bad handle · 6 range outside file · 7 busy (command queue full on a secure link, transfer in progress, another LIST running, a LIST ended by a storage remount, or a LIST or READ stopped early so the device can close its open file on a critical battery, retry later) · 8 storage unavailable (neither the card nor the flash fallback root is usable) · 9 invalid epoch (before the 2026-10-29 source floor or after 2100, or invalid microsecond fraction, see [the clock rule](time-and-location.md#clock-rule)) · 10 nothing to flush · 11 unknown opcode · 12 invalid config (`detail` = a known key or a fixed word) · 13 not allowed on this link · 14 authentication failed (over LAN, a bad handshake token. Over BLE it is defense in depth and an unpaired client normally never sees it. NimBLE refuses an unencrypted Control write with ATT error 0x05, 0x0C or 0x0F before the firmware runs, and that error is what makes the phone pair. Its CCCD writes have no security flag, so it can subscribe to `response`, but nothing is sent there on an unpaired link except a possible ERROR 14. In this firmware the ATT check applies the same rule as the firmware check (encryption in every mode, plus authentication and a 16 byte Secure Connections key in the passkey modes), so ERROR 14 with `detail="auth"` is only a guarded fallback if the two ever disagree. Then the Control write is acknowledged, not run, and answered with that ERROR. Neither answer is busy, never retry it, pair again) · 15 Wi-Fi unavailable · 16 aborted (proto 3) · 17 no descriptor (`GET_DESCRIPTOR` on an image built without a template) · 18 image rejected (an `OTA_WRITE` or `OTA_END` whose image is for another chip or project, has a broken header, fails its SHA-256, fails the ESP-IDF image check, is older than the running app or has a version that does not parse. See [LAN OTA](#lan-ota)).

Rules:

- **Names** are the same relative paths the serial `PARQUET FILE name=` line prints: `thing=…/year=…/month=…/day=…/data_HHMM.parquet` or `…/data_HHMM_02.parquet` up to `_99`, and `flash-conflict/thing=…/…` (a flash fallback file whose name the card held with other bytes, see the flash fallback note below). A file on the card with any other name is ignored. It is not listed, and `OPEN` answers `ERROR` 2 for it. Since #5, `codec-test` copies live under `/sd/bench/boot=…/` outside the archive root and are never listed. Same character whitelist as `safe_name()` in the firmware: `[0-9a-z._=/-]`, no `..`, no `//`, ends in `.parquet`. A name is 9 to 384 bytes and never starts with `/` ([`safe_parquet_name`](../../firmware/common/src/sync_codec.h)). The one other name is the STAC sidecar `<stem>.json` of a dated Parquet, see the sidecar rule below. `OPEN` answers `ERROR` 2 `detail="length"` for an empty name or one of 400 bytes or more, and `ERROR` 2 `detail="charset"` for any other name that fails the rule ([`ArchiveSession::open`](../../firmware/common/connectivity/src/archive_sync.cpp)).
- **`OPEN`** runs the finalized-file check (magic `PAR1` head and tail, footer length sane, size 12 to 1,048,576 bytes) and returns the CRC-32 (IEEE, same as the serial `crc32=` field) of the whole file. The device remembers the CRC it computed when it finalized the file, keyed by path, size and modification time, so `OPEN` of a recent file skips the full read. A cache miss (an older file, a reboot, a remount) reads the whole file once. Either way the value is the same. At most one logical file is open per connection; a new `OPEN` implicitly closes that connection's previous one without affecting other connections. Handles start at 1 and are invalid after disconnect. A path that does not exist is `ERROR` 3. A file the device cannot open for another reason, such as a full descriptor table, is `ERROR` 4. Both carry the requested name as `detail`. A file larger than 1,048,576 bytes fails the finalized check, so `OPEN` answers `ERROR` 3 for it ([`check_file`](../../firmware/common/logger/src/os_logger.cpp), [`parquet_complete`](../../firmware/common/src/sync_codec.h)). `LIST` and `LIST_SINCE` check only the name and that the size fits u32, not this cap, so such a file is still listed on every sync.
- **STAC sidecar** (#142, #143). The board writes a STAC File Item `<stem>.json` next to each dated Parquet `<stem>.parquet` when the board enables the STAC columns. `LIST` and `LIST_SINCE` send its `FILE` frame right after the frame of its Parquet, and `LIST_END` and `LIST_SINCE_END` count both frames. Its name is the Parquet name with `.json` in place of `.parquet` ([`safe_sidecar_name`](../../firmware/common/src/sync_codec.h)). No other `.json` is ever listed or opened. That excludes a `.json.partial`, any json under `flash-conflict/`, `quarantine/` or `bench/`, and a json whose Parquet is not beside it. `OPEN` of any other `.json` name answers `ERROR` 2 `detail="charset"`. `OPEN` of a sidecar name checks that its Parquet exists as a regular file on the card or the flash volume, that the json is 2 to 435,024 bytes (the largest Item the writer can produce, `stac::kMaxItemBytes`), and that its first byte is `{` and its last byte `}`. A missing Parquet, a missing sidecar or a failed check answers `ERROR` 3 with the name as `detail`. `OPENED.crc32` is the CRC-32 of the whole json, computed on every `OPEN` (the finalize CRC cache holds Parquet files only). The sidecar is looked up like its Parquet, card first, then flash. Copy back moves the Parquet before its sidecar, so for a short time the Parquet is on the card and the json on flash, and both are listed and served. A json on the card whose Parquet is only on flash is never listed. A Parquet without a sidecar (a board without STAC columns, or a sidecar write that failed) is listed alone. The serial `PARQUET FILE` lines and the `PARQUET SCAN files=` count still cover Parquet files only, and the serial `BLE OPEN` line of a sidecar always says `crc=miss` ([`ListVisitor::emit_sidecar`, `check_sidecar`](../../firmware/common/logger/src/os_logger.cpp), [`list_merge::sidecar`](../../firmware/common/logger/src/os_logger_list_merge.h)).
- **Flash fallback** ([0004](decisions/0004-flash-fallback-archive.md)). A name keeps the same relative path on the card and on flash. `LIST` shows a flash file the card does not hold, and `OPEN` and `READ` look on the card first, then on flash. Copy back can free a flash file between a `LIST` and a later `OPEN` or `READ`. When the card is still Ready the name is found there with the same bytes. When neither root holds it, `OPEN` answers `ERROR` 3 (`detail` is the name, a missing path reads as not finalized), and a `READ` whose stream must reopen after a remount answers `ERROR` 5. The phone then lists again and opens the name it finds, which is on the card. A phone that already holds the file under that name has nothing to fetch. When the card already holds a name with other bytes, the board keeps both and renames the flash file to `flash-conflict/<name>` (#212). `LIST` then names it with that prefix, first on flash and after its copy on the card, so the phone fetches it as one more file. Its rows may overlap the file of the plain name, so the phone keeps both and never merges or replaces either.
- **CRC-32 check values.** Device (ROM table routine) and host tools agree on these, and a phone CRC implementation must too. Empty input is `00000000`. ASCII `123456789` is `cbf43926`. ASCII `The quick brown fox jumps over the lazy dog` is `414fa339`. The 1 MiB fixture whose byte `i` is `((i*31+7) & 0xff) ^ ((i>>12) & 0xff)` is `391e95d7`. Chunk boundaries never change the result.
- **`READ`** is clipped to `max_read` and to end-of-file. Chunks are delivered in offset order; `next_offset` tells the phone where to continue. Offsets are absolute, so a phone can resume after a disconnect by `OPEN` + `READ` from where it stopped, provided `size` and `crc32` in the new `OPENED` frame match the earlier one (the file is immutable, so they must). After a storage remount the card may have been edited or swapped, so the first `READ` on each open handle runs the finalized check again. The same `size` and `crc32` keep the handle and the read proceeds. Only a proven change drops the handle. That is a different size or CRC from a completed check, or a file that is missing or no longer finalized on a card that mounted again. That `READ` answers `ERROR` 5 (bad handle), as does every later `READ` or `CLOSE` on it. The phone fails that file for the current run and a fresh `LIST` and `OPEN` decide what to fetch next. While the card has not mounted again, or when the check hits an I/O error or a short read, or the descriptor table is full, `READ` answers `READ_END` status 4 with no `CHUNK`. The handle stays valid and the check runs on the next `READ`. `CLOSE` on a handle still waiting for its check answers `CLOSED`.
- A file is **complete** only when the phone has `size` bytes, its own CRC-32 equals `OPENED.crc32`, and the head/tail magic is `PAR1`. A STAC sidecar is complete when it has `size` bytes, the CRC-32 matches, and its first byte is `{` and its last `}`. Anything else is discarded, never presented as data. The host client `tools/ble_sync.py` fetches each Parquet before its sidecar and also compares the Item `id`, `collection`, data `href`, `file:size`, `file:checksum` and `table:row_count` with that Parquet. A sidecar that does not match is not stored.
- `SET_TIME` anchors to the device monotonic timestamp captured when the request arrived. The legacy eight-byte body supplies whole UTC seconds and receives the unchanged 17-byte `TIME_SET` frame. A twelve-byte body appends little-endian `subsecond_us` (0–999999), and receives a 21-byte frame with that fraction appended after the unchanged prefix. The upper endpoint 2100-01-01 permits only fraction zero. New phones first try the precise form and may retry the legacy form only on the explicit malformed-request error from old firmware. A timeout does not prove that the command failed. Transport delay and phone clock error remain unmeasured; precision is not an accuracy guarantee.
- CoreS3 v6.10 / Waveshare v2.4 accept the exact incoming anchor for future samples without flushing the current interval or creating a singleton file. Initial UTC, an RTC-to-external upgrade, and a correction strictly larger than two seconds in either direction start a new clock epoch; the next genuine sample closes the previous epoch/window. Small host/network refreshes keep the epoch, and each future row records its exact new anchor and source. Earlier rows retain their original UTC, epoch and anchor. Finalization records the latest same-boot reconciliation anchor in the footer; TIME_SET also supplies boot-scoped evidence to the phone. Accepted time is not an SD durability acknowledgement. Older firmware finalized every anchor and its first timed sample.
- CoreS3 writes external UTC through its optional BM8563 callback on the main-loop task and can restore it at boot as `clk=2`. Successful Wi-Fi SNTP produces `clk=3`; Wi-Fi association alone is not an anchor. A board without usable RTC starts unanchored on each reboot. Disconnection during an uninterrupted boot retains its current monotonic UTC estimate. A later reboot's anchor must never date a prior unanchored boot.
- Routine/background sync lists completed files and leaves the current interval open. Explicit “sync now” deliberately requests current unfinished readings using `FLUSH`.
- `FLUSH` finalizes the RAM batch, and, on firmware v6, any row groups already in the open file, so the phone can pull everything up to now. Use it deliberately (a "sync now" action); it produces a short file and does not change the rotation interval. The `FLUSHED` row count is RAM rows plus rows that were already on the card in the open file. When the card cannot take rows, `FLUSH` answers `ERROR` 8 with the storage governor state as `detail`, one of `ready`, `degraded`, `full` or `retry` ([`state_name`](../../firmware/common/logger/src/storage_governor.h)). A failed write of the rows answers `ERROR` 8 `detail="write"` ([`os_logger.cpp`](../../firmware/common/logger/src/os_logger.cpp)).
- **Trailing bytes.** These requests ignore any bytes after the opcode. `LIST` ([`archive_sync.cpp`](../../firmware/common/connectivity/src/archive_sync.cpp)), `FLUSH`, `STATUS` and `REBOOT` ([`os_logger.cpp`](../../firmware/common/logger/src/os_logger.cpp)), `WIFI_SCAN` and `GET_TOKEN` ([`control_sync.cpp`](../../firmware/common/connectivity/src/control_sync.cpp), [`sync_service.cpp`](../../firmware/common/connectivity/src/sync_service.cpp)), and `OTA_CANCEL` in every phase ([`Transfer::handle`](../../firmware/common/src/ota_transfer.cpp)). `OTA_END` also ignores them while an image is already staged, and answers `ERROR` 1 for them while receiving. The other fixed length requests check their body length and answer `ERROR` 1 for a wrong one. After the opcode, `READ` takes exactly 10 bytes, `CLOSE` and `LOG_TAIL` 2, `SET_TIME` 8 or 12, `GET_DESCRIPTOR` 6, `LIST_SINCE` 32, `GET_CONFIG` 0 or 1, and `GET_DIAG` and `ABORT` none.

## Device configuration (v2)

`GET_CONFIG` page 0 (empty body or byte 0) returns the legacy snapshot below. Pages 1 to 4 return additive location and time configuration, pages 5 and 6 the owner site keys and page 7 the board keys, using the same CONFIG or CONFIG_CHUNK envelope. `SET_CONFIG` accepts the keys below and always acknowledges with the legacy page-0 snapshot. `SET_CONFIG` is **partial**: only the keys present change. Values are validated as a whole before anything is stored; one bad key rejects the request with `ERROR` 12 and nothing changes. Keys marked *action* are not stored, they do something once. The firmware persists the configuration as CRC-checked NVS records. The owner site keys (`owner.*` and `thing.deployment_id`) live in one, `thing.setup_v` and `thing.setup_ack` in a second (the setup record below), and every other runtime key in the main record. Board keys are the board's own, see [board keys](#board-keys-page-7). Each record is saved with a single write and commit and then read back. A request writes the owner record only when an owner value changes. It writes the main record whenever it carries any other key, even one equal to the stored value. Either record is also written when an earlier failure left it unsure. A request that writes both writes the owner record first, and the two writes are not atomic across a power cut. The phone therefore sends the owner keys in their own `SET_CONFIG`. On any persistence failure the reply is `ERROR` 12 with detail `nvs` and the live snapshot keeps the whole previous configuration, never half a request. A save can commit and still fail its readback, so after any failed save the board writes the previous value of every record the request wrote back, best effort. If a write back also fails it logs `CONFIG ERROR operation=owner-rollback` or `CONFIG ERROR operation=cfg-rollback`, the live snapshot still shows the previous values, and the record stays unsure. The next `SET_CONFIG`, even one that changes nothing in that record, writes it again from the live snapshot. A first boot whose seed write fails leaves the main record unsure the same way. While the main record is unsure an owner only `SET_CONFIG` writes it too, and if that write fails the owner change is refused with `nvs` and the owner record is written back. A boot before that loads whatever stayed in flash. After an `nvs` error the phone reads pages 0, 1, 5 and 6 again after the next `SET_CONFIG` succeeds or after the next reboot. A damaged or missing main record is a first boot, with a new random PIN and LAN token and Wi-Fi off. A damaged or missing owner record reads as empty. Power-cut behavior is not yet measured on hardware. Secrets are write-only: `wifi.psk` is never echoed, `GET_CONFIG` reports `psk_set` instead; the fixed BLE PIN is also not echoed and is represented by `pin_set`.

| Key | Value | Applied | Meaning |
| --- | --- | --- | --- |
| `ble.pair` | `random` \| `fixed` \| `none` | next boot | pairing mode, see [pairing modes](#pairing-modes) |
| `ble.pin` | 6 digits `000000` to `999999`, except the retired default | next boot | passkey for `fixed` mode. The retired default is refused with `detail="ble.pin"` |
| `ble.clear_bonds` | `1` | *action* | forget every bonded phone |
| `wifi.on` | `0` \| `1` | immediately | station radio on/off (off by default) |
| `wifi.ssid` | ≤ 32 bytes, no control characters (bytes `0x00` to `0x1F` and `0x7F`). Required while `wifi.on` is 1 | immediately | network name |
| `wifi.psk` | empty (0 bytes) for an open network, or 8 to 63 bytes, no control characters (bytes `0x00` to `0x1F` and `0x7F`). 1 to 7 bytes answers `ERROR` 12 `detail="wifi.psk"` | immediately | passphrase, stored in NVS in clear (flash encryption is not used on this board by rule) |
| `lan.on` | `0` \| `1` | immediately | TCP sync server + mDNS while Wi-Fi is connected (on by default) |
| `lan.rotate_token` | `1` | *action* | new LAN token. A LAN caller reads its `CONFIG` reply first. Every LAN session then receives a [BYE](#bye) with reason `token-rotated` (10) and closes, and phones must fetch the token again over BLE |
| `ntp.on` | `0` \| `1` (default 1) | immediately | enable automatic native SNTP when Wi-Fi has an IP lease |
| `ntp.dhcp` | `0` \| `1` (default 1) | immediately; new DHCP options at next lease | prefer router-provided DHCP option 42 servers |
| `ntp.public_fallback` | `0` \| `1` (default 1) | immediately | allow `time.cloudflare.com` only after router/configured servers fail |
| `ntp.interval_s` | `60..86400`, default 3600 | immediately | wait between successful synchronization cycles |
| `ntp.server1`, `ntp.server2` | DNS name or literal IP, ≤253 bytes; empty clears | immediately | configured local/approved endpoints, tried in order after DHCP servers; no URLs or ports |
| `location.cell` | canonical 15-digit H3 cell hex at resolution 8 or finer; empty clears | next sample | persist only the resolution 8 parent of the cell. A cell coarser than 8 answers `ERROR` 12 with detail `location.cell` (#139) |
| `location.resolution` | `8` only | next sample | fixed at 8, kept so a client may restate it. Any other value, such as 0, 7, 9 or 15, answers `ERROR` 12 with detail `location.resolution` (#139). A stored value from older firmware boots as 8 with one `CONFIG location.resolution=<old> reset to 8` line |
| `location.country` | assigned uppercase ISO 3166-1 alpha-2; empty clears | next sample | optional owner-declared country, not inferred from the cell |
| `thing.mobility` | `fixed` \| `moving`, default `fixed` | next sample | how the Thing moves, written to the footer `thing.mobility`. A change splits the file like a location change. `fixed` rows carry `location.cell` with `location_source` 1, whatever a phone cell or a receiver says. `moving` rows carry `location.phone_cell` with `location_source` 3 while it is set, otherwise a fresh GNSS cell (at most 15 s old) at resolution 8 with `location_source` 2, or four location nulls when the board has no GNSS hook or no fresh fix, never `location.cell`. A GNSS cell change does not split the file. See [moving Things](time-and-location.md#moving-things-and-gnss) |
| `location.phone_cell` | canonical 15-digit H3 cell hex from the phone's own fix at resolution 8 or finer, or empty to clear | next sample | the board keeps the resolution 8 parent in RAM only (#140). A moving Thing writes it with `location_source` 3 while it is set, ahead of a fresh GNSS fix. A fixed Thing accepts and reports it but ignores it for rows, which keep `location.cell` with `location_source` 1. A cell coarser than 8, or a value that is not a valid cell, answers `ERROR` 12 with detail `location.phone_cell` and nothing changes. The phone cell is never stored, the `cfg` record has no field for it, and a reboot clears it. A request that holds only this key still rewrites a record an earlier failed save left unsure, without the phone cell. When it is cleared, moving rows fall back to GNSS (source 2) or nulls. A phone cell change never splits a file. The board drops it 300 s after the last accepted request that carried the key, a new value or the same one again, as if it were sent empty. A disconnect does not clear it. The app resends it about every 60 s while connected. See [phone cell](time-and-location.md#phone-cell-locationphone_cell) |
| `owner.title` | UTF-8, ≤ 64 bytes; empty clears | immediately | owner site name, the Thing Collection title. Read back on page 5 |
| `owner.description` | UTF-8, ≤ 160 bytes; empty clears | immediately | owner site description. Read back on page 6 |
| `owner.provider` | UTF-8, ≤ 64 bytes; empty clears | immediately | the organisation that runs the Thing, the STAC producer and licensor provider. Read back on page 5 |
| `owner.url` | `https://` plus a host that starts with a letter or digit, ≤ 96 bytes, RFC 3986 characters only (no spaces, `"`, `\` or control characters); empty clears. The authority, the part after `https://` up to the first `/`, `?` or `#` or the end, must hold no `@`, so user info such as `https://a@example.org` or `https://a:b@example.org:8443/x` is refused, because page 5 echoes the link and STAC metadata publishes it. `https://@x` and `https://:443` are refused too. An `@` in the path, query or fragment such as `https://medium.com/@name` or `https://example.org?to=a@` is fine | immediately | the provider's link. Read back on page 5 |
| `thing.deployment_id` | `[a-z0-9-]`, ≤ 32 bytes, a letter or digit at each end, never the literal `unknown`; empty clears | next sample | written to the footer `thing.deployment_id`, `unknown` while unset. Each file keeps the value of its first row and a change splits the file like a location change. Finalized files are never relabelled. Read back on page 5 |
| `thing.setup_v` | `1..2147483647` | immediately | the setup step list the bits of `thing.setup_ack` refer to, the first four bytes of SHA-256 over the ordered template `firmware.setup` ids joined by `\n`, read big endian with the top bit cleared, 0 read as 1, and `0x63b0c442` for the empty list. Sent only together with `thing.setup_ack`. Read back on page 1 |
| `thing.setup_ack` | `0..2147483647` | immediately | bitmask of the setup steps the phone has finished, bit 0 for the first step of `firmware.setup`. Sent only together with `thing.setup_v`, a request with one of the two answers `ERROR` 12 with the missing key as detail. Read back on page 1 |
| `sensor.vendor` | `Plantower` on Waveshare V2; empty only when clearing the profile | immediately | owner-identified vendor; must match the board's declared physical sensor |
| `sensor.model` | `PMS5003T` on Waveshare V2; empty only when clearing the profile | immediately | owner-identified model; does not change the hardcoded UART parser |
| `sensor.serial` | `PMS5003T-` + valid `YYYYMMDD` + 1–9 unit digits, or empty | immediately | scanned or manually entered module sticker, echoed in CONFIG and written to the footer as `sensors[].serial` of the main sensor. A new value starts a new file. An empty value clears it. The serial a SEN63C or SPS30 reports itself is never written. Impossible calendar dates and mismatched model prefixes are rejected |

```json
{"ble":{"pair":"random","pin_set":1,"pin_default":0,"bonds":1,"display":1},
 "wifi":{"on":1,"ssid":"home","psk_set":1,"state":"connected","ip":"192.168.1.42","rssi":-58,"mac":"e0..6b40"},
 "lan":{"on":1,"port":47390,"host":"os-6b40","clients":0},
 "sensor":{"vendor":"Plantower","model":"PMS5003T", "serial":"PMS5003T-202604081332"}}
```

### Additional configuration pages

Request bytes are the `GET_CONFIG` opcode followed by the optional page byte.
An invalid page or more than one body byte returns malformed ERROR. Clients
serialize requests because CONFIG has no request/page identifier. Legacy
firmware may ignore a page byte and answer its ordinary snapshot; absence of
the requested object means unsupported, not an unset location.

| Page | Response JSON |
| --- | --- |
| 0 or empty | Legacy `ble`, `wifi`, `lan`, `sensor` snapshot |
| 1 | `{"location":{"cell":"","resolution":8,"cell_resolution":null,"lat":null,"lon":null,"country":"","phone_cell":"","gnss_cell":""},"thing":{"mobility":"fixed","setup":1,"setup_v":0,"setup_ack":0}}`. Populated cells return their actual resolution and derived center in degrees. `thing.setup` is 1 while the advert `setup` bit is set, else 0. `thing.setup_v` and `thing.setup_ack` are the stored setup record, both 0 while it is unset. `location.gnss_cell` is present only on a board with a GNSS receiver (Waveshare V2, omitted on CoreS3). It holds the newest fix as a res 8 cell, or `""` without a fix from the last 15 s. It is never a coordinate and never stored. `location.phone_cell` is the res 8 phone cell held in RAM, or `""` when unset, after a reboot or 300 s after the last request that sent it (#140). `resolution` is always 8 and `cell_resolution` is 8 or null. The worst case page is 271 bytes, checked by `pixi run config-test` |
| 2 | `ntp` policy (`on`, `dhcp`, `public_fallback`, `interval_s`) plus `state`, `running`, `anchored`, `age_s` (null before sync), `stale`, `source`, `last_public`, `sync_count`, `error` |
| 3 | `{"ntp":{"server1":""}}` |
| 4 | `{"ntp":{"server2":""}}` |
| 5 | `{"owner":{"title":"","provider":"","url":""},"thing":{"deployment_id":""}}`, 74 bytes empty and 458 at the worst case |
| 6 | `{"owner":{"description":""}}`, 348 bytes at the worst case |
| 7 | The board keys, JSON nested by key prefix, such as `{"panel":{"theme":"light"},"sen6x":{"co2_asc":true}}`. `{}` on a board without keys |
| 8 to 12 | The [upload target](#upload-target) and its status. A build without the upload layer answers `ERROR` 1 `detail="page"` |

#### Setup record

Built for [decision 0003](decisions/0003-metadata-driven-apps.md) (#184). The
device keeps `thing.setup_v` and `thing.setup_ack` so a second phone sees the
same setup progress. A `setup_v` the phone does not compute from the
template it holds reads as no step done. The phone writes both keys in one
`SET_CONFIG`. The record is its own NVS blob `setup` in namespace `oscfg`,
magic `OSSU`, version 1, an 8 byte payload of two little endian u32 with a
CRC-32. It is saved with one write and commit and read back, after the owner
record and before the main record, and only when a value changes or an
earlier failure left it unsure. A failed save writes the previous record back
and the request answers `ERROR` 12 with detail `nvs`. If that write back fails
too the board logs `CONFIG ERROR operation=setup-rollback` and the next
`SET_CONFIG` writes the record again. A missing record is unset. A stored
record with both values 0 is the unset form. A write back that restores an
unset record stores it, and it loads as unset with no line. `SET_CONFIG` still
refuses `thing.setup_v` 0. A record with `setup_v` 0 and any other `setup_ack`
is damaged. A damaged one is unset too, prints one `CONFIG SETUP invalid-stored-record=true` line, and
is kept, never erased. The advert `setup` bit and page 1 `thing.setup` stay
derived from the config for required steps, never from this record.

#### Board keys (page 7)

A board may own `SET_CONFIG` keys of its own, which its template declares in
`firmware.config_keys` with type, values and `applies` (see the
[plugin contract](plugins/README.md#setup-settings-and-config-keys)). A board
key is at most 48 bytes and has at most 4 dotted parts. The phone reads page 7
nested only 4 levels deep, so a deeper key would never read back. The template
gate in `tools/plugin_contract.py` rejects a key past either bound. A board
key never starts with a runtime prefix (`ble.`, `wifi.`, `lan.`, `ntp.`,
`location.`, `thing.`, `owner.` or `sensor.`). The runtime hands each board
key of a request to the board, which checks it against its own type. An
unknown key or a value outside its type answers `ERROR` 12 with the key as
detail and nothing changes. Once the rest of the request is saved the board
keeps the values in its own storage, and page 7 reads them back as JSON
nested by key prefix, booleans as `true` or `false`, enum values as strings
and integers as numbers. An action key such as `sen6x.fan_clean` does its
work once and is never on page 7. A request that holds only board keys
writes no `oscfg` record. The serial `CONFIG SET` line counts board keys as
`board_keys=N` and never names them.

The CrowPanel keys are `panel.theme` (`light`, `dark`), `panel.refresh_s`
(`10`, `30`, `60`, `300`), `panel.start_page` (`dashboard`, `last_viewed`,
applied at the next boot), `panel.sleep_s` (`0` for never, `600`, `1800`,
`3600`), `sen6x.co2_asc` (boolean), `sen6x.altitude_m` (0 to 3000),
`sen6x.temp_offset_dc` (-100 to 50, tenths of a degree) and the action
`sen6x.fan_clean` (`1` or `true` starts a cleaning, `0` or `false` does
nothing). They are the panel knob settings, so the knob and the phone change
the same values. The panel saves them in NVS namespace `ospanel` 5 s after
the last change, like a knob change. CoreS3 and Waveshare V2 declare no
board keys and answer page 7 with `{}`.

The owner keys (#148) live in their own CRC-checked NVS record, separate from
the main configuration record, so existing keys and types do not change. The
values are bounded UTF-8 and the pages emit them raw, with JSON escaping only
for quotes, backslashes and control bytes. Every owner value rejects invalid
UTF-8 and C0, C1 and DEL control characters. A missing record means all
owner keys are empty. A damaged record also reads as empty and prints one
`CONFIG OWNER invalid-stored-profile=true` line, and the record is kept, never
erased. The board never logs the values. Only `thing.deployment_id` reaches
Parquet, the other four keys never split a file. The phone sends owner keys in
their own `SET_CONFIG`, not with other keys. There is no contact email
key.

`last_public` describes the last successful network anchor endpoint, not current
internet connectivity. The runtime status preserves previous anchor evidence
while offline/disabled. Configuration page 2 never claims NTS authentication.

Each page remains within the 480-byte JSON limit. NTP policy changes alone do
not reconnect Wi-Fi or close LAN. Router DHCP option 42 is tried first, then
configured hosts, then allowed public fallback; association alone never
establishes UTC. Location normalization happens after the complete patch, so
cell/resolution key order has no effect. Every key except the owner site keys
is one NVS blob under the `cfg` key, written with one `nvs_set_blob` and one
commit and then read back. The owner site keys are a separate `owner` record
saved the same way. The NTP and location policies are each one text field
inside the `cfg` record. A
missing or damaged `cfg` record gets fresh defaults. A location field that
fails validation at boot reads as unset location, and an NTP field that fails
validation reads as disabled NTP. A failed save does not publish the live
snapshot.

Location is the monitoring Thing deployment, explicitly configured
from the mobile app. The app sends only a cell; firmware derives its center and
splits files when cell, cap or country changes. See [time and location](time-and-location.md)
for country restrictions, offline time and privacy limitations. Host readback:
`pixi run ble-sync config --page 1` (or pages 2 to 6).

`wifi.state` is one of `off`, `connecting`, `connected`, `failed` (wrong passphrase or no such network; the device keeps retrying every 30 s while `wifi.on`). `pin_set` says a fixed PIN exists without disclosing it. `pin_default` remains for backward-compatible clients and is 0 after automatic migration away from the legacy universal PIN. `display` reports what the device detected at boot.

The three `sensor.*` keys describe the wired main sensor. They change no value
in a row. Footer `acquisition.calibration_id` stays `unknown`. LIVE `pm25` is
`pm25_ug_m3`, the PM2.5 the sensor reports, with no correction. The key
`sensor.batch_candidate` is gone (decision 0008). A board answers it with
`ERROR` 12 `unknown-key`.

`SET_CONFIG` payload example (one request, three keys):

```
wifi.ssid=home
wifi.psk=correct horse battery staple
wifi.on=1
```

Changing Wi-Fi settings over a LAN session is allowed but will usually drop that session; the phone should do provisioning over BLE. `REBOOT` attempts to finalize pending rows first when storage is healthy; failures remain visible in the logger counters and do not establish durability. It answers `REBOOTING` with the delay before restart (≈ 500 ms) so the phone can disconnect cleanly.

`LOG_TAIL` returns the newest `max_bytes` (at most 65535) of the diagnostic ring that mirrors DebugLog output, excluding raw physical-owner command replies, the same `PARQUET …` / `BLE …` / `WIFI …` lines a bench log shows. It exists so an advanced user can see why something failed without a USB cable. It is text for humans, not a stable API. The ring is in PSRAM (64 KiB by default, `CONFIG_OS_LOG_PERSIST_RING_BYTES`) when the board image provides a persistent block, otherwise a 4 KiB internal ring (see [persistent log](#persistent-log)). The reply streams in `LOG` frames of at most 512 bytes over BLE or 1024 over LAN, so a text slice is at most 511 or 1023 bytes, also bounded by `payload_max`. A tail can contain lines from the previous boot after a warm reboot.

`WIFI_SCAN` runs on the Wi-Fi task, not on the storage worker, and takes 2–4 s; the phone should show progress. The scan is asynchronous. Other LAN sessions keep reading and receiving frames while it runs, and a scan that does not finish within 15 s ends with `WIFI_SCAN_END` status 15 (unavailable). Hidden networks are omitted; duplicate SSIDs (several access points) are reported once with the strongest RSSI. The device reads at most 48 access point records from the driver, so one scan reports at most 48 networks ([`kMaxScanEntries`](../../firmware/common/connectivity/src/wifi_link.cpp)). Only one scan is queued at a time. A `WIFI_SCAN` that arrives while a scan is queued or running, or before the Wi-Fi task has started, answers `ERROR` 7 `detail="scan-pending"` on its own link ([`request_scan`](../../firmware/common/connectivity/src/wifi_link.cpp), [`sync_service.cpp`](../../firmware/common/connectivity/src/sync_service.cpp), [`control_sync.cpp`](../../firmware/common/connectivity/src/control_sync.cpp)). Over BLE the reply leaves as the notify queue takes it, never waiting on the Wi-Fi task, so LAN peers keep moving while a BLE phone is slow. The frames keep their order and `WIFI_SCAN_END` still counts the `WIFI_AP` frames sent. A BLE reply that has no frame taken for 15 s is dropped, and a second `WIFI_SCAN` waits until the first reply ends.

### ERROR details

`ERROR.detail` is short ASCII text, at most 64 bytes, and absent when the
firmware gives none. A `SET_CONFIG` detail never echoes request text, only a
key the firmware knows by name or a fixed word (#220). This table lists every `detail` that `SET_CONFIG`,
`GET_CONFIG`, `GET_TOKEN`, `FLUSH` and `WIFI_SCAN` send. The details of
`LIST`, `OPEN`, `GET_DIAG`, `GET_DESCRIPTOR`, the LAN handshake and LAN OTA
are in their own sections.

`SET_CONFIG` reads its body as lines split on `\n`. It drops one trailing `\r`
from each line and skips blank lines. A line is at most 284 bytes after that.
It checks the lines in order and stops at the first failure. Then it checks the
whole request in the order of the rows from `empty` to `location.phone_cell`,
and then it saves. Every
boolean key (`ble.clear_bonds`, `wifi.on`, `lan.on`, `lan.rotate_token`,
`ntp.on`, `ntp.dhcp` and `ntp.public_fallback`)
accepts `0`, `1`, `false` and `true`, in lower case only ([`parse_bool`](../../firmware/common/runtime/src/device_config.cpp)).
The action keys `ble.clear_bonds` and `lan.rotate_token` accept `0` or `false`
and then run no action. The `SET_CONFIG` detail is cut to 47 bytes
([`control_sync.cpp`](../../firmware/common/connectivity/src/control_sync.cpp)).
The rows come from [`apply_lines`](../../firmware/common/runtime/src/device_config.cpp)
and [`control_sync.cpp`](../../firmware/common/connectivity/src/control_sync.cpp),
except where a row names its source.

| Request | Code | `detail` | When |
| --- | --- | --- | --- |
| `SET_CONFIG` | 12 | `malformed` | a line holds a NUL byte |
| `SET_CONFIG` | 12 | `line-too-long` | a line is 285 bytes or longer |
| `SET_CONFIG` | 12 | `no-equals` | a line has no `=`. The line is not echoed, because it can hold a secret the phone typed without the `=` (#220) |
| `SET_CONFIG` | 12 | `unknown-key` | the text before the first `=` is not a key the firmware or the board knows, or is empty. The text is not echoed, because a secret with a stray `=` can land there (#220) |
| `SET_CONFIG` | 12 | the key | a known key with a value its row in the key table refuses. For example `wifi.psk` of 1 to 7 bytes, over 63 bytes or with a control byte, `wifi.ssid` over 32 bytes or with a control byte, or `ble.pin` set to the retired default. A board key goes back by name only when the board owns it and refused its value |
| `SET_CONFIG` | 12 | `empty` | the body holds no line that is not blank |
| `SET_CONFIG` | 12 | `wifi.ssid` | the request would leave `wifi.on` at 1 with an empty SSID |
| `SET_CONFIG` | 12 | `sensor.identity` | the request would leave one of `sensor.vendor` and `sensor.model` set and the other empty, or a `sensor.serial` with no vendor |
| `SET_CONFIG` | 12 | `sensor.serial` | the request would leave a serial that the board's sensor policy refuses |
| `SET_CONFIG` | 12 | `location.cell` | the cell is coarser than resolution 8 |
| `SET_CONFIG` | 12 | `location.phone_cell` | the phone cell is coarser than resolution 8 |
| `SET_CONFIG` | 12 | `nvs` | a record failed to save, see [configuration](#device-configuration-v2) |
| `GET_CONFIG` | 1 | `page` | the body is longer than one byte, or the page byte is above the last page in [additional configuration pages](#additional-configuration-pages) |
| `GET_CONFIG`, `SET_CONFIG` | 1 | `json` | the page JSON does not fit 480 bytes. `SET_CONFIG` sends it after the change is saved |
| `GET_CONFIG`, `SET_CONFIG` | 7 | `mtu` | BLE only. `payload_max` is 6 or less, so no `CONFIG_CHUNK` fits. `SET_CONFIG` sends it after the change is saved |
| `GET_TOKEN` | 13 | `ble-only` | the request came over LAN |
| `FLUSH` | 10 | none | there are no RAM rows and no open file ([`os_logger.cpp`](../../firmware/common/logger/src/os_logger.cpp)) |
| `FLUSH` | 8 | `ready`, `degraded`, `full` or `retry` | the card cannot take rows. The detail is the storage governor state ([`storage_governor.h`](../../firmware/common/logger/src/storage_governor.h)) |
| `FLUSH` | 8 | `write` | writing the rows failed ([`os_logger.cpp`](../../firmware/common/logger/src/os_logger.cpp)) |
| `WIFI_SCAN` | 7 | `scan-pending` | a scan is queued or running, or the Wi-Fi task has not started ([`wifi_link.cpp`](../../firmware/common/connectivity/src/wifi_link.cpp)) |

### Physical UART owner provisioning

These are local serial commands, not BLE/LAN opcodes or CONFIG fields. They run
on the existing command worker and require access to the checked board port.
`<pin>` is the six digit device PIN (`ble.pin`) since #171, checked as in
[serial console](security-hardening.md#serial-console). A refusal is
`OS PIN ok=0 command=<verb> reason=malformed|wrong|locked failures=<n>
retry_after_s=<n>`, or `OS PIN ok=0 reason=unknown-command|missing-argument|extra-argument`
for a line that is not one of the forms below. Neither names the digits.

| Command | Reply and scope |
| --- | --- |
| `parquet owner-pin` | Fixed mode: raw `OS OWNER_PIN <six digits>`. Random/none mode returns a nonsecret mode/display error. No boot PIN print or log-ring copy. Needs no PIN |
| `parquet wifi-profile` | Owner builds with `CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE=y` only: one raw `OS WIFI_PROFILE ssid=<hex UTF-8> psk=<hex UTF-8> wifi_on=<0/1> lan_on=<0/1>` line, no PIN or token. Every shipped image answers `OS WIFI_PROFILE ERROR reason=disabled` |
| `parquet config-hex <pin> <hex>` | Up to 511 decoded bytes of complete `key=value` lines, validated through the shared SET_CONFIG handler. Returns secret-free `OS CONFIG ok=1 reboot_required=<0/1>`, or an allowlisted invalid-key error |
| `parquet erase-archive <pin>` | Erases the card archive roots, `PARQUET ERASE_ARCHIVE ok=<0/1> ...`. The old `CONFIRM` word is refused as a malformed PIN |
| `parquet factory-reset <pin>` | The [factory reset](security-hardening.md#factory-reset). `OS FACTORY_RESET ok=<0/1> bonds=cleared\|erased\|busy\|timeout\|error settings=erased\|config\|upload\|wifi ca=none\|removed\|error thing=renewed\|<stage> device=renewed\|<stage> file=closed\|partial reboot=1`, then a restart into first boot setup. `bonds=erased` is the NVS `nimble_bond` erase while BLE is not running, bonds persist there with BLE off |

A line that names `config-hex`, `erase-archive` or `factory-reset` anywhere, in
any case, waits in one worker owned slot instead of the command queue and is
wiped once served. A second such line while one waits answers
`PARQUET ERROR operation=command reason=too-long-or-busy`.

The profile and PIN responses bypass DebugLog and cannot appear in LOG_TAIL or
network replies. Hex is transport encoding, not encryption. Hosts must consume
these values in memory, redact serial streams and exclude credentials from
captures, artifacts and documentation. `config-hex` preserves the existing
validation, NVS and action behavior (Wi-Fi apply, bond clearing, token/session
rotation); malformed hex, bounds violations, embedded NULs and invalid settings
are rejected. Unknown error text is reduced to an allowlisted identifier so a
malformed credential cannot be echoed into the diagnostic ring.

## Upload target

**Built (#144).** [Decision record 0006](decisions/0006-upload-to-any-object-storage.md)
fixed it on 2026-12-17. The target model follows the stac-opensensor profile
[Upload targets](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/PROFILE.md#upload-targets)
at commit `770f0886`. Every board builds with `CONFIG_OS_UPLOAD_ENABLE`, takes
the `up.` keys below and answers `GET_CONFIG` pages 8 to 12. Nothing uploads
until the owner commits a target and sets `up.on=1`. A build without the
upload layer answers page 8 with `ERROR` 1 `detail="page"` and refuses every
`up.` key with `ERROR` 12 `detail="unknown-key"`, and the app shows its Cloud
upload screen only for a device whose page 8 answers `CONFIG`. `proto` stays
3, because a bump moves every template description digest (the #143
precedent).

A Thing uploads its own finalized files straight from the device over Wi-Fi
to one object store the owner picks, as soon as each file is ready. Only
`data_HHMM` files and their File Items upload, and never one of the slot in
use. Files with another name or under `flash-conflict/` never do
(`os_upload_policy`). The phone only configures it. Upload never replaces
local sync, and it never deletes, renames or rewrites a file on the card, the
flash volume or the phone.

### Rules

- **Secrets travel only over authenticated BLE.** The keys marked secret
  below are accepted only over a bonded BLE link in pairing mode `random` or
  `fixed`. Over LAN the request answers `ERROR` 13 `detail="ble-only"`, in
  pairing mode `none` `ERROR` 13 `detail="ble-auth"`, and the serial
  `parquet config-hex` command refuses them with its allowlisted error
  `ble-only`. Nothing in that request changes. Secrets never come back in any
  page, frame, log line or `LOG_TAIL`. Pages report `*_set` flags instead.
- **Everything else** (non secret keys and every action) is accepted over
  BLE, the authenticated LAN session and serial `config-hex`. A BLE request
  is judged by the link it arrived on. When that link closed, a new one
  connected, or the phone turned `response` notifications off and on again
  on the same link before the device read its state, the request counts as
  not authenticated. Turning them on again starts a new connection
  generation (see [Link parameters and notify flow](#link-parameters-and-notify-flow)).
  A secret in such a request is refused with `ERROR` 13 `detail="ble-auth"`,
  and the reply never reaches the phone, because the old response stream is
  closed. The draft that link opened is dropped with its secrets (see
  [Drafts and commit](#drafts-and-commit)). A request the device judged before
  the resubscribe may have taken effect, a commit among them, and its reply
  is lost the same way. After it subscribes again, the app reads page 8, whose
  `gen` shows whether such a commit landed, and when it did not, starts the
  draft again from its first key, secrets included, instead of waiting for a
  reply or sending only the next part.
- **A generic endpoint change from a link without secrets drops the keys.**
  A commit over LAN, serial or a BLE link that may not carry secrets that
  changes `up.endpoint` of an `s3` `generic` target erases the stored
  `up.s3.key_id` and `up.s3.secret` in the same commit (lead decision
  2026-12-17, #284 review). The stored keys never sign for a host that was
  not named on a link that may carry them. The commit adds one to `gen` and
  leaves the target incomplete (`complete` 0, `key_id_set` 0, `secret_set`
  0, status `err` `config`), and `up.on` stays as it was. `up.on=1` in the
  same request answers `ERROR` 12 `detail="up.on"` and nothing changes.
  Until the phone sends both keys over authenticated BLE, a commit from such
  a link that keeps the endpoint answers `ERROR` 12 `detail="up.s3.key_id"`.
  Over authenticated BLE an endpoint change keeps the stored keys.
- **One target per device.** A new `up.kind` or `up.s3.flavor` starts a
  fresh target in the draft, see [kind and flavour](#kind-and-flavour), and
  replaces the old target at commit.
- **Off by default.** Nothing uploads until the owner commits a complete
  target and sets `up.on=1`.

### Request shapes

`up.` keys never share a `SET_CONFIG` with keys of another prefix. Every
request that holds an `up.` key has exactly one of these shapes, with its
lines in the order shown. Anything else answers `ERROR` 12
`detail="up-shape"` and changes nothing.

| Shape | Lines, in order |
| --- | --- |
| Draft | one or more draft keys |
| Commit | zero or more draft keys, then `up.commit=1`, then optionally one `up.on` line |
| On | one `up.on` line alone |
| Action | one of `up.discard=1`, `up.forget=1`, `up.test=1` or `up.retry=1`, alone |

A key appears at most once in a request, and at most one `.add` line appears
in a request. Action keys take `1` or `true` only. In a Draft or Commit
request, `up.kind` comes first when present, then `up.s3.flavor` when
present, then the other draft keys in any order.

**All or nothing.** A request changes nothing unless all of it succeeds. The
device checks every line against its row in [Keys](#keys), then applies the
draft keys to a copy of the draft, then runs the commit check when the
request has `up.commit=1`, then saves, then applies `up.on`. The first
failure answers `ERROR` and leaves the draft, the stored target and `up.on`
exactly as they were before the request. So when a Commit request fails its
commit check, its own draft keys are not kept either. The app fixes the
field the `detail` names and sends the whole request again. Draft keys of
earlier Draft requests stay in the draft.

### Keys

Values follow the `SET_CONFIG` line rules. A line is at most 284 bytes and a
request body at most 511 bytes (a BLE write is at most 512 bytes with the
opcode). Booleans take `0`, `1`, `false` or `true`, lower case. *Draft* keys
change only the open [draft](#drafts-and-commit) until `up.commit`. Kinds are
`s3`, `sourcecoop` (`sc` in key names) and `azure_sas` (`az`).

| Key | Kinds | Value | Default | Secret | Draft |
| --- | --- | --- | --- | --- | --- |
| `up.on` | all | boolean. `1` needs a complete committed target, else `ERROR` 12 `detail="up.on"`. Saved at once | `0` | no | no |
| `up.kind` | all | `s3`, `sourcecoop` or `azure_sas` | none | no | yes |
| `up.prefix` | all | 0 to 128 bytes. Empty, or segments joined by single `/`, each segment a letter or digit followed by letters, digits, `.`, `_` or `-`. So no `=`, no leading, trailing or double `/`, and no segment that starts with `.` or `_`. Empty puts `thing=<uuid>/` at the bucket root | empty | no | yes |
| `up.create_only` | all | `auto`, `header` or `off`, see [create only](#create-only) | `auto` | no | yes |
| `up.endpoint` | `s3` `generic` | `https://` or `http://`, then a host, then an optional `:port` of 1 to 5 digits, 1 to 65535 with no leading zero, nothing after. The host is lower case `[a-z0-9.-]`, labels of 1 to 63 bytes with a letter or digit at each end, or an IPv4 literal of four decimal octets 0 to 255 with no leading zero. A host of only digits and dots must be a whole IPv4 literal. At most 128 bytes, empty clears. Never `{bucket}.`, which `up.s3.style` gives, see [platform](#endpoint-style-and-platform) | empty | no | yes |
| `up.public_endpoint` | `s3` `generic` | the address people read the bucket at, when it is not `up.endpoint`, see [public endpoint](#public-endpoint). `https://`, then a host, then an optional `:port`, nothing after. The host is a lower case DNS name of two or more labels, each 1 to 63 bytes of `[a-z0-9-]` with a letter or digit at each end, and the last one starts with a letter, so no IP address. The port is 1 to 65535 with no leading zero and never 443. At most 96 bytes. Empty clears | empty | no | yes |
| `up.source_url` | all | an `https://` page about the Thing, the Collection `via` link of a mirror. At most 96 bytes, the same character and authority rules as `owner.url`. Empty clears | empty | no | yes |
| `up.host_name` | all | the data host, the service that stores the files, such as `Source Cooperative`. It is not whoever runs the upload service or gives the keys. UTF-8, at most 64 bytes, the same rules as `owner.provider`. Empty means the owner hosts the files. See [providers](#providers-and-mirrors) | empty | no | yes |
| `up.host_url` | all | the data host link, a page of that service about the data. The same rules as `owner.url`, so `https://` only. Required at commit when `up.host_name` is set, because the profile gives the `host` provider a link. Empty clears | empty | no | yes |
| `up.ca` | `s3` | base64 (RFC 4648, standard alphabet, `=` padding) of a PEM file, at most 256 bytes per line, continued with `up.ca.add`. At most 5464 bytes of base64 in total, at most 4096 bytes decoded, one or two `CERTIFICATE` blocks and nothing else but whitespace, each a parseable X.509 certificate. The blocks follow the pinned mbedtls PEM reader the TLS client uses (#285). A header ends its line, with at most one space and one CR before the LF. In a body lines end in LF or CRLF, and spaces may stand only right before a line end or at the end of the body, so a line of only spaces is a line end. A space followed by base64 data on its line (inside the line or at its start), a tab, a bare CR and any byte outside the base64 alphabet are refused, as are more than two `=`, a digit after `=` and a body that is not whole groups of four. Bits below the last byte are ignored, as mbedtls does. When set, the device trusts only this CA for the target. Empty clears | empty | no | yes |
| `up.ca.add` | `s3` | 1 to 256 bytes appended to `up.ca`, see [long values](#long-values) | | no | yes |
| `up.s3.flavor` | `s3` | `generic`, `aws` or `gcs` | `generic` | no | yes |
| `up.s3.region` | `s3` | 1 to 32 bytes of `[a-z0-9-]`, such as `eu-central-1`, `auto` or `garage` | `us-east-1` | no | yes |
| `up.s3.bucket` | `s3` | 3 to 63 bytes of `[a-z0-9.-]`, a letter or digit at each end, no `..`, and not an IPv4 literal (four decimal octets 0 to 255, no leading zero). No `_`, which the profile does not allow. `aws` also refuses the prefixes `xn--`, `sthree-` and `amzn-s3-demo-` and the suffixes `-s3alias`, `--ol-s3`, `.mrap`, `--x-s3` and `--table-s3`. `gcs` refuses a name that starts with `goog` or contains `google` | empty | no | yes |
| `up.s3.style` | `s3` `aws`, `generic` | `path` or `virtual`. `virtual` is refused at commit for a bucket with `.` and for an IPv4 endpoint. `gcs` is always `path` | `path` | no | yes |
| `up.s3.http_lan` | `s3` `generic` | boolean. Must be 1 for an `http://` endpoint, which must then be an IPv4 literal in 10/8, 172.16/12 or 192.168/16. Checked at commit and again before each connect | `0` | no | yes |
| `up.s3.key_id` | `s3` | 3 to 128 bytes, printable ASCII without space (`0x21` to `0x7E`) except `/` and `,`. `/` separates the SigV4 Credential scope and `,` the Authorization parameters, so a key id with either could never sign | empty | yes | yes |
| `up.s3.secret` | `s3` | 8 to 128 bytes, printable ASCII without space | empty | yes | yes |
| `up.sc.account` | `sourcecoop` | the account that owns the product, which the profile treats as the bucket. 3 to 40 bytes of `[a-z0-9-]`, a letter or digit at each end, no `--` | empty | no | yes |
| `up.sc.product` | `sourcecoop` | the product id, 1 to 64 bytes of `[a-z0-9-]`, a letter or digit at each end | empty | no | yes |
| `up.sc.service_account` | `sourcecoop` | the service account id `<owner>--<name>`, at most 82 bytes, each half at least 2 bytes of `[a-z0-9-]` with a letter or digit at each end and no `--`. The device signs in as `arn:aws:iam::<service_account>:role/FullAccess` | empty | no | yes |
| `up.sc.key` | `sourcecoop` | the API key, exactly 40 bytes, `sck_`, 30 base62 characters, then a 6 character checksum, the CRC-32 (IEEE, as zlib) of those 30 characters in base62 `0-9A-Za-z`, most significant digit first, zero padded. The device checks it | empty | yes | yes |
| `up.az.account` | `azure_sas` | storage account name, 3 to 24 bytes of `[a-z0-9]` | empty | no | yes |
| `up.az.container` | `azure_sas` | container name, 3 to 63 bytes of `[a-z0-9-]`, a letter or digit at each end, no `--` | empty | no | yes |
| `up.az.sas` | `azure_sas` | the SAS query string without a leading `?`, 1 to 512 bytes in total of `[A-Za-z0-9%&=._~+/:-]`, at most 256 bytes per line, continued with `up.az.sas.add`. See [SAS rules](#sas-rules). Empty clears | empty | yes | yes |
| `up.az.sas.add` | `azure_sas` | 1 to 256 bytes appended to `up.az.sas` | | yes | yes |
| `up.commit` | all | *action*, checks the draft as a whole and saves it | | no | |
| `up.discard` | all | *action*, drops the caller's draft and wipes its secrets. No draft is no error | | no | |
| `up.forget` | all | *action*. Turns upload off, drops any draft and erases the stored target, its secrets and its CA. The ledger and the archive stay | | no | |
| `up.test` | all | *action*, starts the [test target](#test-target) probe on the committed target | | no | |
| `up.retry` | all | *action*, clears a stop, the backoff and the wait of [files that come too early](#files-that-come-too-early) so the next step runs now, and offers the [refused files](#refused-files) once more, see [status](#upload-status-page-11) | | no | |

`up.` joins the runtime prefixes a [board key](#board-keys-page-7) may not
start with.

#### Kind and flavour

The Kinds column says which target uses a key. `all` keys belong to every
target. A key with a kind, or a kind and flavours, belongs only to a draft of
that kind and flavour.

- A draft key that does not belong to the draft's kind and flavour, after the
  `up.kind` and `up.s3.flavor` lines of the same request, answers `ERROR` 12
  with that key as `detail`. A draft with no kind takes only `all` keys and
  `up.kind`.
- An `up.kind` line whose value differs from the draft's kind, or an
  `up.s3.flavor` line whose value differs from the draft's flavour, sets
  that value and resets every other key that is not `all` to its default, so
  a new kind also starts at flavour `generic`. It marks every stored secret
  and the CA for erase. The `all` keys stay. A line with the same value as
  the draft changes nothing.
- So a key that the draft's kind and flavour do not use always holds its
  default. A commit stores only the fields of its kind and flavour and the
  `all` keys, and erases every secret and the CA that the new target does not
  hold.

The app sends a new key id and secret after a kind or flavour change, because
a credential belongs to one provider.

#### Endpoint, style and platform

The device builds each request URL and the Collection `storage:schemes`
entry from the same fields, as the profile's
[Upload targets](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/PROFILE.md#upload-targets)
table asks. `<e>` is `up.endpoint`, `<scheme>` and `<host>` its parts.

| Target | Request URL | `partition:glob` starts | `storage:schemes.upload` |
| --- | --- | --- | --- |
| `s3` `aws`, `path` | `https://s3.<region>.amazonaws.com/<bucket>/<key>` | `s3://<bucket>/<prefix>/` | `aws-s3`, platform `https://{bucket}.s3.{region}.amazonaws.com`, `bucket`, `region`, title `Amazon S3` |
| `s3` `aws`, `virtual` | `https://<bucket>.s3.<region>.amazonaws.com/<key>` | the same | the same |
| `s3` `generic`, `path` | `<e>/<bucket>/<key>` | `s3://<bucket>/<prefix>/` | `custom-s3`, platform `<e>`, `bucket`, `region`, title `S3 compatible object storage` |
| `s3` `generic`, `virtual` | `<scheme>://<bucket>.<host>[:port]/<key>` | the same | the same but platform `<scheme>://{bucket}.<host>[:port]` |
| `s3` `gcs` | `https://storage.googleapis.com/<bucket>/<key>` | `gs://<bucket>/<prefix>/` | none, and no Storage extension |
| `sourcecoop` | `https://data.source.coop/<account>/<product>/<key>` | `s3://<account>/<product>/<prefix>/` | `custom-s3`, platform `https://data.source.coop`, `bucket` the account, `region` `us-west-2`, title `Source Cooperative` |
| `azure_sas` | `https://<account>.blob.core.windows.net/<container>/<key>?<sas>` | `az://<container>/<prefix>/` | `ms-azure`, platform `https://{account}.blob.core.windows.net`, `account`, `container`, title `Azure Blob Storage` |

`<key>` is the prefix, a `/` when the prefix is not empty, then the archive
name. With an empty prefix the glob is `s3://<bucket>/thing=<uuid>/...`, with
no empty segment. The glob always continues with
`thing=<uuid>/year=*/month=*/day=*/*.parquet`. `up.endpoint` must be empty
for `aws`, `gcs`, `sourcecoop` and `azure_sas`, because their hosts are
fixed. A board never follows a redirect.

#### Public endpoint

The rules are in the profile,
[Public endpoint](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/PROFILE.md#public-endpoint).

A `generic` target can upload to one address while people read the same objects
at another, for example through a gateway that speaks S3. `up.public_endpoint`
is that second address. Without it nothing changes.

- It is the platform of the table above, as sent, and so the address in the
  Collection, README.md and AGENTS.md. People read at
  `<public_endpoint>/<bucket>/<prefix>/thing=<uuid>/`, path style, also when
  `up.s3.style` is `virtual`. The glob stays as it is. No published file names
  `up.endpoint` then, unless both are the same address.
- The board never connects to it, and it cannot tell whether the address is
  public. Read one uploaded object there after the setup.
- `up.s3.region` signs the upload and is published. The one exception is
  `https://data.source.coop`. The entry then has region `us-west-2` and title
  `Source Cooperative`, so the documents equal those of a `sourcecoop` target
  for the same place.
- With `https://data.source.coop` the bucket is the account and the prefix
  starts with the product. So `up.commit` refuses an empty `up.prefix` with
  `ERROR` 12 `detail="up.prefix"`. The same holds when `up.endpoint` is that
  address and `up.public_endpoint` is empty.
- Every link may change it. It is no secret, and the stored keys do not sign for
  it, so a change keeps them. A new kind or flavour clears it. A new
  `up.endpoint` does not, so send both when both move.
- A commit that changes only this key writes the Collection, README.md and
  AGENTS.md again. It keeps the [ledger](#ledger-and-destination), so no data
  file goes up again.

#### Providers and mirrors

The Collection lists the owner (`owner.provider`, `owner.url`) as `producer`
and `licensor`. When `up.host_name` is empty the owner is also the `host` and
the Collection is official, and `owner.url` is the host link the profile
requires. Otherwise a second provider `up.host_name` with `up.host_url` is the
`host`, listed last. When its name differs from
`owner.provider`, the Collection is a Portolan mirror and needs
`up.source_url` for its `via` link. The files of a hosted Thing are hosted by
Source Cooperative, so there `up.host_name` is `Source Cooperative` and
`up.host_url` is `https://source.coop/walkthru-earth/opensensor-space`.
Walkthru.Earth runs the upload service and gives the keys, and is not the
host. Both names are trimmed as JavaScript
`String.prototype.trim()` trims (every ECMAScript WhiteSpace and
LineTerminator, U+3000, U+00A0, U+FEFF and U+2028 among them), as
stac-opensensor `canonical.mjs` does, and compared with only ASCII letters
case folded. Bytes past ASCII must match exactly, where `canonical.mjs`
`toLowerCase()` folds them too, so an owner `É` and a host `é` are a mirror
on the board and not in the script, and the board asks for an
`up.source_url` the script would not need. Page 11, the `up.commit` check
and the Collection builder use this one rule. The device
writes no Collection when `owner.provider` is empty, when the owner is the
host and `owner.url` is empty, or for a mirror with no `up.source_url`, and
page 11 says why in `collection`. Parquet and Items still upload. `up.commit`
refuses a host name without `up.host_url` with `detail="up.host_url"` and a
mirror with an empty `up.source_url` with `detail="up.source_url"`. A later
change of `owner.provider` or `owner.url` can still make a target that
publishes no Collection, which page 11 then reports.

#### SAS rules

The device splits `up.az.sas` on `&` into `name=value` pairs with unique
names and checks at commit that

- `sv` and `sig` are present, and `sr=c` (container scope),
- `sp`, when present, holds only the letters `a`, `c` and `w` in that order,
  with `w` among them (the Collection is an overwrite). Read, list and every
  delete letter are refused,
- every pair has `=` and a non-empty value,
- `se`, when present, decodes (`%3A` is `:`) to `YYYY-MM-DD`,
  `YYYY-MM-DDThh:mmZ` or `YYYY-MM-DDThh:mm:ssZ` with a year from 2020 to
  2099, and is later than the device UTC when the device has one,
- `si` (a stored access policy) is present when `sp` or `se` is absent,
- `spr`, when present, is exactly `https`,
- there is no `ss` or `srt` (an account SAS) and no `skoid` (a user
  delegation SAS).

`sip` and `st` are accepted as given. A refusal answers `ERROR` 12
`detail="up.az.sas"`.

### Drafts and commit

A target needs more keys than one 511 byte request holds, so target keys go
into a draft that `up.commit` saves at once.

1. The first draft key from a link opens the draft, a copy of the committed
   target in RAM (PSRAM) with every stored secret marked unchanged.
2. Requests then change the draft under the [all or nothing](#request-shapes)
   rule.
3. `up.commit` checks the draft's kind and flavour, its keys and the `all`
   keys, and nothing else, because every other key holds its default (see
   [kind and flavour](#kind-and-flavour)). The first failure, in the order
   `up.kind`, `up.s3.flavor`, `up.endpoint`, `up.public_endpoint`,
   `up.s3.http_lan`,
   `up.s3.region`, `up.s3.bucket`, `up.s3.style`, `up.s3.key_id`,
   `up.s3.secret`, `up.sc.account`, `up.sc.product`,
   `up.sc.service_account`, `up.sc.key`, `up.az.account`, `up.az.container`,
   `up.az.sas`, `up.ca`, `up.prefix`, `up.host_name`, `up.host_url`,
   `up.source_url`, answers `ERROR` 12 with that key as `detail`, skipping
   keys the draft's kind and flavour do not use. A kind requires
   `up.s3.bucket`, `up.s3.key_id` and `up.s3.secret` for `s3`, plus
   `up.endpoint` for `generic`, the four `up.sc.` keys for `sourcecoop`, and
   `up.az.account`, `up.az.container` and `up.az.sas` for `azure_sas`.
   `up.host_url` is required when `up.host_name` is set, and `up.source_url`
   for a [mirror](#providers-and-mirrors).
4. A good commit saves the target as in [Persistence](#persistence), adds one
   to `gen`, drops the draft and wipes its buffers. A commit that changes
   nothing writes nothing and keeps `gen`. A changed `gen` also clears a stop.

The draft belongs to the link that opened it (BLE, one LAN session or the
serial console). While it is open, a Draft or Commit request from any other
link answers `ERROR` 7 `detail="up-draft"`. On, Action requests and reads
work from every link. The draft is dropped and its secrets wiped on a good
`up.commit`, `up.discard`, `up.forget`, after 300 s with no `up.` request
from its link, and when its link closes or starts a new connection
generation. `up.commit` with no draft from the caller answers `ERROR` 12
`detail="up-no-draft"`.

#### Long values

`up.ca` and `up.az.sas` can be longer than one line. Send the
first part as `key=<up to 256 bytes>` in one request, then each further part
as `key.add=<up to 256 bytes>` in its own request, in order. An `.add` whose
base value is still the stored one, or that would pass the total limit,
answers `ERROR` 12 with the base key as `detail`. A refused request changes
nothing, so the app can resend that part, or restart the value with a new
`key=` line. `key=` with an empty value clears it.

### Persistence

The target is split by size. Small fields and secrets go in NVS, and the CA,
which is public data, goes in a file on the internal flash volume, so the
20 KiB `nvs` partition that every board shares keeps headroom. See
[NVS budget](#nvs-budget).

**NVS namespace `osup`.**

- `cfg` is one blob of at most 780 bytes. It holds magic `OSUP`, version 1
  and a CRC-32, `on` and `gen`, then the `all` fields and the non secret
  fields of its kind and flavour only, each with its length. For each secret and the CA it also holds the live slot (`a`,
  `b` or none), the length and the CRC-32. For the CA it adds the SHA-256.
  `up.public_endpoint` follows the endpoint only when it is set, and bit 6 of the
  flags byte says so. A target without it has the same bytes as before the key,
  so an update keeps every stored target. Firmware from before the key reads a
  target with it as damaged. It then uploads nothing and erases nothing, and a
  newer image finds the target whole. Up to 689 bytes a new commit or
  `up.forget` works on that firmware too. A longer record does not fit its
  buffer, so there `up.commit`, `up.on` and `up.forget` answer `ERROR` 12
  `detail="nvs"`. Then only a newer image helps, or a
  [factory reset](security-hardening.md#factory-reset), which erases `osup`
  without reading `cfg`. That reset also erases every other setting and gives
  the device a new Thing id.
- Each secret has two slot keys, one blob each. They are `s3kid_a` and
  `s3kid_b`, `s3sec_a` and `s3sec_b`, `sckey_a` and `sckey_b`, and
  `azsas_a` and `azsas_b`. `cfg` names the live slot of each.

**CA files.** They live in `/flash/osup/`, outside the archive root
`/flash/output`, so `LIST`, copy back, quarantine and the flash spool never
see them. There are two slot files, `ca_a.pem` and `ca_b.pem`, and `cfg`
names the live one. The storage worker alone reads and writes them, like
every file after startup. The upload task gets the CA through a worker job
into PSRAM at boot and after each commit. Each CA write goes to the unnamed
slot through a temporary file.

1. Remove a stale unnamed slot file, which no `cfg` names.
2. Write `ca_<slot>.tmp`, fsync it and close it.
3. Read it back and compare the CRC-32.
4. Rename it to `ca_<slot>.pem`.

**Commit order.**

1. Write each changed secret into the slot `cfg` does not name, and the CA
   file as above. Each NVS write is one set, one `nvs_commit` and a
   readback.
2. Write `cfg` naming the new slots, with one set and one `nvs_commit`, then
   read it back. This write is the commit point.
3. Erase every slot key and CA file that the new `cfg` does not name. That
   includes the secrets and CA of another kind after a
   [kind or flavour change](#kind-and-flavour).

**Failure before the commit point.** A failure in step 1 erases the new slots
best effort and answers `ERROR` 12 `detail="nvs"`, or `detail="up.ca"` for a
CA file that could not be written. The old `cfg` still names the old slots,
which nothing touched, so the old target stays complete and in use.

**Failed or uncertain `cfg` write.** The set or `nvs_commit` may answer an
error, or the readback may differ, while the new value is in flash anyway.
After any of these the device reads `cfg` back from NVS again.

- When the read succeeds, the record it finds is the stored target, old or
  new. The device erases only the slot keys and CA files that this record
  does not name.
- When that record is the new one, the commit took effect, and the request
  answers `CONFIG` like a good commit.
- When it is the old one, the request answers `ERROR` 12 `detail="nvs"`.
- When `cfg` cannot be read at all, the device erases nothing and answers
  `ERROR` 12 `detail="nvs"`. It no longer knows which slots `cfg` names, so
  the next commit, `up.on` or `up.forget` reads `cfg` again first and
  answers `ERROR` 12 `detail="nvs"`, touching nothing, until that read
  works. The next boot runs the same check. A boot that cannot read `cfg`
  is in the same state.

**`up.forget` order.**

1. Drop any draft.
2. Write an empty `cfg` (no kind, `on` 0, `gen` plus one, no slots). This is
   the commit point.
3. Erase every slot key and CA file. A CA file counts as not erased while
   the flash volume is not mounted, as it may still be there.

A failed or uncertain write in step 2 follows the rule above. When the read
back still holds the old target, nothing is erased and the request answers
`ERROR` 12 `detail="nvs"`. When step 3 cannot erase a slot key or CA file,
the target is gone anyway (page 8 shows no kind) and the request answers
`ERROR` 12 `detail="nvs"`, so the phone sends `up.forget` again. Boot erases
what is left too. After a commit, a failed step 3 answers `CONFIG`, the new
target is in use, and the next boot erases the rest.

**Power loss and boot.** ESP-IDF NVS keeps a key's old value when power fails
while its new value is written (NVS library docs, error recovery). So a power
cut before the `cfg` write keeps the old target, and a power cut after it
boots the new one. Boot reads `cfg` and every `.tmp` in `/flash/osup/` goes.
When the target is whole, or there is none, it erases every slot key and CA
file that `cfg` does not name.

- A slot or CA file whose length or CRC does not match `cfg` makes the
  target incomplete (`complete` 0, status `err` `config`). Then nothing
  uploads and nothing is erased, not even the slots `cfg` does not name.
  Sending the same commit again reads the slots once more, so a slot that
  failed one read is back without a reboot. The uploader loads the target
  again on its next step even though `gen` stays, and `up.retry` makes that
  step run now.
- NVS is not encrypted, and an erased value stays readable in flash until
  NVS reclaims its page (#170), see the
  [0006 threat model](decisions/0006-upload-to-any-object-storage.md#threat-model).

None of this is measured on hardware yet.

**No flash volume.** Every board today builds with
`CONFIG_OS_LOGGER_FLASH_FALLBACK=y` and has the FAT volume at `/flash`. A
board built without it, or whose volume is off because its mount failed
after the one format ([decision 0004](decisions/0004-flash-fallback-archive.md)),
has no CA store.

- There a commit with a non empty `up.ca` answers `ERROR` 12
  `detail="up.ca"`, and the target uses the built in CA bundle only.
- A committed target with `ca_set` 1 whose CA file the device cannot read,
  for example because the volume stopped mounting, is incomplete (`complete`
  0, `err` `config`). Uploads stay stopped until the owner commits again
  without `up.ca` or the volume mounts.
- A full volume refuses the CA write with `detail="up.ca"` too. The CA file
  is at most 4096 bytes, and the device never deletes archive files to make
  room.

#### Ledger and destination

One target is active at a time. The ledger on the card records each object
the device put, one folder per destination, at
`upload/ledger/<id>/thing=<uuid>/year=YYYY/month=MM/day=DD.log`. `<id>` is 8
lower case hex digits, a CRC-32 over the kind, the flavour, the endpoint
scheme, host and port, the bucket (the source.coop account or the Azure
container), the source.coop product, the Azure account and `up.prefix`.
Region, style, `up.create_only`, `up.public_endpoint` and the credentials do not change where an
object lands, so a commit that changes only those keeps the ledger.

- A commit that moves the target to another destination starts that
  destination's ledger. Every dated file of this Thing on the card then
  uploads again, oldest first, and the first Thing Collection there goes up
  after that backfill. Files of another Thing stay
  local, as on any destination. The backfill puts follow the target's
  create only policy like every other put, so with `up.create_only=off`, or
  a generic Backblaze target in `auto`, they carry no write precondition and
  can replace an object of the same name. Switching back finds the old
  ledger and uploads only what is new.
- `osup/ext`, the extent the Collection reports, belongs to one
  ledger. Version 2 carries the ledger id, so a switch rebuilds it from the
  File Items recorded in the new ledger during the census, and a record from
  another ledger is never folded into it.
- A new destination can lead to files that are there already, for example a
  gateway in front of the same folder. Each of them answers 412 and counts in
  `taken`. The device then reads the File Item on the card and records it with the
  etag `unsent` and its extent. It sends nothing for it. The Collection goes up
  after that, so its range covers every file that is on the card and in the store.
  A file that is in the store and no longer on the card is not covered. A `taken`
  line without such an Item, from an earlier build, is completed on the first walk
  after the update.
- `up.forget` and a destination change never delete a ledger. Ledger folders
  of earlier destinations, and a `upload/ledger/thing=<uuid>/` folder an
  earlier build wrote, stay on the card unread.
- The Thing Collection names the mobility of its latest uploaded file, taken from
  the File Item of that file on the card, and not the present `thing.mobility`.
  After the owner changes it, the Collection follows with the first file that has
  the new value. The latest file is the one with the latest window start, then the
  latest end, then the greater name. The census finds it in the ledger, so a restart
  changes nothing. When that Item cannot be read, or the ledger on the card is new,
  the Collection names the present setting until the next upload. Images up to
  v0.1.0 always name the present setting.
- After a firmware update the Thing Collection names the board template of
  the running firmware, which writes the latest file. The profile
  ([Writers](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/PROFILE.md#writers))
  takes the template link from the file with the latest `end_datetime`.
  Each Parquet keeps its own footer `template.href`, so files from an older
  template still name it. Until the first file of the running firmware is
  up, for example when a backfill of older files ends right after an
  update, the Collection names the newer template while the latest uploaded
  File Item names the older one. Every uploaded object makes the Collection
  due again, so it is put once more after that first file, within one
  rotation interval, and then both agree.

#### NVS budget

Every board has `nvs` at `0x9000`, size `0x5000`, five pages of 4096 bytes.
`otadata` follows at `0xE000`, so the partition cannot grow. A page holds
126 entries of 32 bytes. NVS keeps one page free for garbage collection
(`available_entries` in `nvs_pagemanager.cpp`), so 4 × 126 = 504 entries
hold live data.

The cost model follows the ESP-IDF 6.1.1 NVS docs (pages and entries, entry
structure) and source.

- an integer is 1 entry,
- a string of n bytes with its NUL is 1 + ⌈n/32⌉ entries in one page,
- a blob of n bytes is 1 index entry plus, per chunk, 1 header entry and
  ⌈chunk/32⌉ data entries,
- each namespace is 1 more entry,
- a rewrite writes the new value before it erases the old one.

Today's worst case comes from the keys the firmware writes and the pinned
sdkconfig.

| Namespace | Keys at their largest | Entries |
| --- | --- | --- |
| `oscfg` | `cfg` 829 B, `owner` 433 B, `setup` 20 B | 48 |
| `parquet` | `thing` 37 B string, `codec` u8, `boots` 260 B, which this firmware leaves unread, `slots` 192 B, the used names, `named` u8 (#145) | 25 |
| `osflash` | `formatted` u8, `copies` u32 | 3 |
| `osdump` | `reported` 37 B | 5 |
| `ospanel` | `ui` 13 B, e-paper boards only | 4 |
| `nimble_bond` | `CONFIG_BT_NIMBLE_MAX_BONDS=3`, so `our_sec` and `peer_sec` 88 B each per bond, 12 `cccd_sec` of 16 B, 3 `csfc_sec`, `local_irk`, 3 `rpa_rec` | 88 |
| `phy` | `cal_version`, `cal_mac` 6 B, `cal_data` 1904 B | 67 |
| **Firmware model** | | **240** |

Each board also holds entries that this firmware does not write and that
nothing may erase, because NVS is never erased during a migration. The
review of PR #263 counted them from the entry state bitmaps of the latest
owner backups, without reading any value.

| Board, backup | Entries outside the model |
| --- | --- |
| CoreS3, 2026-11-21 | about 57. The config and dump namespaces retired by the rename, 46 and 4, `M5GFX` 1, `nvs.net80211` 1, the old `parquet/station`, and 4 namespace entries |
| Waveshare ePaper-3.97, 2026-11-21 | about 48. Factory `nvs.net80211` 30, an unnamed namespace 10, `alarm` 3, `wifi_state` 1, and 4 namespace entries |
| Waveshare V2, 2026-10-14 | about 34, `nvs.net80211` from before this firmware |
| CrowPanel, 2026-11-21 | about 1, `nvs.net80211` |

The upload target adds these entries. Each blob over 400 B counts one more
chunk header, in case NVS splits it across two pages.

| Upload item | Entries |
| --- | --- |
| `osup` namespace | 1 |
| `cfg` at 780 B (`s3` `generic` with every field at its widest, 683 B and 25 entries without `up.public_endpoint`) | 28 |
| An `azure_sas` slot, the 512 B SAS, the largest slot set | 19 |
| An `s3` slot set, key id and secret of 128 B each | 12 |
| A `sourcecoop` slot set, the 40 B key | 4 |
| `ext`, the uploaded extent summary of 57 B, version 2 with its ledger id (#144) | 4 |
| `put`, the remembered PUT of 24 B, only while a PUT has no answer yet (#145) | 3 |
| A committed target, its extent and `put`, 1 + 28 + 19 + 4 + 3 | 55 |
| During a commit, both `cfg` copies, two slot sets, `ext` and `put`, 1 + 2 × 28 + 2 × 19 + 4 + 3 | 102 |

The storage worker writes the commit, `ext`, `put` and `parquet/slots`, one at a
time, so no rewrite of the other three lands inside a commit. The worst moment is a commit in flight while an
`oscfg` rewrite (28 entries) and a PHY recalibration (63 entries) land at the
same time. That is 91 more.

| Board | Model plus legacy | With a target | During a commit | Commit, `oscfg` rewrite and PHY recalibration | Free of 504 |
| --- | --- | --- | --- | --- | --- |
| CoreS3 | 240 + 57 = 297 | 352 | 399 | 490 | 14 |
| Waveshare ePaper-3.97 | 240 + 48 = 288 | 343 | 390 | 481 | 23 |
| Waveshare V2 | 240 + 34 = 274 | 329 | 376 | 467 | 37 |
| CrowPanel | 240 + 1 = 241 | 296 | 343 | 434 | 70 |

So the fullest board, the CoreS3, keeps 14 entries free in the
worst case, and 152 with a committed target in normal use. This is arithmetic, no
board was measured. The table takes one widest target that no board can have, the
`cfg` of `s3` `generic` with the slots of `azure_sas`. Without
`up.public_endpoint` each worst case has 6 entries more. A blob needs its entries in one page, so NVS can refuse a
write a little before the last free entry. `slots` and `put` are packed to 6 and
1 data entries for this reason, one byte more in either costs an entry. A full
NVS makes the file take a random number, see
[0007](decisions/0007-predictable-names-and-day-index.md). That fit is also why
`up.endpoint` and `up.prefix` stop at 128 bytes, `up.source_url` at 96
bytes (the `owner.url` limit) and `up.az.sas` at 512 bytes. A container SAS
with a stored access policy is about 120 bytes, and one with `sp`, `st` and
`se` about 200.

**A full NVS keeps the old target.** If NVS has no room, a slot write in
commit step 1 answers `ESP_ERR_NVS_NOT_ENOUGH_SPACE`. That is a failure
before the commit point, so the new slots are erased, the request answers
`ERROR` 12 `detail="nvs"`, and the old `cfg` and slots stay. A `cfg` write
that finds no room never lands, and the re-read rule above finds the old
record.

The Wi-Fi driver's own namespace `nvs.net80211` is not counted. A factory
reset erases it (#170). The firmware
calls `esp_wifi_set_storage(WIFI_STORAGE_RAM)`, but the closed driver may
still write defaults, beyond the legacy entries above. So the implementation
PR sets `CONFIG_ESP_WIFI_NVS_ENABLED=n` or measures that namespace. Its
bench step under #61 logs `nvs_get_stats` (used, free and available entries,
namespace count) on each of the four boards as they are, never freshly
erased, before a commit, during it with every field at its widest, and
after it.

The CA stays out of NVS because a 4096 byte CA in two slots would add about
262 entries, more than the 152 the CoreS3 has free with a target. A session token for `s3` is
not offered for the same reason and because it cannot last (see
[0006](decisions/0006-upload-to-any-object-storage.md#options-not-taken)).

### Reading back

Pages show the committed target, never the draft. Over BLE they use the
usual `CONFIG` or `CONFIG_CHUNK` envelope, over LAN a `CONFIG` frame. Worst
cases are compact JSON with every field at its widest, checked by the
implementation's host test.

| Page | JSON |
| --- | --- |
| 8 | Target. Always `on`, `kind` (null without a committed target), `complete`, `draft`, `gen`, `create_only`, `ca_set`, `ca_sha256`, then one object for the committed kind, `s3`, `sc` or `az`. 392 bytes at the worst case (`sourcecoop`) |
| 9 | `{"up":{"endpoint":"","public_endpoint":""}}`, 267 bytes at the worst case. `public_endpoint` is always there, so a page without it is from firmware that does not know the key |
| 10 | `{"up":{"prefix":"","source_url":""}}`, 260 bytes at the worst case |
| 11 | Upload status, see [below](#upload-status-page-11), 448 bytes at the worst case |
| 12 | `{"up":{"host_name":"","host_url":""}}`, 261 bytes at the worst case, with every `host_name` byte escaped |

Page 8 for each kind, with example values.

```json
{"up":{"on":1,"kind":"s3","complete":1,"draft":0,"gen":3,"create_only":"auto","ca_set":0,"ca_sha256":"",
 "s3":{"flavor":"aws","region":"eu-central-1","bucket":"<bucket>","style":"virtual","http_lan":0,
 "key_id_set":1,"secret_set":1}}}
{"up":{"on":0,"kind":"sourcecoop","complete":1,"draft":0,"gen":1,"create_only":"auto","ca_set":0,"ca_sha256":"",
 "sc":{"account":"<account>","product":"<product>","service_account":"<owner>--<name>","key_set":1}}}
{"up":{"on":1,"kind":"azure_sas","complete":1,"draft":0,"gen":2,"create_only":"auto","ca_set":0,"ca_sha256":"",
 "az":{"account":"<account>","container":"<container>","sas_set":1,"se":1829174400}}}
{"up":{"on":0,"kind":null,"complete":0,"draft":0,"gen":0,"create_only":"auto","ca_set":0,"ca_sha256":""}}
```

- `complete` is 1 when the stored target passes every commit check and every
  secret loads with its CRC. It is 0 without a target or with a damaged slot.
- `draft` is 1 while any link holds a draft.
- `gen` counts commits that changed something and `up.forget` calls, a u32
  that wraps.
- `ca_sha256` is the first 16 hex digits of the SHA-256 of the decoded PEM,
  empty when `ca_set` is 0.
- `az.se` is the SAS expiry as Unix seconds, or null when the SAS has no
  `se` because its stored access policy holds the expiry.

### Upload status (page 11)

```json
{"up":{"state":"uploading","collection":"ok","err":null,"code":"","http":201,"retry_s":null,
 "queued":12,"done":40,"taken":0,"refused":0,"kib":610,"last_ok":1797465600,"last_err":null,
 "test":{"state":"done","result":"ok","create_only":"honoured","overwrite":"ok",
 "err":null,"code":"","http":200,"at":1797465000}}}
```

| Key | Meaning |
| --- | --- |
| `state` | `off` (`up.on` is 0), `no_target` (on, but `complete` is 0), `wait_network` (no Wi-Fi IP), `wait_clock` (no UTC from the phone or network time this boot, the RTC alone never counts), `wait_storage` (the card is not usable, so the ledger is not), `backoff` (a transient error, see `retry_s`), `stopped` (needs the owner, see `err`), `uploading` (objects pending, or Items of `taken` or `refused` files still to be read, then `queued` can be 0) or `idle` (caught up) |
| `collection` | whether the device can publish the Thing Collection. `ok`, `no_target` (no complete target), `no_provider` (`owner.provider` is empty), `no_host_url` (the owner hosts the bucket and `owner.url` is empty, so the `host` provider has no `url` as the profile requires) or `no_source_url` (a [mirror](#providers-and-mirrors) with no `up.source_url`) |
| `err` | the last error class, null after the next success. Classes are listed below |
| `code` | the provider error code of that error, at most 40 bytes of `[A-Za-z0-9.]`, such as `AccessDenied` or `InvalidIdentityToken`, empty when none |
| `http` | the HTTP status of the last response, null before any |
| `retry_s` | whole seconds to the next attempt while `state` is `backoff`, at most 3600, else null |
| `queued` | Parquet files and File Items still to upload, files of the slot in use and [files that come too early](#files-that-come-too-early) included and the Items of `taken` and `refused` files not, counted by the last complete archive walk, null before the first walk of the boot. A u32 that saturates |
| `wait_until` | Unix seconds at which the device goes on with files that the store takes only later, see [Too early](#files-that-come-too-early). The key is there only while such a file waits, `state` is `uploading` or `idle` and `err` is null. Images up to v0.2.0 never send it |
| `done` | objects put since boot, or found there from our own lost retry, a u32 that saturates |
| `taken` | files on the card whose name the store had before, so they were not uploaded. The device does not compare the bytes, so they can be the same or others. Counted by the last complete archive walk like `queued`, so it is still there after a restart. Null before the first walk of the boot, a u32 that saturates |
| `refused` | files on the card that the rules of the store do not take, see [Refused](#refused-files). Counted like `taken`, so it is still there after a restart. Null before the first walk of the boot, a u32 that saturates. Images up to v0.1.0 do not send it |
| `kib` | KiB put since boot, a u32 that saturates |
| `last_ok` / `last_err` | Unix seconds of the last success and the last error since boot, null when none |
| `test` | the last [test target](#test-target) result since boot |

Error classes. *Stop* means the uploader waits for a new commit (a changed
`gen`) or `up.retry`. *Backoff* retries from 30 s, doubling up to 1 h. README.md, AGENTS.md and the
Collection are one try with a backoff of their own, so the wait also grows when only
the last of them fails, and new data files go up meanwhile. Page 11 then has `state`
`backoff` with that `err` between the files. A file that fails holds everything.
Images up to v0.2.0 try the three again every 30 s.

| `err` | When | Then |
| --- | --- | --- |
| `config` | the stored target is incomplete or damaged | stop |
| `auth` | HTTP 401 or 403, such as `AccessDenied`, `InvalidAccessKeyId`, `SignatureDoesNotMatch`, Azure `AuthenticationFailed` or `AuthorizationPermissionMismatch`, an STS `InvalidIdentityToken` or any STS 4xx but 408 and 429 | stop |
| `expired` | the SAS `se` has passed (no request is sent) | stop |
| `not_found` | `NoSuchBucket`, Azure `ContainerNotFound`, or a 404 on PUT | stop |
| `region` | a 301 or `PermanentRedirect`, or `AuthorizationHeaderMalformed` naming the region | stop |
| `rejected` | any other 4xx, such as `InvalidDigest` or Azure `InvalidMd5`, and 501 `NotImplemented` | stop |
| `http_refused` | an `http://` endpoint that is no longer a private IPv4 literal, or `up.s3.http_lan` is 0 | stop |
| `skew` | `RequestTimeTooSkewed` | backoff |
| `conflict` | 409 `ConditionalRequestConflict` | backoff |
| `throttled` | 429, `SlowDown`, `Throttling` or Azure `ServerBusy`, but not a file that comes [too early](#files-that-come-too-early) | backoff |
| `server` | any other 5xx | backoff |
| `sts` | the source.coop STS exchange failed without an auth answer | backoff |
| `dns`, `connect`, `tls`, `timeout` | name lookup, TCP, TLS handshake or verification, or a 30 s request timeout failed | backoff |
| `io` | the storage worker could not read a file or append the ledger, or the store read other bytes than the device hashed (`BadDigest`, `XAmzContentSHA256Mismatch`, Azure `Md5Mismatch`), or the device had too little internal memory to start the upload task (#297) | backoff |
| `offline`, `clock` | only in `test.err`, the test found no network or no trusted UTC | |

A 412, or an Azure 409 `BlobAlreadyExists`, on a create only PUT means the
store already has that name. The device tells two cases apart
([record 0007](decisions/0007-predictable-names-and-day-index.md)).

- **Our own retry.** The device remembers the last PUT whose answer was lost,
  by name, size, CRC-32 and destination. When all four match, the object counts
  in `done`.
- **Taken.** Any other 412. The file counts in `taken` and never in `done`,
  `last_err` is set, the log says `PARQUET ERROR operation=upload reason=taken`,
  and the upload goes on with the next file. The file stays on the card and its
  Item is not uploaded. The device reads the time range and the box from that
  Item on the card, so the Thing Collection covers the file, see
  [Ledger and destination](#ledger-and-destination). When `taken` is above 0 the
  app tells the owner. The number alone does not say that the bytes differ. After
  a change of the target it is normal, when the new one leads to the same files.

`err` stays null in both cases and nothing backs off.

#### Refused files

A store can answer that its rules do not take one file, because of the mobility,
the content, the size or the date of the file ([#340](https://github.com/walkthru-earth/opensensor-space-firmware/issues/340)).
That answer is HTTP 400 together with the S3 error code `ObjectNotAccepted`, both
exactly, for a Parquet or a File Item. The device never reads `Message`.

- The device steps over this one file with no wait and no stop. `err` stays null,
  `last_err` is set, the file counts in `refused` and never in `done`, and the log
  says `PARQUET ERROR operation=upload reason=refused`.
- The file stays on the card and is in the ledger with the etag `refused`. The
  device never offers it to the same store again by itself, also not after a
  restart. Another store has its own ledger and is offered the file.
- The rules of a store can change, and the device does not learn of it. With
  `up.retry` a person asks for one more offer. The device then counts anew, so
  `refused` goes to 0 and the files join `queued`, and offers each of them once,
  oldest first. Only a file whose last answer was lost goes before them, and once
  more in its turn if it is refused. One that is refused again counts in
  `refused` again. One that is taken leaves the count, and its Item follows. A
  reset of the board, a new mount of the card or a change of the target ends the
  offer, so what had no turn yet stays refused.
- The Item of a refused Parquet is not uploaded. Its ledger line has the etag
  `unsent` and no extent. When only the Item is refused, its Parquet stays in the
  store without one.
- A refused file adds nothing to the range and the box of the Thing Collection.
- Any other status with this code, any other 400, 401 or 403, and this answer for
  `collection.json`, README.md, AGENTS.md or a probe keep the class in the table
  above. A refused key or a wrong setting still stops the upload.

When `refused` is above 0 the app tells the owner until a person confirms it, and
again when the number grows. An image without this rule,
such as v0.1.0, reads the etag `refused` as that of an uploaded file. It does not
offer the file again and leaves its lines as they are.

#### Files that come too early

A store can take the files of a day only later. The contract is in
[Hosting](https://github.com/walkthru-earth/opensensor-registry/blob/main/docs/hosting.md)
of the registry. The answer is HTTP 429 with this body, for a Parquet or a File
Item.

```xml
<?xml version="1.0" encoding="UTF-8"?>
<Error><Code>ObjectTooEarly</Code><NotBefore>2027-01-05T00:00:00Z</NotBefore><Message>This file may come later</Message></Error>
```

- The device leaves out this file and every one whose 15 minutes start at the
  same time or later. Older files still go, one request is enough for all that
  wait, and they stay in `queued`.
- It is no error. `err` stays null, `last_err` does not change, nothing backs
  off, and nothing goes to the ledger or to NVS. `http` is 429 until the next
  answer. The log says `UPLOAD reason=too-early wait_s=<n>`.
- When nothing else is left, `state` is `idle` and the Collection goes up with its
  README.md and AGENTS.md, if it is due. It names only files that are up.
- The device goes on at `NotBefore` and a random time of up to 30 minutes more.
  `wait_until` and `wait_s` have both in them. The wait runs on the monotonic
  clock, so a clock that is set meanwhile does not change it.
- The wait is in memory only. After a restart, a new target or `up.retry` the
  device tries one file and hears it again.
- `NotBefore` has to be there once, be exactly `YYYY-MM-DDTHH:MM:SSZ`, be later
  than now and at most 3 days away. If not, or when the body has a second `Code`
  or is over 4096 bytes, the answer is `throttled` like any other 429. So is this answer for the
  Collection, README.md, AGENTS.md or a probe.

Images up to v0.2.0 read this answer as `throttled`. They lose no file, but while
the oldest file waits they send nothing else, the Collection included.

Source.coop
`ExpiredToken` refreshes the credentials and is not an error either.

STATUS `nt` bit 6 `upload_stopped` (#144) is raised while `state` is
`stopped`, so a phone that reads only STATUS can tell the owner to fix the
target. It has the lowest priority of all notices, since every row is still
on the card.

### Create only

| `up.create_only` | `s3` flavour `aws` or `generic` | `s3` flavour `gcs` | `sourcecoop`, `azure_sas` |
| --- | --- | --- | --- |
| `header` | `If-None-Match: *` | `x-goog-if-generation-match: 0` | `If-None-Match: *` |
| `off` | none | none | none |
| `auto` | as `header`, but none when the endpoint host ends in `.backblazeb2.com` | as `header` | as `header` |

The header goes on each Parquet, File Item and create probe PUT. The
Collection, its README.md and AGENTS.md are always plain overwrites, uploaded
together each time the device writes the Collection. With `off`, or a store
that ignores the header, a retry rewrites the same bytes under the same key.
A name used twice would replace the first object with no error there.

### Test target

`up.test=1` asks the upload task to prove the committed target with two small
probe objects. It answers `ERROR` 12 `detail="up.test"` without a complete
committed target and `ERROR` 7 `detail="up-test"` while a test runs.
Otherwise the `CONFIG` reply comes at once, page 11 shows `test.state`
`running` within a second, and the app polls page 11 every 2 s for up to
150 s. The test runs whether `up.on` is 0 or 1, waits for an object PUT in
flight to finish first, and never clears a stop.

The probes go under `<prefix>/_probe/thing=<uuid>/`, or `_probe/thing=<uuid>/`
with an empty prefix. The create probe is `create/<32 hex boot id>-<n>.json`
and the overwrite probe `overwrite/<32 hex boot id>-<n>.json`, where `n`
counts tests since boot from 1. A body is at most 256 bytes of JSON,
`{"probe":1,"thing":"<uuid>","fw":"<firmware id>","utc_s":<now>}`. A prefix
segment must start with a letter or digit, so no Thing's prefix holds
`_probe`, and no Thing's glob or catalog walk ever reaches a probe. The
device never deletes probes. The owner may delete `_probe/` at any time.

1. Without network or trusted UTC the test ends with `result` `failed` and
   `err` `offline` or `clock`. For `sourcecoop` it first trades the key for
   credentials, or reuses fresh ones.
2. The create probe, sent exactly like a Parquet, with the
   [create only](#create-only) header when the target uses one. When a header
   is in use and the store answers 400, 501 or `NotImplemented` and the
   [class](#upload-status-page-11) of that answer is `rejected`, the store
   refuses the header, so `create_only` is `rejected` and the test ends with
   `failed` and `err` `rejected`. A 400 of another class, such as `region`,
   `auth` or `throttled`, says nothing about the header. A digest error (`BadDigest`, `InvalidDigest`,
   `XAmzContentSHA256Mismatch`, Azure `Md5Mismatch` or `InvalidMd5`) is not about
   that header, so `create_only` stays `untested`. The
   same holds when the store never answered the probe, because no reply came or
   source.coop refused the key or the session. `err` says why, and `code` can be
   empty then. Any
   other answer but 2xx ends the test with `failed` and the error class. A bucket policy that only admits data PUTs
   with the header is tested here too, because the how-to gives the create
   probe the same rule as the data.
3. When a header is in use, the same PUT again. 412 (or Azure 409
   `BlobAlreadyExists`) is `create_only` `honoured`, 2xx is `ignored`, 400,
   501 or `NotImplemented` of the class `rejected` is `rejected`, anything else,
   a digest error too, ends the test with `failed`. With no header it is `off`.
4. The overwrite probe, sent twice without a header, like the Collection.
   2xx both times is `overwrite` `ok`, 401 or 403 of the store is `denied`. A key
   refused at the source.coop session leaves it `untested`.

`test.result` is `ok` when step 2 passed, `create_only` is `honoured`,
`ignored` or `off`, and `overwrite` is `ok`. Otherwise it is `failed`, with
`err` `rejected` for a rejected header and `auth` for a denied overwrite.
A test that found no memory to start the upload task ends with `err` `io`, and
that result stays until a newer test ends.
Fields a test did not reach read `untested`. `test.state` is `idle` before
the first test of a boot, then `running` or `done`. `test.at` is the Unix
second the test ended, null without UTC.

### Example

Setting an AWS target over BLE, one request per block.

```
SET_CONFIG  up.kind=s3
            up.s3.flavor=aws
            up.s3.region=eu-central-1
            up.s3.bucket=<bucket>
            up.s3.style=virtual
            up.prefix=opensensor
SET_CONFIG  up.s3.key_id=<key id>
            up.s3.secret=<secret>
            up.commit=1
GET_CONFIG  8, 9, 10, 12
SET_CONFIG  up.test=1
GET_CONFIG  11, every 2 s until test.state is done
SET_CONFIG  up.on=1          after the owner confirms
```

An Azure SAS of 300 bytes goes as `up.az.sas=<first 256 bytes>` in one
request and `up.az.sas.add=<last 44 bytes>` in the next, then `up.commit=1`.

### Upload target ERROR details

| Code | `detail` | When |
| --- | --- | --- |
| 12 | `up-mixed` | `up.` keys share a request with keys of another prefix |
| 12 | `up-shape` | the request is none of the [request shapes](#request-shapes), its lines are out of order, a key repeats, or it has two `.add` lines |
| 13 | `ble-only` | a secret key over LAN or serial |
| 13 | `ble-auth` | a secret key over a BLE link that is not authenticated, pairing mode `none` |
| 7 | `up-draft` | another link holds the draft |
| 12 | the key | a value its row refuses, a key the draft's kind or flavour does not use, an `.add` that cannot continue its base key, the first key the commit check refuses, or `up.ca` when the CA file cannot be stored |
| 12 | `up-no-draft` | `up.commit` with no draft from this link |
| 12 | `up.on`, `up.test` | `up.on=1` or `up.test=1` with no complete committed target |
| 7 | `up-test` | `up.test` while a test runs |
| 12 | `nvs` | a commit, `up.on` or `up.forget` failed to save |

The checks run in the order of the table, so a LAN request that mixes
prefixes answers `up-mixed` before `ble-only`.

## Protocol 3 contract

All multi-byte fields are little-endian. The goldens below are produced by the
firmware encoders and checked by `pixi run disconnect-test`.

### Disconnect reasons

| Code | Name | When |
| --- | --- | --- |
| 0 | `unknown` | BLE controller reason without a mapping. `err` carries the HCI code |
| 1 | `idle-timeout` | LAN, no bytes from the phone for 300 s |
| 2 | `handshake-timeout` | LAN, no complete `OSS1` + token within 5 s. BLE, the link was still not secure at its [deadline](#pairing-modes), 30 s after connect or 60 s after the passkey was shown, at most 120 s after connect (#258) |
| 3 | `auth-failed` | LAN token mismatch, or BLE encryption failed |
| 4 | `sessions-full` | LAN, three slots taken, or the same address already has a handshake pending. Sent after `ERROR` op=0 code 7 `detail="sessions-full"` or `"handshake-pending"`, with `generation` 0 |
| 5 | `slow-peer` | LAN peer accepted no byte for `slow_peer_ms` (15 s) while frames were queued, `err` is `EAGAIN`. BLE host accepted no `response` notification for `progress_timeout_ms` (15 s) while one was queued, `err` is 0 |
| 6 | `tx-overflow` | LAN frame larger than the peer's transmit ring, the session could not be opened in it, or a `queue-full` refusal found the ring full |
| 7 | `malformed` | LAN framing or length error |
| 8 | `wifi-lost` | the station lost its IP |
| 9 | `lan-disabled` | `lan.on=0`, Wi-Fi off, or radios turned off |
| 10 | `token-rotated` | `lan.rotate_token=1` dropped every session |
| 11 | `reboot` | `REBOOT` was accepted. LAN sessions get BYE after `REBOOTING`. A BLE peer still connected when the delay ends is disconnected with this reason before the restart. The device waits up to 1 s for the close and records the event itself if the stack never reports it |
| 12 | `peer-closed` | the phone closed. TCP EOF, or BLE HCI 0x13 |
| 13 | `recv-error` | LAN receive failed (`err` is the errno) |
| 14 | `send-error` | LAN send failed for another reason (`err` is the errno, `EPIPE` when nothing was written). BLE `response` notification failed with an error other than a buffer refusal, `err` is 0 |
| 15 | `server-stop` | the LAN server restarted to apply settings, or BLE stopped |
| 16 | `keepalive-failed` | BLE supervision timeout, HCI 0x08, or a LAN peer that stopped answering TCP keepalive probes or retransmissions (`err` is the errno, `ECONNABORTED` from lwIP). No BYE is sent because the peer is unreachable |

BLE maps the controller reason as follows. HCI 0x13 is `peer-closed`, 0x08 is
`keepalive-failed`, 0x16 (local host terminated) is the reason the device stored
before it called terminate, and anything else is `unknown` with `err` set to the
HCI code. BLE never sends BYE, so a phone learns its BLE reason from `DIAG`.
Unknown codes from a newer device must be shown as `unknown`, never rejected.

### Disconnect event

Every close (BLE, LAN, and a refused LAN client) appends one 16-byte event to
the persistent event ring and increments that reason's counter.

| Offset | Field | Type | Meaning |
| --- | --- | --- | --- |
| 0 | `uptime_s` | u32 | seconds since boot at the close |
| 4 | `generation` | u32 | the closed connection's generation |
| 8 | `reason` | u8 | [disconnect reason](#disconnect-reasons) code |
| 9 | `link` | u8 | 0 BLE, 1 to 3 the LAN slot, 255 a refused LAN client |
| 10 | `err` | i16 | errno or HCI code, clamped, 0 when not applicable |
| 12 | `queued` | u16 | frames still queued for that peer when the close began, BYE excluded, saturating |
| 14 | `boot_seq` | u16 | persistent boot sequence (see [persistent log](#persistent-log)) |

Golden event `78000000070000000302ffff00000200` is uptime 120 s, generation 7,
`auth-failed`, LAN slot 2, `err` −1, nothing queued, boot 2.

### BYE

A device-initiated LAN close on a usable socket follows this best-effort sequence.

1. The device queues `BYE` on the peer's transmit ring and closes the ring to
   further frames. For `slow-peer` and `tx-overflow` it first drops every frame
   that has not started on the wire, so BYE follows the frame in flight. For
   every other reason BYE follows all frames already queued, so a terminal
   `ERROR` or `REBOOTING` arrives before it, unless the ring is full, when
   unstarted frames are dropped to make room for BYE.
2. The LAN task sends what the socket accepts, then half-closes with
   `shutdown(SHUT_WR)`, so the phone reads BYE followed by EOF.
3. The device discards input and closes the socket when the phone closes or
   after `close_flush_ms` (500 ms), whichever is first.

There is no BYE when the phone ended the session (`peer-closed`), or when a
receive, send or keepalive failed (`recv-error`, `send-error`,
`keepalive-failed`), because the socket can no longer carry it. The event is still recorded for `DIAG`. A BYE that does not
fit before the deadline is lost, so a phone must treat EOF without BYE as reason
`unknown`. A refused client (`sessions-full`) receives `ERROR` op=0 code 7 and
BYE in one non-blocking send. The `ERROR` detail is `sessions-full` for a full
pool and `handshake-pending` for a second handshake from one address. The phone never sends BYE.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | type `0x4B` | u8 |
| 1 | `reason` | u8 |
| 2 | `generation` | u32, the generation that is closing |
| 6 | `err` | i16 |
| 8 | `queued` | u16 |
| 10 | `uptime_s` | u32 |

Golden `4b0104030201f5ff0300100e0000` is `idle-timeout`, generation 0x01020304,
`err` −11, 3 queued, uptime 3600 s. On LAN it is preceded by the length `0e00`
(16 bytes on the wire).

### GET_DIAG and DIAG

`GET_DIAG` (`0x0E`) takes no body. `DIAG` (`0x4C`) carries `boot_seq` u16, one
saturating u16 counter per reason code 0 to 16 (34 bytes), `n` u8, and then `n`
events, oldest first. The device includes the newest events that fit
`payload_max`, which is at most 61 events on LAN (1024 bytes) and 29 on BLE
(512 bytes). A link narrower than the 38-byte header receives `ERROR` op `0x0E`
code 7 `detail="mtu"`. Counters and events survive a warm reboot together with
the persistent log, so `boot_seq` in each event tells which boot it belongs to.

Golden, `boot_seq` 2, five `idle-timeout`, one `auth-failed`, one event (the
event golden above).

```text
4c0200 0000 0500 0000 0100 0000×13 01 78000000070000000302ffff00000200
```

### ABORT and ABORTED

`ABORT` (`0x0F`) takes no body and answers `ABORTED` (`0x4D`) with the opcode
it stopped. The transport task notes the ABORT as soon as it arrives, so the
storage worker sees it while a request on the same link (BLE, or the same LAN
peer) is still running or queued.

- A `LIST`, `READ` or `LOG_TAIL` that is running stops at the next frame and
  ends with `ERROR` op code 16 (`aborted`). It sends no `LIST_END`,
  `READ_END` or `LOG_END`. Frames already sent stay valid. A `READ` resumes
  from the last offset the phone stored.
- A `LIST` or `READ` queued before the ABORT never starts and answers only
  `ERROR` op code 16.
- A running `LIST` walks the card in steps of at most 32 directory entries.
  The worker checks for ABORT before each step and before each `FILE`, so
  the walk stops within one step, also in a large directory with no
  finalized file left to send.
- `ABORTED` follows those errors and names the first op the ABORT stopped, or
  0 when nothing was running. An op stopped on an earlier connection is never
  reported, so a new session sees `4d00`.
- Other ops run to completion. ABORT never affects another link or LAN peer.
- An ABORT refused with `ERROR` 7 `queue-full` stops nothing. Send it again.

Golden `4d00` (idle) and `4d03` (a stopped `READ`).

### LIST_END

`count` widens to u32. Golden `117011010001000066ed0000040000` is 70000 files,
1 partial, `sd_kib` 15558144, `sd_used_kib` 1024. A proto 3 phone must reject
a 13-byte `LIST_END`.

### LIST_SINCE

`LIST_SINCE` (`0x10`) lists the files of this Thing that are new since a
cursor the phone saved from an earlier `LIST_SINCE_END`. On a large archive it
reads a few folders instead of the whole card. It runs over BLE and LAN with
the same rules as `LIST` (one walk at a time, 32 directory entries per step,
`ABORT`, preemption and remount). A board without it answers `ERROR` 11 with
op `0x10`, and the phone falls back to `LIST`.

The request is exactly 33 bytes, little-endian.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | op `0x10` | u8 |
| 1 | `mount_epoch` | u32 |
| 5 | `day` YYYYMMDD, 0 for no floor | u32 |
| 9 | `boot` | 16 bytes |
| 25 | `seq` | u64 |

The answer is `FILE` frames, exactly as `LIST` sends them, then
`LIST_SINCE_END` (`0x4E`), 48 bytes.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | type `0x4E` | u8 |
| 1 | `count` | u32 |
| 5 | `partials` | u16 |
| 7 | `sd_kib` | u32 |
| 11 | `sd_used_kib` | u32 |
| 15 | `flags` | u8 |
| 16 | next `mount_epoch` | u32 |
| 20 | next `day` | u32 |
| 24 | next `boot` | 16 bytes |
| 40 | next `seq` | u64 |

The first 15 bytes have the `LIST_END` layout. `flags` bit 0 `full` means the
cursor did not match this mount and the board walked everything plain `LIST`
walks. Other bits are 0. `boot` and `seq` placed files without a UTC time. No
board writes such files now, so an answer holds a zero `boot` and the highest
`seq`, and the board does not read them from a request.

Golden request
`10d4c3b2a1db25350100000000000000000000000000000000ffffffffffffffff` is epoch
`0xa1b2c3d4`, day 20260315, a zero `boot` and the highest `seq`.
Golden end
`4e020000000000e80300000a00000000d4c3b2a1dc25350100000000000000000000000000000000ffffffffffffffff`
is 2 files, no partials, `sd_kib` 1000, `sd_used_kib` 10, no flag, then the
next cursor with day 20260316.

**The cursor is opaque.** The phone stores the 32 cursor bytes as they came
and sends them back unchanged. It never builds or edits one, except the
all-zero cursor, which asks for a full listing and returns a first cursor.

**What the board walks.**

- The mount epoch is the FAT volume serial of the card. A cursor from another
  card, a reformatted card or a board that cannot read the serial (epoch 0)
  gets the `full` listing. On a board with the internal flash fallback root
  (decision record 0004) the epoch steps by one for each file copied back from
  flash to the card. The count lives in NVS (`osflash/copies`) and is stored
  ahead of each copy, so a reboot never brings back an epoch from before a
  copy. Every mount reads the count, also when the flash mount failed. Without that count the epoch is 0 and copy back waits. The board
  answers `full` while flash holds files. While no card can be listed it
  walks flash alone and hands out epoch 0, so that cursor never matches the
  card when it comes back. A cursor never skips a file that moved.
- Dated files. The board walks `thing=<id>/year=…/month=…/day=…` from a
  floor day up, and skips older year, month and day folders without reading
  them. The floor is the smallest of the cursor day, the UTC day before today
  and the lowest day this boot wrote a dated file in. A cursor day of 0 sets
  no floor. A floor before 2020 counts as no floor. A file the board writes
  into an older day folder, after a clock that moved back, is still found
  this way, as long as the board has not rebooted since.
- Files of other Things and `flash-conflict/` appear only in a `full` listing.

**Errors**, all with op `0x10`.

| Case | Answer |
| --- | --- |
| Length not 33, or a nonzero `day` that is not a valid YYYYMMDD | `ERROR` 1 `detail="cursor"` |
| No card or output folder | `ERROR` 8 |
| Another list running, a preempting close, a remount, more than u32 files, a name wider than `payload_max − 5` | `ERROR` 7 with `detail` `list`, `preempted`, `remount`, `count` or `mtu`, as for `LIST` |
| `payload_max` below 48 | `ERROR` 7 `detail="mtu"` before any `FILE` |
| `ABORT` | `ERROR` 16, then `ABORTED` naming `0x10` |
| Firmware without the incremental walk | `ERROR` 11 |

A walk that ends early sends no `LIST_SINCE_END`, and the phone keeps its
previous cursor. The board clears the `new_files` hint after it delivered
`LIST_SINCE_END`, as after `LIST_END`. `partials` counts only the `.partial`
files in the folders walked, and the incremental walk does not update the
STATUS `part` count, which follows the last full walk.

**Known limits and the audit.** The lowest dated day this boot wrote is kept in
RAM only, so the board writes nothing to NVS per listing. A clock moved back
across a reboot can put a file in a day folder below the next floor. The phone
therefore runs a periodic audit, a plain `LIST` or a `LIST_SINCE` with the all-zero cursor, for example once a day or every tenth
sync, and merges its result the same way.

The STATUS JSON stays at most 480 bytes. Since `ls` was added, `utc_ms` is
clamped to 13 digits and `clk_age_s` and `miss` to the u32 range, values a
valid 2020 to 2100 clock never reaches. The widest STATUS is 459 bytes, as in
[the response frames](#control-write-and-response-notify).

### GET_DESCRIPTOR

`GET_DESCRIPTOR` (`0x11`) returns one slice of the board template, the
`OpenSensorTemplate` JSON compiled into the image (`kTemplateJson`). It
works over BLE and LAN through the same dispatch. The bytes come straight from
flash, the board allocates nothing for it, and it never touches the card.

The request is exactly 7 bytes, little-endian.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | op `0x11` | u8 |
| 1 | `offset` | u32 |
| 5 | `length` | u16, at least 1 |

The answer is one `DESCRIPTOR_CHUNK` (`0x4F`).

| Offset | Field | Type |
| --- | --- | --- |
| 0 | type `0x4F` | u8 |
| 1 | `total` | u32, template size in bytes |
| 5 | `offset` | u32, echoes the request |
| 9 | bytes | `min(length, total − offset, payload_max − 9)` |

`payload_max` over BLE is the negotiated MTU minus 3, up to 512, and over LAN
it is 1024. A chunk therefore carries at most 503 bytes over BLE on an MTU 517
link, fewer on a smaller MTU, and at most 1015 bytes over LAN. A phone may ask
for more and gets the clamped amount.

Golden request `11000200000004` is offset 512 and length 1024. On a 1300 byte
template its answer starts `4f1405000000020000`, total 1300 and offset 512,
followed over LAN by the 788 bytes from 512 to the end. Over BLE on an MTU
517 link the same request returns 503 bytes.

**Errors**, all with op `0x11`, checked in this order. The first match
answers, so a 7 byte request with `length` 0 to an image without a template
gets `ERROR` 17.

| Order | Case | Answer |
| --- | --- | --- |
| 1 | Length not 7 | `ERROR` 1 `detail="descriptor"` |
| 2 | Image built without a template | `ERROR` 17 |
| 3 | `length` 0 | `ERROR` 1 `detail="length"` |
| 4 | `offset` ≥ `total` | `ERROR` 6 `detail="offset"` |
| 5 | `payload_max` of 9 or less | `ERROR` 7 `detail="mtu"` |

**How a phone downloads it.** Each request returns exactly one chunk, and the
board keeps no download state. The phone sends offset 0, learns `total`, then
asks for the next missing offset until it holds `total` bytes. A lost or late
reply costs one more request for the same offset. A chunk for an offset the
phone did not ask for is dropped. If `total` changes between chunks, the phone
drops what it holds and starts over from offset 0 once. A second change fails
the download. It can also re-request any range later.

**How a phone checks it.** `desc` is the SHA-256 of the exact downloaded bytes,
with no trailing NUL and no reformatting. The template cannot carry its own
hash, so the phone hashes what it received, checks that the hex digest starts
with the 16 hex `desc` from `info`, and checks the full 64 hex against the
template SHA-256 it already trusts, from the Parquet footer or the
`file:checksum` of the template link on the Thing Collection. A mismatch
means a corrupt download or a different image, and the phone discards the
bytes. `pixi run ble-sync descriptor --out <file>` does the same from a host.

### Persistent log

Board images with PSRAM and
`CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY=y` (CoreS3 and the Waveshare
logger) keep the log in a no-init PSRAM block of 112 header bytes, a 64 KiB text
ring and 64 event slots (66,672 bytes). The block starts 64 bytes into the
no-init segment, because ESP-IDF PSRAM init writes a probe word to physical
address 0 on every boot. The header carries magic `AQLG`, a version,
`boot_seq`, the ring and event positions, 32 u16 counter slots and a CRC-32
that every write updates. Every write also pushes the bytes it changed from the
write-back data cache to PSRAM, ring or event slot first and header last, so a
reset that skips `esp_restart` (watchdog, panic, reset pin) keeps them. After a
software, watchdog or chip reset a valid header is kept and `boot_seq`
increments. A power-on, brownout or unknown reset, or a header that fails
validation, starts empty with `boot_seq` 1. Lines and events logged before the
attach are appended. A build without the option or without initialized PSRAM
(the Waveshare diagnostic image) keeps a 4 KiB internal ring with 8 event
slots, `boot_seq` 0, and logs `LOG ring=internal reason=no-psram` or
`reason=no-noinit`. The build never fails for lack of PSRAM. Of the 32 counter
slots, 17 are used, one per [disconnect reason](#disconnect-reasons) code 0 to
16, and slots 17 to 31 stay reserved.

## LAN transport (v3)

The same request bodies and response frames as BLE, carried over **one TCP connection**. Nothing about file sync changes; only the envelope, discovery and authentication differ.

| Item | Value |
| --- | --- |
| Discovery | mDNS/DNS-SD service **`_ossync._tcp.local.`**, instance = BLE local name (`OS-xxxx`), host `os-xxxx.local`, TXT records `proto=3`, `thash=<8 hex>`, `fw=<firmware id>` and nothing else (#172). `thash` is the first eight lowercase hex digits of SHA-256 over the ASCII bytes `opensensor-mdns-thing-v1` followed by the Thing id. The Thing id input is the exact `thing` string from `info`, as ASCII, with no prefix such as `thing=` and no NUL. Goldens checked by `pixi run privacy-test`: `fixture` gives `bb8d19f2`, and `0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0` gives `7f346482`. The phone computes it for each Thing it knows to pick the service, then confirms the Thing id from `HELLO`. Present only while Wi-Fi is connected and `lan.on`. |
| Port | **47390** (unassigned at IANA; deliberately not Meshtastic's 4403). |
| Framing | Every message in both directions is `len` u16 LE followed by exactly `len` bytes. Phone → device: a control request body (first byte = opcode), ≤ 512 bytes. Device → phone: one response or push frame, ≤ `payload_max` = **1024** bytes, so `CHUNK` carries up to 1017 bytes. |
| Handshake | Within 5 s of connecting the phone sends `"OSS1"` (4 bytes) + `token` (32 bytes), **unframed**. Device answers a framed `HELLO` (proto, `payload_max`, info JSON). A wrong `OSS1` prefix or token receives a framed `ERROR` op=0 code 14, then a [BYE](#bye) with reason `auth-failed` (3), then the socket closes. No complete handshake within 5 s receives a BYE with reason `handshake-timeout` (2), then the socket closes. Each BYE is best effort. |
| Sessions | Up to **three authenticated LAN clients per sensor**, plus the single BLE connection. Each socket has its own handshake/parser, generation, file handle and idle deadline. New connections never evict active peers; a full three-slot pool receives `ERROR` op=0 code 7 and closes. Pending unauthenticated handshakes count toward the pool and expire after 5 s. One address holds at most one pending handshake (#258). A second connect from it before the first sends its token receives `ERROR` op=0 code 7 `detail="handshake-pending"`, then BYE `sessions-full`, and closes, even when a slot is free. Authenticated sessions from one address are not limited, and the phone that is still in its handshake is not affected. This bounds what one host can hold. Several hosts that connect and never send a token can still keep the pool full in 5 s cycles. That stays inside the trusted LAN threat model in the Security row below, and the owner's answer is to restrict the network or turn `lan.on` off. Idle limit: no bytes from that phone for 300 s closes only its session; `STATUS` (0x07) is the cheap ping. Disconnect, malformed framing and send failure affect only the originating socket. Token rotation, Wi-Fi loss and disabling LAN close every LAN session. Device-initiated closes on usable sockets attempt a [BYE](#bye) naming the reason. Peer close, receive/send failure and failed keepalive do not send BYE. |
| Pushes | `STATUS` (0x48) and `LIVE` (0x49) frames are pushed to every authenticated socket whenever the device would notify `status`/`live` over BLE. They may arrive **between any two response frames** (the sampling loop does not wait for a transfer); the phone dispatches on the type byte and must not assume `CHUNK`s are contiguous on the wire. Frames are never interleaved within a frame because each peer has one transmit ring. A peer holds at most one queued `STATUS` and one queued `LIVE`, and a newer snapshot waits until the older one was sent. |
| Transmit | Each peer has a `ring_bytes` (24 KiB, PSRAM when present) ring of whole frames. Only the LAN task writes to sockets, with non-blocking sends, so other phones keep receiving what is queued for them while one phone stalls. While a session is open the task wakes at least every 10 ms, so a queued reply leaves within that. The worker waits in `wait_step_ms` (200 ms) steps while a ring is full and keeps taking samples between steps. A peer that accepts no byte for `slow_peer_ms` (15 s) while frames are queued is closed with `slow-peer`, which bounds that wait. That rule runs in the LAN task, so the worker also gives up a frame after twice `slow_peer_ms` (30 s) with no space wake from the LAN task and logs `LAN ERROR operation=deliver slot=N waited_ms=N`. The request then ends as after any failed send. Requests from other phones run after it, because the worker is serial. Reply bounds a phone uses, matching the app. It waits 15 s for the first frame of a reply, 60 s after OPEN, FLUSH and REBOOT, 20 s after WIFI_SCAN, and 120 s after OTA_END while the device checks the image ([LAN OTA](#lan-ota)). It waits 20 s between two frames of one reply. On a full ring the device holds a frame until 30 s pass with no space wake, and each wake starts that 30 s again, so a phone may time out first and treat the request as failed. These are sync service settings with shared defaults. |
| Token | 32 random bytes generated at first boot and kept in NVS. Obtainable **only** via `GET_TOKEN` over an authenticated BLE link (`ERROR` 13 over LAN). `lan.rotate_token=1` replaces it. The token is a bearer secret for anyone on the LAN: keep it in app-private storage, never log it. |
| Security | The TCP stream is **not encrypted**; the token authenticates the phone, and the handshake sends it in clear, so the token and all traffic are readable by anyone who can observe the network, and an open Wi-Fi network exposes them to anyone in range. There is no forward secrecy. Restrict it to a trusted WPA2/WPA3 LAN, disable `lan.on` when not needed, rotate the token after suspected exposure, and prefer BLE for provisioning/control. Do not use LAN sync for anything you would not print on the device screen. TLS requires certificate/trust provisioning and measured ESP32-S3 memory/jitter impact; it is not implemented here rather than being faked with an unverifiable self-signed endpoint. |

Sequence for a phone that already bonded over BLE:

```mermaid
sequenceDiagram
    participant P as Phone
    participant D as Device
    P->>D: (BLE, once) GET_TOKEN
    D-->>P: TOKEN port, token
    P->>P: mDNS browse _ossync._tcp, match TXT thash to a known Thing
    P->>D: TCP connect :47390, "OSS1" + token
    D-->>P: HELLO proto, payload_max, info JSON
    P->>D: LIST / OPEN / READ / CLOSE exactly as over BLE (len-prefixed)
    D-->>P: frames (len-prefixed), STATUS/LIVE pushes interleaved
```

The phone should prefer LAN when the device is discovered on the current network and a token is held, fall back to BLE otherwise, and treat both as the same device: archive identity is still `(thing, name)`. Three LAN sessions and one BLE session may exist at the same time. Each has **one independent logical open file**: `OPEN` replaces only that session's handle, and `READ`/`CLOSE` cannot use a handle from another peer or connection generation (`ERROR` 5). The sole storage worker processes bounded requests serially, while phones can maintain concurrent syncs. Logical handles retain an immutable path, size and CRC. Each open handle also keeps one read-only descriptor from `OPEN` until `CLOSE`, a replacing `OPEN`, an archive erase, a storage remount or the first request on any link after that peer's connection generation changes. A disconnect alone does not release it, so on an idle device a departed peer's descriptor stays open until the next request. `READ` windows seek within it instead of reopening the file. Four handles at most (one BLE, three LAN), and the card mount reserves a descriptor for each (`firmware/common/src/archive_files.h`). After a remount the next `READ` reopens the path and checks that it still holds the same size and CRC. A proven change answers `ERROR` 5, and an unmounted card or an I/O error answers `READ_END` status 4 and keeps the handle. Queued requests and replies from a disconnected generation are discarded before a slot is reused.

Ownership rules are unchanged: the LAN task never touches the SD card or the display. It parses the envelope, checks the token, and pushes the request body onto the same command queue the BLE and serial paths use; the storage worker answers through the link that asked.

### LAN OTA

`OTA_BEGIN`, `OTA_WRITE`, `OTA_END` and `OTA_CANCEL` (`0x12` to `0x15`) write
a new app image into the inactive OTA slot (#40). They run over an
authenticated LAN session only. Over BLE each answers `ERROR` 13
`detail="lan-only"`, because 1.6 MB over BLE would hold the storage worker
for many minutes. The LAN token is the only authentication. Images are not
signed yet, see [security hardening](security-hardening.md#ota).

The rules, all checked on the device.

- `OTA_BEGIN` declares the image size and its SHA-256. The size must be at
  least 112 bytes and at most the inactive slot, `slot_bytes` in the answer
  (6 MiB on CoreS3, both Waveshare images and the ePaper-3.97, 3.75 MiB on
  the CrowPanel).
- `OTA_WRITE` chunks arrive in order, with no gap and no overlap, and never
  past the declared size. `offset` must equal `next` from the last
  `OTA_STATE`. A chunk is at most `max_chunk` bytes (507), so a request is at
  most 512 bytes.
- The first chunk must hold the first 112 bytes of the image. The device
  checks the image magic `0xE9`, the app description magic `0xABCD5432`, the
  chip id (`0x0009`, ESP32-S3) and the exact project name against the running
  app before any byte reaches flash. The project names are
  `opensensor_cores3`, `opensensor_crowpanel`, `opensensor_epaper397` and
  `opensensor_waveshare`. The Waveshare logger and
  diagnostic images share a name, so a diagnostic image can be pushed to a
  logger. The diagnostic has no LAN, so the board then needs USB to get back.
  The same chunk must pass the version rule below, so an older image is
  refused before its first byte reaches flash.
- `OTA_END` needs every declared byte. ESP-IDF checks the image
  (`esp_ota_end`), then the device reads the slot back and compares its
  SHA-256 with the declared one, then it reads the app description from the
  slot (`esp_ota_get_partition_description`) and applies the version rule
  again, then it sets the boot partition. Only then
  does it answer phase `ready`. Allow 120 s for this answer. The storage
  worker keeps its heartbeat and keeps taking samples through this step. A
  repeated
  `OTA_END` in phase `ready` answers the same `OTA_STATE` again and does
  nothing else, so a phone that lost the answer may simply resend it.
- The device never reboots on its own. A staged image boots on the next
  `REBOOT` (`0x0B`) or power cycle. `OTA_CANCEL` in phase `ready` points the
  boot partition back at the running app.
- The version rule. The device compares the image's app version
  (`esp_app_desc_t::version`, bytes 48 to 79 of the image) with the running
  app's. ESP-IDF fills it from `git describe --always --tags --dirty`, so it
  takes one of these shapes.
  - `v1.2.0` or `v0.0.1-rc.1`, a build of the tag itself. The tag is
    [Semantic Versioning 2.0.0](https://semver.org) with an optional leading
    `v`. Build metadata after `+` is ignored.
  - `v1.2.0-3-gabc1234`, a build 3 commits after the tag. It ranks above the
    tag and by the count between such builds, so `v1.2.0` <
    `v1.2.0-1-gabc1234` < `v1.2.0-3-gdef5678` < `v1.2.1-rc.1` < `v1.2.1`. The
    hash does not count, so two builds the same number of commits after one
    tag rank equal. The suffix needs a count without leading zeros and 4 to
    64 lowercase hex digits, as git writes it. Anything else after `-` stays
    a Semantic Versioning pre-release, so `v1.2.0-3-gxyz1234` ranks below
    `v1.2.0`.
  - Any of these with `-dirty` at the end, a tree with uncommitted changes.
    The mark does not count.
  - A bare commit hash such as `0f9e027`, a build with no tag behind it. It
    does not parse.

  An older image answers `ERROR` 18 `detail="downgrade"`. An equal version is
  allowed, so the same build can be pushed again. When the running version
  parses, an image version that does not parse answers `ERROR` 18
  `detail="version"`. MAJOR, MINOR, PATCH and the commit count must each fit
  32 bits.
- When the running version does not parse (an untagged build, or ESP-IDF's
  fallback `1`), no image can be ordered against it, so the rule is off and
  any image that passes the other checks is staged. The device logs
  `OTA VERSION rule=off reason=running-untagged` after `OTA BEGIN`, and
  `OTA READY` carries `version_rule=off`.
- Once a board runs a build whose version parses (a tag or a build after
  one), the rule is on for good. From then on an untagged image, a bare
  commit hash such as a build from a shallow clone without tags, answers
  `ERROR` 18 `detail="version"`, and an older one answers `downgrade`. LAN
  OTA has no way back. The way back is a USB flash with the gated steps in
  the root `AGENTS.md`.
- Images are not signed, so the version is whatever the image says. The rule
  stops a mistaken downgrade, not a token holder who writes a higher version
  into an older image.
- Any rule the owner breaks aborts the upload, frees the slot and returns to
  `idle`. The phone starts again with `OTA_BEGIN`.
- Nothing here touches NVS, the device settings or the SD archive.

One upload at a time. The LAN session that sent `OTA_BEGIN` owns it. A
request from any other session answers `ERROR` 7 `detail="ota-owner"` and
leaves the upload running. When the owner session closes, or sends no OTA
request for 30 s while receiving, the next OTA request from any session drops
the partial upload first and logs `OTA ABORT reason=session-closed` or
`reason=stalled`. The owner may send
`OTA_BEGIN` again to restart.

A staged image stays with the session that staged it. While that session is
open, `OTA_CANCEL` from any other session answers `ERROR` 7
`detail="ota-owner"` and the image stays staged. Once that session closed, the
next OTA request from any session releases the image, logs
`OTA RELEASE reason=session-closed`, and any session may then cancel it. A
host that pushed with one session and cancels with a new one after it closed
therefore still works. `OTA_CANCEL` with nothing staged or receiving answers
phase `idle` for any session.

`OTA_STATE` (`0x50`) answers every successful request.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | type `0x50` | u8 |
| 1 | `phase` | u8, 0 idle, 1 receiving, 2 ready |
| 2 | `next` | u32, the next offset the device expects |
| 6 | `size` | u32, the declared image size |
| 10 | `slot_bytes` | u32, the size of the inactive slot |
| 14 | `max_chunk` | u16, the largest `OTA_WRITE` data, 507 |

Golden frame `50 01 04030201 0d0c0b0a 00006000 fb01` is phase receiving, next
`0x01020304`, size `0x0A0B0C0D`, a 6 MiB slot and 507 byte chunks.

| Case | Answer |
| --- | --- |
| Over BLE | `ERROR` 13 `detail="lan-only"` |
| Body of the wrong length | `ERROR` 1 `detail="ota"`, aborts |
| `OTA_WRITE`, `OTA_END` while idle | `ERROR` 5 `detail="ota-idle"` |
| Another session while receiving | `ERROR` 7 `detail="ota-owner"` |
| `OTA_CANCEL` from another session while the staging session is open | `ERROR` 7 `detail="ota-owner"` |
| `OTA_BEGIN` or `OTA_WRITE` while ready | `ERROR` 7 `detail="reboot-pending"` |
| Size below 112 or above the slot | `ERROR` 6 `detail="size"` |
| Offset other than `next` | `ERROR` 6 `detail="offset"`, aborts |
| Chunk past the declared size | `ERROR` 6 `detail="overrun"`, aborts |
| `OTA_END` before every byte | `ERROR` 6 `detail="incomplete"`, aborts |
| Bad image or description magic | `ERROR` 18 `detail="header"`, aborts |
| Wrong chip | `ERROR` 18 `detail="chip"`, aborts |
| Wrong project name | `ERROR` 18 `detail="project"`, aborts |
| ESP-IDF image check failed | `ERROR` 18 `detail="verify"`, aborts |
| SHA-256 mismatch | `ERROR` 18 `detail="digest"`, aborts |
| Image version older than the running app, in the first chunk or in the slot at `OTA_END` | `ERROR` 18 `detail="downgrade"`, aborts |
| Image version does not parse while the running version does | `ERROR` 18 `detail="version"`, aborts |
| App description in the slot unreadable at `OTA_END` | `ERROR` 8 `detail="flash"`, aborts |
| No inactive slot | `ERROR` 8 `detail="no-slot"` |
| Flash write or read back failed | `ERROR` 8 `detail="flash"`, aborts |
| Setting the boot partition failed | `ERROR` 8 `detail="boot"`, aborts |

Each phase change logs one line, `OTA BEGIN size= slot= slot_bytes=`,
`OTA READY size= slot= sha256=match reboot=required version_rule=on|off`,
`OTA CANCEL from=`,
`OTA RELEASE reason=session-closed` or
`OTA ERROR op= reason= next= size= active=`. Chunks are not logged. With the
version rule off `OTA BEGIN` is followed by
`OTA VERSION rule=off reason=running-untagged`.

`ERROR` 18 (`IMAGE_REJECTED`) always means this board will not take the
image, so sending the same file again cannot help. Its `detail` is one of
`header`, `chip`, `project`, `verify`, `digest`, `downgrade` or `version`,
as in the table above. The app shows it as a rejected image, not as a link
or storage fault. For `downgrade` it says the image is older than the
running firmware.

After the reboot the logger runs its boot self test. Once the SD card is
ready, the PM2.5 column has held a valid value and BLE has started, it prints
`SELFTEST result=healthy ...` and marks the running app valid in otadata. A
check that has not passed within 180 s prints `result=unhealthy` and the app is
not marked. Rollback is off in the bootloader today, so an unhealthy app still
boots again. `pixi run ble-sync --lan <host> --token-file <file> ota <app.bin>
[--reboot]` does the whole push from a host.

## Ownership on the device

BLE callbacks run on the NimBLE host task and never touch the card or display.
A `control` write copies a request to OSLogger's bounded command queue. The
storage worker executes it, publishes cached snapshots and queues `response`
frames. Only the NimBLE host sends BLE notifications. Samples also cross a
bounded queue, with visible drops when full. Queue depth is a buffer bound,
not a measured storage-stall budget. The storage worker alone accesses files,
and board bus locking preserves display/SD ownership and monotonic sampling.

Only the LAN task writes LAN sync sockets. The upload task (#144) exists
only while upload is on with a complete target or for one `up.test` (#297). It
alone owns the upload TLS socket and never touches a file. It asks the
storage worker for bounded plan, read and ledger steps through the command
queue, see [decision 0006](decisions/0006-upload-to-any-object-storage.md#storage-worker-handoff).

`LIST` runs as a job of bounded steps, at most 32 directory entries each,
so a large card never holds the worker for a whole walk. Between steps the
worker takes samples, commits finished batches and serves requests from other
links and LAN peers. One `LIST` runs at a time. A `LIST` from another link or
LAN peer gets `ERROR` 7 `detail="list"` at once and should be sent again
later. Requests from the link or LAN peer that sent the `LIST`, `ABORT`
included, wait until the `LIST` ends, so replies keep their order and
`ABORTED` follows the `LIST` error. The first such request waits outside the
command queue, so requests from other links behind it still run. A second one
from the same peer waits at the head of the queue and holds requests behind
it until the `LIST` ends. A phone that sends one request per link at a time,
plus at most one `ABORT`, never reaches that case, and an `ABORT` ends the
`LIST` within one step.

A file finalized during the walk may or may not be in that listing, and
`new_files` then stays set. `LIST_END.partials` is approximate, a `.partial`
file finalized during the walk can be counted once too often or too few.
An archive erase or a failed directory read ends the walk with `ERROR` 8. A
storage remount during the walk ends it with `ERROR` 7 `detail="remount"`,
because a remount is transient and the phone should retry. A `LIST` sent while
the card is actually unavailable still gets `ERROR` 8. The device does not
start its periodic remounts during a `LIST`. A full card is measured without
a remount until the `LIST` ends, and a card that failed a write is probed
without a remount, so a `LIST` longer than the 60 s full card recheck still
completes. The skipped remount runs right after the `LIST`. An owner action,
such as `FLUSH` or a config change, still remounts at once and may end the
walk with `ERROR` 7 `detail="remount"`.

When the device needs the storage worker for something more urgent, for
example closing the open file on a critical battery, the walk ends before its
next step or `FILE` with `ERROR` 7 `detail="preempted"`. A close that falls
due between steps ends the `LIST` the same way before the close runs, so the
close's own remount never reaches a live walk. A `LIST` sent while a close is
due gets the same reply at once. Send `LIST` again later. On a critical
battery the device makes up to 8 close attempts with about 91 s of backoff
between them (1, 2, 4, 8, 16, 30 and 30 s), and each due retry can preempt a `LIST` again. A phone that counts
each one against its retry budget may give up with link busy before the
close succeeds. That is accepted, since the board is about to brown out. No
frame or opcode changed.
The serial `parquet list` command answers
`PARQUET ERROR operation=list reason=busy-list` while a radio `LIST` runs,
because the card has directory handles for one walk only. `parquet get` reads
one file and still runs.

On LAN the worker never blocks on a socket. It queues frames on the peer's ring and, while the ring is full, waits in short steps during which it moves queued samples into the RAM batch when that needs no card write.

On BLE the worker also never waits on the radio. It queues `response` frames against notify credits, and the NimBLE host task sends them in order. A frame the host refuses for lack of buffers is offered again, never skipped. A stalled host closes the link with `slow-peer` after 15 s, which ends the transfer. See [link parameters and notify flow](#link-parameters-and-notify-flow).

## Phone sync algorithm

```mermaid
sequenceDiagram
    participant P as Phone
    participant D as Board logger
    P->>D: scan service UUID, connect, request MTU 517, bond using owner passkey
    P->>D: read info
    P->>D: LIST
    D-->>P: FILE × n, LIST_END
    loop each FILE not already in local archive (thing, name, bytes)
        P->>D: OPEN name
        D-->>P: OPENED handle,size,crc32
        loop offset < size
            P->>D: READ handle, offset, max_read
            D-->>P: CHUNK × n, READ_END next_offset
        end
        P->>P: verify size, CRC-32, PAR1 magic (or { and } for a .json sidecar), write under original Hive path, record SHA-256
        P->>D: CLOSE handle
    end
```

Local archive identity is `(thing, relative name)`; the file is immutable so `bytes` and `crc32` act as a consistency check, and a mismatch is an error to surface, not a version to merge. Store each file at `<archive root>/<thing uuid from info>/<relative name verbatim>`. Thing files therefore land at `…/<uuid>/thing=<uuid>/year=…`. The repetition is intentional, two devices must never collide. `data_1300` of one day and `data_1300` of the next are two files, so always key by the full name. Below the Thing directory the tree is a drop-in mirror of the SD card and of `tools/export_parquet.py` output.

## Concurrent collection validation

The three-client pool and independent BLE/LAN archive handles preserve protocol
version 3 framing. Host fixtures establish session isolation,
stale-request rejection, independent offsets and unchanged immutable bytes.
They do not establish concurrent throughput, radio coexistence, SD timing or
phone background behavior. Qualification requires several Android/iOS phones
syncing the same sensor while another phone syncs several sensors, with sampling
deadlines and archive CRC checks observed on each affected board image.

## Hardware measurement scope

The advertisement wake result remains one CoreS3 event on a OnePlus 7 Pro
(2026-09-18); its latency distribution and `no_utc` wake are not established.
Radio throughput, energy, coexistence/drop behavior, heap headroom and bonded
reconnect behavior are image/board-specific. The shared formatter and protocol
fixtures do not measure any of these. Consult each board's bench record for
completed short checks and outstanding endurance, power-cut and phone-background
work; do not transfer CoreS3 measurements to Waveshare by sharing code.
