# Shared uploader (#81)

Decision record [0006](../../../docs/shared/decisions/0006-upload-to-any-object-storage.md)
and [Upload target](../../../docs/shared/ble-sync-protocol.md#upload-target)
are the contract. This component holds the pure layer of it, the engine,
the planner, the transport and the upload task. The logger glue is
`firmware/common/logger/src/os_logger_upload.*`. The config keys, NVS and
the CA files land in a later #144 PR, see the end of this file.

## Rules

- Off by default through `CONFIG_OS_UPLOAD_ENABLE`, and no board turns it
  on yet. Each board logger component REQUIREs `upload`, so every file
  compiles in CI. With it off the logger glue calls none of the engine, so
  the image links none of it and boots with `UPLOAD task=off
  reason=disabled`. With it on, the task starts and stays in state `off`
  until a `TargetSource` reports `up.on`. The logger passes `NoTarget`
  until the config PR replaces it.
- Never put a real or realistic `sck_` key, PSK, PIN, token, access key,
  secret or SAS in code, tests, logs or docs. Use `<sck key>` style
  placeholders, the public AWS example keys and a SAS with an `EXAMPLEsig`
  signature. The API key is only ever sent in the STS POST body, never in a
  URL, header or log line. A SAS is only ever the PUT query.
- Pure modules (`sigv4`, `sts`, `policy`, `target`, `request`, `ledger`,
  `extent`, `status`, `engine`, `planner`, `text`, `http`) have no IO, heap,
  clocks or board names. `os_upload_device.*` (a PSA SHA-256 and an
  esp_http_client transport with the cert bundle) and `os_upload_task.*`
  are the only ESP-IDF code.

## Targets (`os_upload_target.*`)

- One target per device. Kinds `S3` (flavours Aws, Gcs, Generic) with a
  static key id and secret and never a stored session token, `SourceCoop`
  (an `sck_` key traded at its STS) and `AzureSas` (a container SAS, never
  Azure Shared Key).
- `Target` maps the `up.` keys one to one. `endpoint` is `up.endpoint`,
  `region` is `up.s3.region`, `bucket` is `up.s3.bucket`, `up.sc.account`
  or `up.az.container`, `product` is `up.sc.product`, `account` is
  `up.az.account`, `prefix` is `up.prefix`. A key the kind does not use
  must be empty.
- Only Generic takes `up.endpoint` (at most 128 bytes, `kMaxEndpoint`, the
  grammar of its row) and `up.s3.http_lan`. Every other host is fixed and
  written by `connect_host`. Aws is `[bucket.]s3.<region>.amazonaws.com`
  (region default `us-east-1`), Gcs is `storage.googleapis.com` and always
  path style, SourceCoop is `data.source.coop` and Azure is
  `<account>.blob.core.windows.net`. An endpoint on a fixed kind is
  `FixedEndpoint`, so a key or SAS can never go to another host.
- `validate_target` runs before every PUT and holds the contract limits.
  Region 1 to 32 of `[a-z0-9-]`. Bucket 3 to 63 per the profile rule.
  source.coop account 3 to 40 of `[a-z0-9-]` without `--`, product 1 to 64.
  Azure account 3 to 24 of `[a-z0-9]`, container 3 to 63 without `--`.
  Prefix 0 to 128 per the canonical SEGMENT rule, so no `.` or `..`
  segment while `a..b` is a plain name. Virtual host style is refused for
  Gcs, a dotted bucket and an IPv4 host.
- Plain http only for a Generic endpoint that is an RFC 1918 IPv4 literal
  with `allow_http_lan`, and `http_allowed` checks it again in the
  transport.
- `key_root` is the product then `/` then the prefix for source.coop, else
  the prefix. `kMaxKeyRoot` (193), `kMaxObjectKey` (706) and
  `kMaxGlobLocation` (362) are sized from the contract worst case with
  `static_assert`s. The STAC Collection builder's `kMaxPrefixBytes` must
  stay at least `kMaxGlobLocation`, `tools/test_upload.py` checks it.
- `glob_location`, `storage_scheme_type` and `storage_platform` match
  stac-opensensor `targetOf` at dbcc4a41, unchanged since 7af9be2. The glob is `s3://<bucket>`,
  `gs://<bucket>`, `s3://<account>/<product>` for source.coop or
  `az://<container>`, then the prefix and tree folder.
- `validate_sas` holds the SAS rules. 1 to 512 bytes of
  `[A-Za-z0-9%&=._~+/:-]`, `name=value` pairs with unique names, `sv` and
  `sig` present, `sr=c`, `sp` one of `w`, `aw`, `cw`, `acw`, `se` in one of
  the three date forms and later than the device clock when known, `si`
  when `sp` or `se` is absent, `spr` exactly `https`, and never `ss`, `srt`
  or `skoid`. The 256 byte line split with `.add` is config layer (#144).

## Requests (`os_upload_request.*`)

- One PUT per kind. S3 kinds sign SigV4 over the full body SHA-256, with
  the Host value esp_http_client sends (with `:port` for any port but 80
  and 443). The key id is 3 to 128 bytes of `0x21` to `0x7E` except `/`
  and `,` (`key_id_ok`, as `up.s3.key_id` says). It goes only in the
  Credential, never the string to sign, and either byte would make the
  Authorization unparseable.
- Only SourceCoop sends and signs `x-amz-security-token`, from the STS
  credentials in RAM. A token on an s3 target, or SourceCoop without one,
  is `BadToken`. Never add `x-amz-checksum-*`, aws-chunked bodies or
  `UNSIGNED-PAYLOAD`.
- Create only is `If-None-Match: *`, or `x-goog-if-generation-match: 0` on
  Gcs, for Parquet and Items only. The Collection, README.md and AGENTS.md
  overwrite. Auto sends nothing to Backblaze B2, which refused the header.
- Azure is Put Blob with `x-ms-blob-type: BlockBlob`, `x-ms-version` pinned
  in `kAzureVersion`, the SAS as the query and 201, 409 BlobAlreadyExists
  and 412 as the replies that book the object. It sends no `Content-MD5` or
  `x-ms-content-crc64`, which would cost a second read of the file.

## Policy, keys and ledger

- Policy rules are load bearing, each one has a host test and a mutation
  proof. Finalized dated files only, oldest first, one per step. A sidecar
  `.json` only beside a finalized dated stem and after its Parquet is in the
  ledger, the Thing Collection only for the caller's own Thing and last
  (`admit_object`, `plan_next`). No upload until UTC comes from Host or
  Network, never from the RTC or a Wi-Fi link alone. Back off on transient
  errors, throttling codes and a skewed clock. Stop on 401, 403, an STS
  `InvalidIdentityToken` and rejected requests until the key generation
  changes. Only source.coop credentials renew on ExpiredToken, an s3
  ExpiredToken or an expired SAS waits for the phone.
- STS `Expiration` takes RFC 3339 with `Z` or a `+HH:MM` or `-HH:MM`
  offset and 0 to 9 fraction digits, the chrono `to_rfc3339` form the
  source.coop proxy writes.
- The ledger is append only. Never rewrite, truncate or delete it, and never
  delete, rename or relabel an archive file because of an upload. The
  object key is the key root and `/` (none when it is empty), then the dev
  folder or prod prefix, then the SD relative name verbatim, built only by
  `object_key()` and checked again by `key_within_target()` before signing.
  A dev target never writes outside `<key root>/dev/opensensor-space-firmware/<board>/`.
- The dev prefix lives in one constant, `kDevPrefix` in `os_upload_policy.h`.
- `PolicyState` is RAM only. A reboot clears a stop, so a revoked key gets
  one STS attempt per boot.

## Transport (`os_upload_device.*`)

- Host, path and query go to esp_http_client apart, never a URL. Its URL
  setter logs the whole URL, the SAS with it, when it fails to parse one. A
  build with debug logs compiled in would also print every request line and
  header, so the transport keeps the `HTTP_CLIENT` tag at INFO there.
  `tools/test_upload.py` checks both.
- The transport scratch is static. `ScratchLease` allows one request at a
  time and wipes host, path, query, header and body buffers on every exit.
  The STS body holds the key, so never read or log the scratch outside a
  lease.
- The transport refuses a header that fails `text::header_safe()` (a token
  name and a printable ASCII value, never CR, LF or another control byte)
  before `esp_http_client_set_header`, so no value can split the request.
- esp_http_client copies header values, the session token and the
  Authorization header among them, to its own heap and frees them without
  zeroing. That is outside our code, so never claim full zeroing on device.
- Never follow a redirect and never skip TLS verification.

## Host gate

`pixi run upload-test` with ASan and UBSan. The SigV4 vectors come from
aws-c-auth under Apache-2.0, keep their attribution in the test and in
THIRD_PARTY_NOTICES.md section 6. FakeCloud pins the full source.coop PUT
signature and the static key tests pin AWS virtual host, MinIO on a LAN
port and GCS, all computed by a separate Python SigV4 that reproduces the
first ones. `tools/test_upload.py` also breaks each guard in `MUTATIONS`
(http refusal, fixed hosts, a token on s3, create only per kind, the SAS
rules, the contract limits and others) and requires the tests to fail.

## Engine (`os_upload_engine.*`)

- One `step()` puts at most one object. It reads the target through
  `TargetSource` and every file byte, the ledger and the rendered documents
  through `StoragePort`, and sends through one `Transport`. A host fake of
  each drives the whole flow for every kind in `tools/test_upload.cpp`.
- The gate order is fixed and tested. `off`, then `no_target` or a
  `config` stop, then `wait_network`, `wait_clock` (Host or Network UTC
  only), `wait_storage`, then a stop or backoff, then work. Stop and backoff
  classes are exactly the page 11 table, `stops()` in `os_upload_status.h`.
  Backoff starts at 30 s and doubles to 1 h. A stop clears only on a new
  `generation()` or `up.retry`.
- Per file, the Parquet is put and recorded before its sidecar is planned.
  A sidecar record carries the File Item extent, and the worker folds it into
  the NVS extent summary `osup/ext` before it appends the ledger line. A failed
  fold, or a record that cannot be read, leaves the line unwritten, so the
  file is put again (a 412) and folded again. README.md, AGENTS.md and then the Thing
  Collection that links them go last in a batch, once something new was
  recorded, and are never recorded. A 412 or Azure 409 `BlobAlreadyExists` is recorded as
  uploaded, so a power cut between a put and its record never puts twice.
- The engine copies the target into its own `StoredTarget` when the
  generation changes and wipes secrets on change, forget and destruction.
  The ETag is copied into engine memory before the response buffer is
  reused. Status and step results never hold a secret.
- Keys are built with `Tree::Root` on the device, the owner prefix layout of
  decision 0006. `Tree::Dev` stays for the bench.

## Planner (`os_upload_planner.*`)

- Runs on the storage worker, one plan job per call. It walks the own
  Thing's `thing=<id>/year=/month=/day=` folders one UTC day at a time on
  the card and the flash fallback root as one archive, and plans a name
  found on both from the card, the origin. Another Thing's folder is never
  walked.
- The first walk after a reset (boot, card mount) is a census that fills
  page 11 `queued`, then the upload walk starts at the oldest pending day.
  `changed()` lowers the cursor when a file is finalized or copied back.
- A day holds at most `kMaxDayFiles` files and `kDayNameBytes` of names, and
  its ledger file at most `kDayLedgerBytes`, one `kLedgerLineMax` line per
  admitted file (about 316 KiB of the planner's PSRAM block), so a 600 s
  rotation day with every extent always reads. A larger day is `io`, never a
  partial plan.

## Upload task (`os_upload_task.*`)

- `start_task` creates `os-upload` with the `kTaskStackBytes` constant, so
  `tools/stack_budget.py` reads it at the call and checks the `os-upload`
  entry of `tools/stack_budget.json`. Priority and core come from
  `CONFIG_OS_UPLOAD_TASK_PRIO` (below the storage worker) and
  `CONFIG_OS_UPLOAD_TASK_CORE`. The engine, transport and hash live in one
  PSRAM block.
- The task owns the TLS socket and never opens a file. The logger glue turns
  each `StoragePort` call into a job in a single slot that the storage
  worker runs in its idle step, never during a LIST or a copy back, and the
  task waits for it with a 10 s timeout. A job still pending at the timeout
  is withdrawn and answers `io`.
- `task_status()` is the page 11 getter, a copy under a spinlock.
  `task_retry()` and `task_test()` are `up.retry` and `up.test`.
- The storage worker renders the Thing Collection with
  `stac::write_collection` in `logger/src/os_logger_upload_render.cpp`.
  `storage_fields()` gives the `storage:schemes` entry, the NVS extent
  `osup/ext` stands in as one `FileSummary`, and the providers are the owner
  settings plus the data host. README.md and AGENTS.md are rendered from the
  Collection bytes with `stac::render_markdown`. The buffers are one PSRAM
  block of about 89 KiB, allocated at the first render and kept. A render
  without that block or without a readable `osup/ext` is `Unavailable`, the
  engine backs off and the batch stays due.
- Log lines start `UPLOAD`, are written only when the state, class or HTTP
  status changes, and hold only states, classes and counts.

## Left for #144 (config PR)

- The `up.` keys of `SET_CONFIG` with a draft and `up.commit`, the request
  shapes, the `.add` line split, pages 8 to 12 (the s3 object always carries
  every key in aws order, with gcs style `path` and `http_lan` 0), the
  `*_set` flags and `ERROR` 12 with the key as detail, an empty `key_id`,
  `secret` or `sc.key` among them. Page 11 reads `task_status()`.
- Config in NVS namespace `osup`, two slot keys per secret and the `cfg`
  record as the commit point, behind a `TargetSource` that replaces
  `NoTarget` in `os_logger_upload.cpp`. The owner CA (`up.ca`) in two slot
  files under `/flash/osup/` through the storage worker, never in NVS, and a
  transport that then trusts only it. Secrets arrive only over
  authenticated BLE and never read back.
- Turning `CONFIG_OS_UPLOAD_ENABLE` on per board, with the stack budget
  measured from CI and the flash, RAM and PSRAM figures on each board.
- A ledger on the flash volume, so a Thing with no card can upload. Today
  the state is `wait_storage` until a card is mounted, and flash files
  upload after their copy back.
