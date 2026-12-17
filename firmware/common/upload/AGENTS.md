# Shared uploader (#81)

- Software only. Off by default through `CONFIG_OS_UPLOAD_ENABLE`. No task,
  no provisioning and no call to source.coop happens from this component
  until #144 wires a `Session` into the storage worker. Each board logger
  component REQUIREs `upload`, so it compiles but never runs.
- Never put a real or realistic `sck_` key, PSK, PIN, token, access key,
  secret or SAS in code, tests, logs or docs. Use `<sck key>` style
  placeholders, the public AWS example keys and a SAS with an `EXAMPLEsig`
  signature. The API key is only ever sent in the STS POST body, never in a
  URL, header or log line. A SAS is only ever the PUT query, so the
  transport never logs a URL.
- Pure modules (`sigv4`, `sts`, `policy`, `target`, `request`, `ledger`,
  `session`, `text`, `http`) have no IO, heap, clocks or board names.
  `os_upload_device.*` is the only ESP-IDF code, a PSA SHA-256 and an
  esp_http_client transport with the cert bundle.
- `os_upload_target.*` holds the one target of a device (upload round
  decisions 1, 4 to 6 and 11, #261). Kinds `S3` (flavours Aws, Gcs, Generic)
  with a static key and no stored session token, `SourceCoop` (an `sck_`
  key traded at its STS) and `AzureSas` (a container SAS, never Shared Key).
  `validate_target` runs before every PUT and checks the endpoint, bucket or
  container names per kind, region, prefix, style and public URL base.
  source.coop is pinned to `https://data.source.coop`. Plain http only for
  an S3 endpoint that is an RFC 1918 IPv4 literal with `allow_http_lan`,
  never for a name, SourceCoop or AzureSas, and `http_allowed` checks it
  again in the transport. `glob_location`, `storage_scheme_type` and
  `storage_platform` match stac-opensensor `targetOf` at 7af9be2. The glob
  is `s3://<bucket>`, `gs://<bucket>`, `s3://<account>/<product>` for
  source.coop or `az://<container>`, then the prefix and tree folder.
  Azure endpoints are `https://<account>.blob.core.windows.net` only,
  since the ms-azure scheme names that host. Prefix segments follow the
  canonical SEGMENT rule.
- `os_upload_request.*` builds one PUT per kind. S3 kinds sign SigV4 over
  the full body SHA-256, with the Host value esp_http_client sends (with
  `:port` for any port but 80 and 443). Only SourceCoop sends and signs
  `x-amz-security-token`, from the STS credentials in RAM. A token on an s3
  target, or SourceCoop without one, is `BadToken` (upload decision of
  2026-12-17). Never add x-amz-checksum headers. Create only is
  `If-None-Match: *`, or `x-goog-if-generation-match: 0` on GCS, for Parquet
  and Items only. The Collection, README.md and AGENTS.md overwrite. Auto
  sends nothing to Backblaze B2, which refused the header. Azure is Put Blob
  with `x-ms-blob-type: BlockBlob`, `x-ms-version` pinned in
  `kAzureVersion`, the SAS as the query and 201, 409 BlobAlreadyExists and
  412 as the replies that book the object.
- Policy rules are load bearing, each one has a host test and a mutation
  proof. Finalized dated files only, oldest first, one per step. A sidecar
  `.json` only beside a finalized dated stem and after its Parquet is in the
  ledger, the Thing Collection only for the caller's own Thing and last
  (`admit_object`, `plan_next`, #144). No upload
  until UTC comes from Host or Network, never from the RTC or a Wi-Fi link
  alone. Back off on transient errors, throttling codes and a skewed clock.
  Stop on 401, 403, an STS `InvalidIdentityToken` and rejected requests
  until the key generation changes. Only source.coop credentials renew on
  ExpiredToken, an s3 ExpiredToken or an expired SAS stops. A dev target never
  writes outside `<target prefix>/dev/opensensor-space-firmware/<board>/`.
- STS `Expiration` takes RFC 3339 with `Z` or a `+HH:MM` or `-HH:MM`
  offset and 0 to 9 fraction digits, the chrono `to_rfc3339` form the
  source.coop proxy writes.
- The ledger is append only. Never rewrite, truncate or delete it, and never
  delete, rename or relabel an archive file because of an upload. The
  object key is the target prefix and `/` (none when the prefix is empty),
  then the dev folder or prod prefix, then the SD relative name verbatim,
  built only by `object_key()` and checked again by `key_within_target()`
  before signing. For source.coop the prefix starts with the product.
- The dev prefix lives in one constant, `kDevPrefix` in `os_upload_policy.h`.
- Host gate is `pixi run upload-test` with ASan and UBSan. The SigV4 vectors
  come from aws-c-auth under Apache-2.0, keep their attribution in the test
  and in THIRD_PARTY_NOTICES.md section 6. FakeCloud pins the full
  source.coop PUT signature and the static key tests pin AWS virtual host,
  MinIO on a LAN port and GCS, all computed by a separate Python SigV4 that
  reproduces the first ones. `tools/test_upload.py` also breaks each guard
  in `MUTATIONS` (http refusal, a token on s3, create only per kind, the
  fixed source.coop host and others) and requires the tests to fail.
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
