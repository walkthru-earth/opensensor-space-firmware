# Shared uploader (#81)

Decision record [0006](../../../docs/shared/decisions/0006-upload-to-any-object-storage.md)
and [Upload target](../../../docs/shared/ble-sync-protocol.md#upload-target)
are the contract. This component holds the pure layer of it, the engine,
the planner, the `up.` config, the transport and the upload task. The logger
glue is `firmware/common/logger/src/os_logger_upload.*` and
`os_logger_upload_config.*`.

## Rules

- `CONFIG_OS_UPLOAD_ENABLE` is on for every board (owner decision
  2026-12-17). No task runs and the state is `off` until the owner commits a
  target and sets `up.on=1` (#297). A build with it off links none of
  the engine, answers page 8 with `ERROR` 1 `detail="page"` and boots with
  `UPLOAD task=off reason=disabled`. `NoTarget` stays the fallback when the
  config block cannot be allocated.
- Never put a real or realistic `sck_` key, PSK, PIN, token, access key,
  secret or SAS in code, tests, logs or docs. Use `<sck key>` style
  placeholders, the public AWS example keys and a SAS with an `EXAMPLEsig`
  signature. The API key is only ever sent in the STS POST body, never in a
  URL, header or log line. A SAS is only ever the PUT query.
- Pure modules (`sigv4`, `sts`, `policy`, `target`, `request`, `ledger`,
  `sent`, `extent`, `status`, `engine`, `planner`, `config`, `lifecycle`, `text`, `http`) have no IO, heap,
  clocks or board names. `os_upload_device.*` (a PSA SHA-256 and an
  esp_http_client transport with the cert bundle) and `os_upload_task.*`
  are the only ESP-IDF code.
- Only `data_HHMM[_NN]` names upload (record
  [0007](../../../docs/shared/decisions/0007-predictable-names-and-day-index.md)),
  by day, slot and number, and never one whose slot is in use (`slot_in_use`).
  A file of a later slot goes at once, its clock was ahead when it was written.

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
- Only Generic takes `up.public_endpoint` (at most 96 bytes, #336), the address
  people read at. `public_endpoint_ok` is stricter than `parse_endpoint`, https
  only, no IP, two labels or more, never 443. No request goes there, so never
  put it in `connect_host`. A target that `reads_at_source_coop`, by it or by the
  endpoint, must have a prefix, whose first segment is the product.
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
  stac-opensensor `targetOf` at 770f0886. The glob is `s3://<bucket>`,
  `gs://<bucket>`, `s3://<account>/<product>` for source.coop or
  `az://<container>`, then the prefix and tree folder. A public endpoint is the
  platform as stored, never with `{bucket}.`, and `https://data.source.coop`
  gives the region and title of source.coop. The golden targets of the spec are
  in `tools/stac_opensensor/fixtures/upload-targets.json`.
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
- `Content-MD5` goes on every PUT of a target that `sends_content_md5` names,
  the Collection and the probes too, and S3 kinds sign it. AWS wants it for a
  bucket with a default Object Lock retention. The first pass of
  `Engine::put_once` hashes it beside the SHA-256 and the CRC-32, so it costs no
  second read. `os_md5.h` calls the ROM on the device. Not sent to source.coop,
  whose request is the one the bench proved, and not to `backblazeb2.com`, whose
  S3 docs name neither the header nor a digest error. Add a host to that rule
  only with a source, never by a board name.
- Create only is `If-None-Match: *`, or `x-goog-if-generation-match: 0` on
  Gcs, for Parquet and Items only. The Collection, README.md and AGENTS.md
  overwrite. Auto sends nothing to Backblaze B2, which refused the header.
- Azure is Put Blob with `x-ms-blob-type: BlockBlob`, `x-ms-version` pinned
  in `kAzureVersion`, the SAS as the query and 201, 409 BlobAlreadyExists
  and 412 as the replies that the store has the name. Nothing is signed there, so
  `Content-MD5` is its end to end check.
- `cache_control_for` puts `no-cache` on the Collection, README.md and AGENTS.md.
  A Parquet and an Item get `max-age=31536000, immutable`, only when the create
  only header goes out with them, because without it a name can be written
  again. Never `public`, a bucket can be private. source.coop and Backblaze
  B2 never get it, their requests stay as they were, and probes never do. Azure takes it as `x-ms-blob-cache-control`.
  S3 kinds sign it.
- `digest_mismatch` (`BadDigest`, Azure `Md5Mismatch`,
  `XAmzContentSHA256Mismatch`) is `io` and backs off, the next try reads the
  file again. `InvalidDigest` and Azure `InvalidMd5` are `rejected` and stop. None
  is ever recorded, and the test never blames the create only header for one.
- Only the class `Rejected` of a create probe can make `create_only`
  `rejected`. A wrong region, an ended key and a busy store can be a 400 too, and
  `status_.http` can be from an older request (#336). For the same reason only an
  answer of the store (`PutResult::answered`) makes `overwrite` `denied`.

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
- The transport scratch is a member of `HttpsTransport`, about 6 KiB in the
  PSRAM block of the upload task (#297). TLS, plain sockets and
  esp_http_client copy from it, and no hash reads it, see
  `os_upload_scratch.h`. Never make it static or put a transport on a stack,
  both are internal RAM. `ScratchLease` allows one request at a time and wipes host, path, query, header and body buffers on every exit.
  The STS body holds the key, so never read or log the scratch outside a
  lease.
- The STS request body is `Engine::sts_body_`, in the same PSRAM block, and is
  wiped right after the request. `step()` calls `run_collection()` only after
  `run()` returned, so the frame of `run()` is not under the TLS handshake. Both
  keep the `os-upload` stack low (#145), do not move either back.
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
The gate has three tasks for it, `upload-test`, `upload-mutations-test` and
`upload-mutations-b-test`, with a third of the mutations each. Run all three.
The logger glue is not built on the host, so `check_glue` reads its guards
from the source and `GLUE_MUTATIONS` breaks each one and requires
`check_glue` to fail.
`Hosted` runs a hosted Thing (#336) in a shared source.coop product with a prefix
(`kSharedTarget`) and in a product of its own without one (`kHostedTarget`). It
covers the keys, the glob, the commit, a whole batch, a key that ends, a file sent
twice and the probes. `kGatewayTarget` pins what an S3 gateway in front of a
shared product would get. No such gateway exists.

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
  `generation()`, a new `reloads()` or `up.retry`.
- Per file, the Parquet is put and recorded before its sidecar is planned.
  A sidecar record carries the File Item extent, and the worker folds it into
  the NVS extent summary `osup/ext` before it appends the ledger line. A failed
  fold, or a record that cannot be read, leaves the line unwritten, so the
  file is put again (a 412) and folded again. README.md, AGENTS.md and then the Thing
  Collection that links them go last in a batch, once something new was
  recorded, and are never recorded. A 412 or Azure 409 `BlobAlreadyExists` is `Exists`, so
  uploaded, only when `SentPut` matches its name, size, CRC-32 and ledger id.
  Any other one is `Taken`. That goes to the ledger with the etag `taken`, sets
  `last_err`, never counts in `done` and never backs off. Nobody compares the
  bytes, so never write that they differ.
- The Item of a taken Parquet is never put. The planner offers it as `read_only`,
  `record_unsent()` reads its extent from the card and records it with the etag
  `unsent`, so the summary never shrinks because of a 412 (record 0007). A taken
  Item keeps its extent on its own line. One without, from an image before
  2026-12-28, is offered as `read_only` once more. A `read_only` Item is not in
  `queued`, `taken` or `done`, does not wait for its slot and makes the Collection
  due. Never skip one that cannot be read, the Collection waits for it.
- `file_refused()` in `os_upload_policy.h` is the only answer the upload steps over
  (#340), exactly HTTP 400 with `ObjectNotAccepted` for a Parquet or an Item. It
  goes to the ledger with the etag `refused` and no extent, sets `last_err`,
  counts in page 11 `refused` and never backs off. Never widen it, or a refused
  key or a wrong setting is hidden and every file is marked as refused.
  A PUT whose bytes were not the hashed ones is `io` and not a refusal.
- The Item of a refused Parquet is `read_only` and `refused`. It gets a line with
  the etag `unsent`, the CRC 0 and no extent, and is never read, so an Item with a
  read error holds nothing up. v0.1.0 does not send it either. The ledger
  words must stay valid etags for v0.1.0, which reads each of them as sent.
- `file_too_early()` in `os_upload_policy.h` is the only answer that makes files
  wait without an error, exactly HTTP 429 with one `ObjectTooEarly` and one good
  `NotBefore`, for a Parquet or an Item. Never widen it, or a busy
  store makes files wait for hours. Everything else with a 429 backs off.
- The wait is `wait_from_`, the `FileTime::order()` of the file that heard it, until
  `files_until_ms_`. One bound is enough, since only older files are offered
  while it holds, so a new answer replaces it. It is monotonic and in RAM only.
  A new generation, `reloads()` and `up.retry` clear it, `park()` does not. Never
  write it to the ledger or NVS, one request hears it again.
- README.md, AGENTS.md and the Collection are one try with a backoff of their own,
  `collection_policy_`. It ends after all three, never after the first, or a
  store that answers only the Collection with an error is asked every 30 s for
  ever, as up to v0.2.0. Never count it in `policy_`, that one holds the data
  files up. A stop always goes to `policy_`.
- The board never offers a refused file to the same ledger again by itself. Only
  `up.retry` does, once per file (`offer_refused` in `Planner::plan()`). A second
  refusal adds no line, so the day ledger does not grow with each request. When the
  store takes the file, a second line follows the `refused` one and wins, and the
  Item that was `unsent` is planned again. The remembered PUT may go before its
  turn. When it is refused there, `offered_` must not move, or the refused files
  before it get no offer. It is offered once more in its turn and counts then.
- `SentPut` (`os_upload_sent.*`) is the one PUT whose object may be in the store
  without a ledger line. It is set after the whole body was sent
  (`TransportFailure::body_sent`) and no answer came, after a 5xx that is not
  throttling, or when the ledger write failed. Never set it for a failure
  before the end of the body or for a 3xx or 4xx, that would hide a lost file
  as `exists`. NVS `osup/put` keeps it over a restart, in 24 bytes, because a
  larger entry costs more of the little NVS a CoreS3 has free. It is cleared when the
  ledger line of its name is written and when the ledger id changes. There is
  one place only, so `Planner::plan()` offers that name (`first`) before every
  older file once the census is over. Never let another PUT go before it, and never
  remember a file that has its ledger line, or the first file reads as `taken` and its
  Item is never sent.
- The engine copies the target into its own `StoredTarget` when
  `generation()` or `reloads()` changes and wipes secrets on change, forget
  and destruction. `reloads()` moves each time the config side checks the
  stored target again, so the same commit sent after a slot failed one read
  reaches the engine with no new gen and no reboot (#284 review).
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
  page 11 `queued`, `taken` and `refused`, then the upload walk starts at the oldest pending day.
  `changed()` lowers the cursor when a file is finalized or copied back.
- Files that wait for the store (`wait_from`) are held like those of the slot in use
  and stay in `queued`. When only the store holds files, `plan()` opens no folder
  until `changed()` or another `wait_from`. Two days of files would else be listed
  once a minute, for up to two days.
- The planner also keeps the name of the latest uploaded Item, from the census and
  from each record with an extent. `latest_mobility()` reads the Item for each
  document, so the Collection never says what the setting is now while its latest
  file says something else. It needs no NVS key.
- A day holds at most `kMaxDayFiles` files and `kDayNameBytes` of names, and
  its ledger file at most `kDayLedgerBytes`, one `kLedgerLineMax` line per
  admitted file (about 316 KiB of the planner's PSRAM block), so a 900 s
  rotation day with many restarts and every extent always reads. A refused file
  that went up later has two lines, its Item two or three, and the last one wins.
  They fit too, as real names are far shorter than the limit in `kLedgerLineMax`. A larger day is `io`, never a
  partial plan.

## Upload task (`os_upload_task.*`)

- The task runs only while `up.on` is 1 with a complete target, or for one
  `up.test` (#297). `os_upload_lifecycle.*` holds every rule and is a host
  test, `os_upload_task.cpp` only locks it and calls FreeRTOS. The storage
  worker calls `service_task()` on every pass and is the only one that
  creates and deletes the task. It also hands over the settings, `up.test`,
  `up.retry` and each wake, so no other task ever holds the handle.
- The task ends only between two steps, never inside a PUT, a ledger record or
  a worker job. It then suspends itself and the worker deletes it, which frees
  the stack at once. Never call `vTaskDelete(nullptr)` here, the idle task
  would free the stack later and a restart could miss it.
- A start needs `kStartFreeBytes` (18,432) of free DMA memory, and a free
  block of `kStartBlockBytes` (4,096) must stay once the stack is taken. The
  reasons stand beside the constants in `os_upload_lifecycle.h`. `create()`
  makes the task, reads the heap with the stack taken, then either notifies
  the task to go or deletes it. The task touches nothing before that. Too
  little memory shows as `backoff` with `io` on page 11, a pending test fails
  with `io`, and the worker tries again after 30 s, doubling to 1 h. Sampling
  never waits for it.
- A test or a start that failed for memory is known to the lifecycle alone.
  `publish()` lays its `test` and `last_err` over the engine status until the
  engine has a newer one.
- A forget or a commit that ends the task clears `err` and `code` in
  `Lifecycle::turn()`, because the engine takes no more step to do it.
- The PSRAM block with the engine is allocated at the first start and kept. It
  holds the counters since boot, the probe number and a stop, which page 11
  promises across an off and on. `Engine::park()` wipes the stored target, the
  STS session and the request buffers when the task ends.
- While no task runs, page 11 takes `state` from the lifecycle and
  `collection` from `conf::Config::collection_state()`, the same rule the
  engine uses.
- `create()` makes `os-upload` with the `kTaskStackBytes` constant, so
  `tools/stack_budget.py` reads it at the call and checks the `os-upload`
  entry of `tools/stack_budget.json`. Priority and core come from
  `CONFIG_OS_UPLOAD_TASK_PRIO` (below the storage worker) and
  `CONFIG_OS_UPLOAD_TASK_CORE`. The engine, transport and hash live in one
  PSRAM block.
- The task owns the TLS socket and never opens a file. The logger glue turns
  each `StoragePort` call into a job in a single slot that the storage
  worker runs in its idle step, never during a LIST or a copy back. The two
  `osup/put` jobs do not wait for a card. The
  task waits for it with a 10 s timeout. A job still pending at the timeout
  is withdrawn and answers `io`.
- `task_status()` is the page 11 getter, a copy under a spinlock, any task.
  `task_retry()` and `task_test()` are `up.retry` and `up.test`.
- The storage worker renders the Thing Collection with
  `stac::write_collection` in `logger/src/os_logger_upload_render.cpp`.
  `storage_fields()` gives the `storage:schemes` entry, the NVS extent
  `osup/ext` stands in as one `FileSummary`, and the providers are the owner
  settings plus the data host. README.md and AGENTS.md are rendered from the
  Collection bytes with `stac::render_markdown`. The buffers are one PSRAM
  block whose size follows the column limit of the board, about 131 KiB for 88
  columns and 86 KiB for 40 (`stac::collection_limit()`), allocated at the
  first render and kept. A render without that block or without a readable
  `osup/ext` is `Unavailable`, the engine backs off and the batch stays due.
- Whether the data host is the owner, for the page 11 `no_source_url`
  reason and the `up.commit` refusal of an empty `up.source_url`, is
  `js::same_provider_name` in `firmware/common/src/os_js_text.h`, the
  Collection builder's JavaScript `trim()` and ASCII case fold rule (#287).
  The upload component does not depend on stac, so the rule lives in
  common. Never copy it into this component.
- Log lines start `UPLOAD`, are written only when the state, class or HTTP
  status changes, and hold only states, classes and counts.

## Config (`os_upload_config.*`)

- `conf::Config` is the whole `up.` key layer of
  [Upload target](../../../docs/shared/ble-sync-protocol.md#upload-target).
  It parses one `SET_CONFIG` body (request shapes, line rules, the draft,
  `.add` parts, the commit check in the doc's key order), writes pages 8, 9,
  10 and 12 and is the engine's `TargetSource`. NVS, the CA files, the link
  generations, the owner value rules, X.509 parsing and the task actions sit
  behind `Store` and `Host`, so `tools/test_upload.cpp` drives every rule
  with fakes and `MUTATIONS` breaks the secret, draft, checksum, CA block,
  mirror and boot cleanup guards.
- A CA body is decoded by `pem_body_decode`, which accepts exactly what the
  pinned mbedtls `mbedtls_base64_decode` accepts for `mbedtls_pem_read_buffer`
  (`tf-psa-crypto/utilities/base64.c`, Mbed TLS 4.1.1). Re-read that file
  after an ESP-IDF bump. The `up.ca` wire value keeps the strict
  `base64_decode` with no whitespace (#285).
- Secrets (`up.s3.key_id`, `up.s3.secret`, `up.sc.key`, `up.az.sas` and its
  `.add`) are refused off BLE with `ERROR` 13 `ble-only`, and on an
  unauthenticated BLE link with `ble-auth`. Other keys and actions work over
  BLE, LAN and the serial console. No page, detail or log line holds a
  secret, and every scratch copy is wiped. The logger judges a BLE request
  by its own link with `conf::ble_link_authenticated`, never by a link that
  connected since.
- A commit that changes the `up.endpoint` of an `s3` `generic` target from
  LAN, serial or an unauthenticated BLE link erases the stored `key_id` and
  `secret` in the same commit and leaves the target incomplete (lead
  decision 2026-12-17). Authenticated BLE keeps them.
- NVS namespace `osup`. `put` is the remembered PUT, see Engine. `cfg` (magic `OSUP`, version 1, at most 780 B with a
  CRC-32) is the commit point and names one of two slot keys per secret and
  one of two CA files `/flash/osup/ca_<a|b>.pem`. Boot erases what `cfg` does
  not name and every `.tmp`. A damaged `cfg` erases nothing and reports
  `complete` 0 until `up.forget` or a new commit. `Store::ca_remove` fails
  while the flash volume of an image that has one is not mounted, so
  `up.forget` answers `nvs` then. Factory reset wipes `osup`
  and `/flash/osup` and restarts the device (#277).
- `cfg` keeps the version and the bytes of a target without a public endpoint.
  With one, flag bit 6 is set and the text follows the endpoint. A test holds the
  bytes of the encoder before the key. A further field needs bit 7 or a new
  version that still reads version 1.
- The logger keeps `Config` in PSRAM behind a mutex. Every call but `load()`
  runs on the storage worker, which owns NVS writes and the CA files, and
  `load()` runs on the upload task.
- The secret scratch of the transport lives in PSRAM since #297. That puts
  no secret in a new kind of memory. The `Engine` with its `StoredTarget` and
  `Credentials`, the logger's `Config` with its draft, and the TLS buffers
  (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`) were in PSRAM before. Every wipe
  stays. `os_upload_scratch.h` already has the static_assert that
  `kSessionTokenMax` fits `buffer_size_tx`.

## Ledger per destination

- `ledger_id()` is a CRC-32 over the kind, flavour, endpoint scheme, host and
  port, bucket (source.coop account, Azure container), product, Azure account
  and prefix. The ledger lives at `upload/ledger/<8 hex id>/` on the card, so
  a new destination backfills the whole archive and a switch back finds its
  old ledger. Region, style, create only, the public endpoint and credentials keep the id. Old
  ledger folders stay on the card and are never deleted.
- `osup/ext` version 2 (57 B) carries the ledger id. The planner census hands
  every recorded File Item extent to a `CensusSink`, so the worker rebuilds
  the summary for a new ledger, and the render answers `NoFile` while the
  summary belongs to another ledger. The Collection goes up only once
  nothing is pending, so the first one on a new destination follows its
  backfill.

## A day ledger past `kDayLedgerBytes`

- A day ledger longer than `kDayLedgerBytes` (512 lines of `kLedgerLineMax`,
  about 316 KiB) reads as `io`, and the census stops at that day, so the
  whole destination stays in `backoff` with `err` `io` on page 11. #297 left
  such files behind, a negative seek grew a new ledger to 4 GiB. The
  firmware never repairs, truncates or rewrites a ledger, it stays append
  only. The owner fix is in
  [upload providers](../../../docs/shared/upload-providers.md#a-day-ledger-that-stalls-uploads).
  Do not add repair logic.

## Not built yet

- A ledger on the flash volume, so a Thing with no card can upload. Today
  the state is `wait_storage` until a card is mounted, and flash files
  upload after their copy back.
- `thumbnail.png` and `items.parquet`, which the profile assigns to the host.
  The root, year and month Catalogs are written by a tool of
  opensensor-registry on a computer, see
  [development](../../../docs/shared/development.md#catalog-documents-of-a-store).
  The board writes only its Thing Collection, README.md and AGENTS.md.
