# Shared uploader (#81)

- Software only. Off by default through `CONFIG_OS_UPLOAD_ENABLE`. No task,
  no provisioning and no call to source.coop happens from this component
  until #144 wires a `Session` into the storage worker. Each board logger
  component REQUIREs `upload`, so it compiles but never runs.
- Never put a real or realistic `sck_` key, PSK, PIN or token in code,
  tests, logs or docs. Use `<sck key>` style placeholders and the public AWS
  example keys. The API key is only ever sent in the STS POST body, never in
  a URL, header or log line.
- Pure modules (`sigv4`, `sts`, `policy`, `ledger`, `session`, `text`) have no IO,
  heap, clocks or board names. `os_upload_device.*` is the only ESP-IDF
  code, a PSA SHA-256 and an esp_http_client transport with the cert bundle.
- Policy rules are load bearing, each one has a host test and a mutation
  proof. Finalized dated files only, oldest first, one per step. A sidecar
  `.json` only beside a finalized dated stem and after its Parquet is in the
  ledger, the Thing Collection only for the caller's own Thing and last
  (`admit_object`, `plan_next`, #144). No upload
  until UTC comes from Host or Network, never from the RTC or a Wi-Fi link
  alone. Back off on transient errors. Stop on 401, 403 and rejected
  requests until the key generation changes. A dev target never writes
  outside `<product>/dev/opensensor-space-firmware/<board>/`.
- The ledger is append only. Never rewrite, truncate or delete it, and never
  delete, rename or relabel an archive file because of an upload. The
  object key is `<product>/` plus the prefix plus the SD relative name
  verbatim, built only by `object_key()` and checked again by
  `key_within_target()` before signing.
- The dev prefix lives in one constant, `kDevPrefix` in `os_upload_policy.h`.
- Host gate is `pixi run upload-test` with ASan and UBSan. The SigV4 vectors
  come from aws-c-auth under Apache-2.0, keep their attribution in the test
  and in THIRD_PARTY_NOTICES.md section 6. FakeCloud pins the full PUT
  signature, computed by a separate Python SigV4.
- The transport scratch is static. `ScratchLease` allows one request at a
  time and wipes every buffer on every exit. The STS body holds the key, so
  never read or log the scratch outside a lease.
- The transport refuses a header that fails `text::header_safe()` (a token
  name and a printable ASCII value, never CR, LF or another control byte)
  before `esp_http_client_set_header`, so no value can split the request.
- esp_http_client copies header values, the session token and the
  Authorization header among them, to its own heap and frees them without
  zeroing. That is outside our code, so never claim full zeroing on device.
- `PolicyState` is RAM only. A reboot clears a stop, so a revoked key gets
  one STS attempt per boot.

## Planned for the #144 implementation PRs

Decision record [0006](../../../docs/shared/decisions/0006-upload-to-any-object-storage.md)
and [Upload target](../../../docs/shared/ble-sync-protocol.md#upload-target)
fix the contract. None of this is built yet.

- Target kinds. `s3` signs SigV4 with a static key id and a secret, no
  stored session token, flavour `aws`, `gcs` or `generic`. It covers AWS,
  R2, B2, Wasabi, Spaces, Hetzner, MinIO, Ceph RGW, Garage, SeaweedFS, RustFS
  and GCS through HMAC keys. `sourcecoop` trades an `sck_` key for STS
  credentials, the flow this component has today. `azure_sas` sends Put Blob
  with a container SAS. Never add Azure Shared Key. One target per device.
- Config lives in NVS namespace `osup`, two slot keys per secret and the
  `cfg` record as the commit point. The CA lives in two slot files under
  `/flash/osup/` through the storage worker, never in NVS (NVS budget in the
  protocol). It is set through the `up.` keys of
  `SET_CONFIG` with a draft and `up.commit`. Secrets arrive only over
  authenticated BLE and never read back, the pages show `*_set` flags.
- The target fields, the `partition:glob` and `storage:schemes` follow the
  stac-opensensor profile at `7af9be2e` (`targetOf` in `canonical.mjs`). The
  host is fixed for `aws`, `gcs`, `sourcecoop` and `azure_sas`, and
  `up.endpoint` is for `generic` only. A mirror without `up.source_url`
  publishes no Collection.
- An upload task with explicit stack, priority and core
  (`CONFIG_OS_UPLOAD_TASK_STACK`, `_PRIO`, `_CORE`) owns the TLS socket and
  esp_http_client. It never opens a file. It posts plan, read (at most 4096
  bytes into a static buffer) and ledger jobs to the storage worker queue and
  waits on each reply with a timeout. The worker renders the Collection,
  README.md and AGENTS.md into a bounded PSRAM buffer.
- Fixes to land with it. The STS `Expiration` parser takes `Z`, `+HH:MM` or
  `-HH:MM` with 0 to 9 fraction digits. Content-Type and create only follow
  the object kind and the target (`If-None-Match: *`,
  `x-goog-if-generation-match: 0` for GCS, or none). `x-amz-security-token`
  only when a token exists. http (private IPv4 literal behind
  `up.s3.http_lan` only) and virtual host style. The `partition:glob` scheme
  follows the target. The owner prefix replaces the dev and prod `Target`.
- Always sign the full SHA-256 payload hash. Never send `x-amz-checksum-*`,
  aws-chunked bodies or `UNSIGNED-PAYLOAD`. Never follow a redirect. Never
  skip TLS verification. Trust the cert bundle, or only the owner CA from
  `up.ca`.
- Log lines start `UPLOAD` and never hold a secret, a SAS or a signed URL.
