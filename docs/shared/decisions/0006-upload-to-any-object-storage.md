# 0006 Upload to any object storage

| | |
| --- | --- |
| Status | Accepted (owner 2026-12-17). Built on every board (#281, #284) and off until the owner sets a target. CoreS3 (#297) and ePaper-3.97 (2026-12-23) have bench evidence with source.coop, the other boards have none |
| Date | 2026-12-17. Changed 2026-12-28 for hosted Things only, see source.coop scope in the [threat model](#threat-model) |
| Issue | [#81](https://github.com/walkthru-earth/opensensor-space-firmware/issues/81), [#144](https://github.com/walkthru-earth/opensensor-space-firmware/issues/144), [#261](https://github.com/walkthru-earth/opensensor-space-firmware/issues/261), mobile [#181](https://github.com/walkthru-earth/opensensor-space-mobile/issues/181) |
| Code | `firmware/common/upload/`, `firmware/common/logger/src/os_logger_upload*` |
| Contract | [Upload target](../ble-sync-protocol.md#upload-target) in the sync protocol, [provider how-to](../upload-providers.md), [mobile migration entry](../mobile-migration.md) |
| Profile | stac-opensensor `PROFILE.md` [Upload targets, Providers and mirrors, Catalog host documents](https://github.com/walkthru-earth/stac-opensensor/blob/7af9be2e69a3a546d3012a272567a488331c6ceb/PROFILE.md#upload-targets) and `scripts/canonical.mjs` `targetOf` and `buildCollection` at `7af9be2e` (stac-opensensor PR 32). The profile is the contract, this record follows it |
| Related | [0001](0001-standalone-thing-stac.md) (the board writes STAC), [0004](0004-flash-fallback-archive.md) (flash archive), [0005](0005-record-only-with-time-and-setup.md) (time gate), [security hardening](../security-hardening.md) |

## Context

This section describes the state on 2026-12-17, before the code landed.

The uploader core landed in #129 and the policy layer in #251. Both are off
by default and run nowhere. They know one target, the source.coop data proxy
with an `sck_` key traded for one hour of STS credentials.

On 2026-12-17 the owner made upload mandatory. Each Thing must be able to
upload to any object storage, on premises (MinIO, RustFS, Ceph RGW, Garage,
SeaweedFS) and in the cloud (AWS S3, Cloudflare R2, Backblaze B2, Wasabi,
DigitalOcean Spaces, Hetzner, Google Cloud Storage, Azure Blob), plus
source.coop. Each finalized Parquet goes up as soon as it is ready, with its
STAC File Item and the Thing Collection, so the bucket is a STAC and Portolan
catalog with full metadata that people and AI agents can read. The owner sets
and changes the target only from the mobile app.

A research pass on 2026-12-17 checked every provider against its docs or
source. Its findings that shape this record follow.

- The source.coop path is broken today. The proxy writes the STS
  `Expiration` with chrono `to_rfc3339()`, which gives `+00:00` and a
  fraction, and `parse_iso8601` in `firmware/common/upload/src/os_upload_sts.cpp`
  accepts only a trailing `Z` (multistore `d59372cb`, chrono 0.4.46).
- `If-None-Match: *` on PUT is not universal. Garage v2.6.0 ignores it on
  PutObject, Backblaze B2 rejected it in July 2025 (Proxmox pbs-devel,
  2025-07-28), GCS documents it only for reads and wants
  `x-goog-if-generation-match: 0`, and Wasabi and Spaces do not document it.
- A signed full SHA-256 payload hash with `Content-Length` is the one form
  every target accepts. multistore drops `x-amz-checksum-*` on a plain PUT
  and B2 has refused them.
- The session code always signs `x-amz-security-token`, always sends
  `If-None-Match`, labels every object as Parquet, speaks https and path
  style only, and writes an `s3://` partition glob for every target.
- A device cannot keep the ever growing item link list a valid Portolan
  catalog needs. A host step has to finish the catalog.

## Decision

1. **Three target kinds.** `s3` signs with SigV4 using a static access key,
   and a secret. Its flavour `aws`, `gcs` or
   `generic` picks the host (fixed for `aws` and `gcs`, the owner's endpoint
   for `generic`), the published glob and the create only header, so `s3`
   covers AWS, R2, B2, Wasabi,
   Spaces, Hetzner, MinIO, Ceph RGW, Garage, SeaweedFS, RustFS and GCS
   through HMAC keys. `sourcecoop` trades an `sck_` key for STS credentials
   at `https://data.source.coop/.sts` and then signs like `s3`. `azure_sas`
   sends Put Blob with a container SAS in the query string. Azure Shared Key
   is never supported.
2. **One target per device.** A second target is a later change.
3. **Secrets are write only and travel only over BLE.** The access key id,
   secret key, `sck_` key and SAS reach the device only over a
   bonded BLE link that is encrypted and authenticated, so pairing mode
   `random` or `fixed`. LAN, the serial console and pairing mode `none` are
   refused. Secrets never come back. The device reports `*_set` flags and the
   SAS expiry `se` instead. Settings that are not secret can be read and set
   over BLE and the authenticated LAN session. This keeps the #81 rule.
4. **Create only per target.** `up.create_only` is `auto`, `header` or `off`.
   `header` always sends the kind's create only header, `If-None-Match: *` for
   `s3` (flavours `aws` and `generic`), `sourcecoop` and `azure_sas`, and
   `x-goog-if-generation-match: 0` for flavour `gcs`. `off` never sends one.
   `auto` is `header` except for a `generic` endpoint under
   `backblazeb2.com`, which is `off`. Garage cannot be told apart from its
   endpoint, so the app's Garage preset sets `off`. Parquet and File Items are
   create only. The Thing Collection, its README.md and AGENTS.md are always
   plain overwrites.
5. **Keep the signed payload hash, and send `Content-MD5`.** Every SigV4 PUT
   signs the full SHA-256 of the body. The device never sends
   `x-amz-checksum-*` headers, aws-chunked bodies or `UNSIGNED-PAYLOAD`. Since
   2026-12-23 every PUT also carries `Content-MD5`, signed on S3 kinds, because
   AWS refuses a PUT without a checksum header into a bucket with a default
   Object Lock retention. The device takes it in the pass that makes the SHA-256.
   It is left out for `sourcecoop`, whose request stays as the bench proved it,
   and for a `generic` endpoint under `backblazeb2.com`, whose docs do not name
   the header. There is no owner setting. Parquet and File Items carry
   `Cache-Control: max-age=31536000, immutable` when their create only header is
   sent, except on `sourcecoop` and Backblaze B2, whose requests stay as they
   were.
6. **TLS always verifies.** The device trusts the ESP-IDF certificate bundle,
   or only the owner's private CA when `up.ca` holds one (PEM, at most 4096
   bytes). There is no setting that skips verification, and the device never
   follows a redirect. Plain `http` is allowed only for `s3`, only when the
   endpoint host is an RFC 1918 IPv4 literal (10/8, 172.16/12, 192.168/16)
   and only while `up.s3.http_lan` is 1. The check runs at commit and again
   before each connect. `sourcecoop` and `azure_sas` are https only.
7. **Clock.** No upload and no STS exchange starts before a UTC anchor from
   the phone (`SET_TIME`) or network time, as `utc_trusted()` already rules.
   The RTC alone never opens the gate. STS credentials are refreshed 5
   minutes before they expire, measured on the monotonic clock from the
   moment they arrived, so a later clock step cannot keep stale credentials.
8. **A dedicated upload task.** One FreeRTOS task with explicit stack,
   priority and core (Kconfig `CONFIG_OS_UPLOAD_TASK_STACK`,
   `CONFIG_OS_UPLOAD_TASK_PRIO`, `CONFIG_OS_UPLOAD_TASK_CORE`, sized by
   `pixi run stack-budget` in the implementation PR) owns the TLS socket and
   esp_http_client. Only the LAN task writes LAN sync sockets, and only the
   upload task writes the upload socket. The storage worker stays the only
   task that touches files, see [handoff](#storage-worker-handoff). Since #297
   the storage worker creates the task when upload is on with a complete
   target or for one `up.test`, and deletes it afterwards, so upload that is
   off holds no task stack. It starts only above a memory floor, 18,432 bytes
   of free DMA memory and a 4,096 byte block left beside the stack.
9. **Plain NVS for now.** The target lives in a new NVS namespace `osup`,
   each secret in two slot keys so a commit writes the new secret beside the
   old one and switches with one `cfg` write. The CA is public data and goes
   in two slot files on the internal flash volume, so the shared 20 KiB `nvs`
   partition keeps headroom, see the [NVS budget](../ble-sync-protocol.md#nvs-budget) and
   [Persistence](../ble-sync-protocol.md#persistence). Flash and NVS encryption need eFuse writes,
   which the repo forbids without an owner ceremony, so secrets sit in clear
   on the flash chip. The docs say so plainly, see the
   [threat model](#threat-model).
10. **Device and host split the catalog.** The device writes each Parquet,
    its File Item, the Thing Collection and the Collection README.md and
    AGENTS.md rendered from the board template. The host tool,
    now in opensensor-registry, writes the root `catalog.json`,
    `README.md`, `AGENTS.md`, and the year and month Catalogs with their own
    README.md and AGENTS.md. The stac-opensensor profile fixes these
    documents, and the tool runs that repository's own catalog host job. The thumbnail, the
    `items.parquet` mirror and a rashid run are not built.
12. **Target fields follow the profile.** The `up.` keys hold exactly the
    profile's owner `target` fields (`kind`, `flavor`, `bucket`, `region`,
    `endpoint`, `prefix`, `account`, `product`, `container`) and refuse every
    value the profile refuses, so the device never holds a target it cannot
    publish. `up.s3.style=virtual` maps to the profile's `{bucket}.` endpoint
    form. The owner keys `up.host_name`, `up.host_url` and `up.source_url`
    give the host provider and the `via` link a Portolan mirror needs. A
    mirror without `up.source_url` publishes no Collection, as the profile
    says.
11. **Fix the session bugs in the implementation.** The STS `Expiration`
    parser accepts `Z` or `+HH:MM` and `-HH:MM` with 0 to 9 fraction digits
    and normalises to UTC. Content-Type follows the object kind. Create only
    follows the kind and the target. `x-amz-security-token` is sent and
    signed only when a token exists. The transport builds the URL from the
    target, with http and virtual host style. The partition glob scheme
    follows the target.

## Target kinds and providers

What the app presets prefill and why. "Bench" means no official document
settles it, so the `up.test` probe and a dated bench record decide.

| Provider | Kind and flavour | Endpoint | Region | Style | Create only | Credentials | Notes | Sources |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| AWS S3 | `s3`, `aws` | fixed, `s3.<region>.amazonaws.com` | the bucket region | virtual, path when the bucket name has a dot | `If-None-Match: *`, 412 when it exists, 409 ConditionalRequestConflict means retry | IAM user key, `s3:PutObject` on the prefix | A bucket policy can require the header | AWS conditional writes, enforcing conditional writes, PutObject, virtual hosting |
| Cloudflare R2 | `s3`, `generic` | `https://<account_id>.r2.cloudflarestorage.com`, `.eu.` or `.fedramp.` before `r2` for jurisdiction buckets | `auto` | path | `If-None-Match: *` | Account API token, Object Read and Write, one bucket | The token can also read, list and delete in that bucket | R2 S3 API, conditional operations, tokens |
| Backblaze B2 | `s3`, `generic` | `https://s3.<region>.backblazeb2.com` | the region in the endpoint, such as `us-west-004` | path | none, `auto` gives `off` | Application key restricted to the bucket and a file name prefix | B2 rejected `If-None-Match` in 2025. Bench | Proxmox pbs-devel 2025-07-28, B2 S3 docs |
| Wasabi | `s3`, `generic` | `https://s3.<region>.wasabisys.com` | the region in the endpoint | path | not documented, bench | Access key of a sub user with a policy | | Wasabi service URLs |
| DigitalOcean Spaces | `s3`, `generic` | `https://<region>.digitaloceanspaces.com` | the region slug, such as `fra1` | path | not documented, bench | Spaces access key | Unsupported calls answer NotImplemented | Spaces S3 compatibility |
| Hetzner | `s3`, `generic` | `https://<location>.your-objectstorage.com` | `fsn1`, `nbg1` or `hel1` | virtual | supported, except on versioned buckets | S3 credentials of the project, narrowed with a bucket policy | Keys reach every bucket of the project by default | Hetzner overview and supported actions |
| MinIO | `s3`, `generic` | owner URL, often port 9000 | `us-east-1` unless configured | path | `If-None-Match: *` | User with an attached policy | The community repo is archived, last release RELEASE.2025-10-15T17-29-55Z | minio/minio `checkPreconditionsPUT` |
| Ceph RGW | `s3`, `generic` | owner URL | the zonegroup, often `default` | path | `If-None-Match: *` from 19.2.1, not on versioned buckets | RGW user with a bucket policy | | ceph `rgw_rest_s3.cc`, Red Hat bz 2380443 |
| Garage | `s3`, `generic` | owner URL, often port 3900 | `s3_region` from its config | path | none, the PUT overwrites silently, preset `off` | Key with write on the bucket | | Garage v2.6.0 `src/api/s3/put.rs` |
| SeaweedFS | `s3`, `generic` | owner URL, often port 8333 | `us-east-1` | path | `If-None-Match: *` | Identity with `Write` on the bucket | | seaweedfs 4.58 `validateConditionalHeaders` |
| RustFS | `s3`, `generic` | owner URL, often port 9000 | `us-east-1` | path | `If-None-Match: *` in `put_input.rs`, bench | User with a policy | Young project | rustfs 1.0.7 |
| Google Cloud Storage | `s3`, `gcs` | fixed, `storage.googleapis.com` | `auto` or the bucket location | path | `x-goog-if-generation-match: 0` | HMAC key of a service account | Overwriting the Collection needs `storage.objects.delete` as well. Bench the header with AWS4 signing | GCS interoperability, XML PUT, request preconditions, signatures |
| Azure Blob | `azure_sas` | fixed, `<account>.blob.core.windows.net` | none | path | `If-None-Match: *`, 412, or 409 BlobAlreadyExists | Container SAS, `sr=c`, `sp` of `a`, `c` and `w` only, `spr=https`, tied to a stored access policy | Put Blob up to 5000 MiB | Put Blob, service SAS, conditional headers |
| source.coop | `sourcecoop` | fixed `https://data.source.coop` | ignored, signed as `us-west-2` | path, `/<account>/<product>/<key>` | `If-None-Match: *`, forwarded by multistore | `sck_` key of a service account, Read and write on one product | No prefix scope. Keys expire after 30 d, 90 d, 1 y or never | data.source.coop `2109f6c0`, multistore `d59372cb`, docs.source.coop automated access |

The full source list with URLs and commits is in the research report the
lead kept for this round and in the [provider how-to](../upload-providers.md#sources).
Board files are at most 1 MiB, far below every single PUT limit (AWS 5 GB,
R2 4.995 GiB, Azure 5000 MiB), so the device never uses multipart.

## Object layout

The object key is the prefix, a slash, then the SD relative archive name
verbatim, built only by `object_key()` and checked by `key_within_target()`.
An empty prefix puts `thing=<uuid>/` at the bucket root with no leading
slash. For `sourcecoop` the SigV4 bucket is the account and the key starts
with the product. Only `data_HHMM` files and their File Items upload
([0007](0007-predictable-names-and-day-index.md)). Files with another name or
under `flash-conflict/` never do, which `os_upload_policy` already enforces, and the least privilege
policies in the how-to rely on it.

```
<prefix>/
  catalog.json  README.md  AGENTS.md          host
  thing=<uuid>/
    collection.json  README.md  AGENTS.md     device, overwritten together
    thumbnail.png                             host
    year=YYYY/catalog.json, README.md, AGENTS.md          host
    year=YYYY/month=MM/catalog.json, README.md, AGENTS.md host
    year=YYYY/month=MM/day=DD/
      data_HHMM[_NN].parquet                  device, create only
      data_HHMM[_NN].json                     device, create only, the File Item
  _probe/thing=<uuid>/create/<boot>-<n>.json      device, test only, create only
  _probe/thing=<uuid>/overwrite/<boot>-<n>.json   device, test only, overwrite
```

| Object | Content-Type | Write |
| --- | --- | --- |
| Parquet | `application/vnd.apache.parquet` | create only, ledger |
| File Item | `application/geo+json` | create only after its Parquet, ledger |
| Thing Collection | `application/json` | overwrite, last in a batch, never in the ledger |
| Collection README.md, AGENTS.md | `text/markdown; charset=utf-8` | overwrite, rendered from the Collection and uploaded together with it each time, never in the ledger |
| Probe | `application/json` | see [test target](../ble-sync-protocol.md#test-target) |

Only files of the device's own Thing upload (#144 review note). A card moved
in from another Thing keeps its files on the card and the phone archive.

The Collection `partition:glob` and `storage:schemes` follow the profile's
[Upload targets](https://github.com/walkthru-earth/stac-opensensor/blob/7af9be2e69a3a546d3012a272567a488331c6ceb/PROFILE.md#upload-targets)
table exactly. [Endpoint, style and platform](../ble-sync-protocol.md#endpoint-style-and-platform)
lists the request URL, glob and scheme for each target, including how
`up.s3.style=virtual` gives the profile's `{bucket}.` platform. In short,
`s3://<bucket>/<prefix>/` for `aws` and `generic`, `gs://<bucket>/<prefix>/`
for `gcs`, `s3://<account>/<product>/<prefix>/` for `sourcecoop` with a
`custom-s3` scheme on `https://data.source.coop`, and
`az://<container>/<prefix>/` for `azure_sas` with an `ms-azure` scheme.

## Device and host

A Portolan catalog needs a root `catalog.json`, `README.md` and `AGENTS.md`,
titles everywhere, `root` and `parent` links, and a link to every Item a
Collection contains (portolan-spec `8181e74b` core.md, rashid `382f355`
PTL-LNK-002). The device holds an upload only credential and never reads or
lists the bucket, and the item list grows without bound, so it cannot merge
links with what is already there.

| Writer | Writes | Needs |
| --- | --- | --- |
| Device | Parquet, File Items, `thing=<uuid>/collection.json`, its README.md and AGENTS.md | write only credential on the prefix, overwrite on the three Collection files |
| Host tool in opensensor-registry ([where it is](../development.md#catalog-documents-of-a-store)) | root `catalog.json`, `README.md`, `AGENTS.md`, year and month Catalogs with their README.md and AGENTS.md. Not built, `thumbnail.png`, an optional `items.parquet` mirror and a rashid run | a separate read, list and write credential held by the owner or CI, never by a device or the phone |

As the profile's
[Catalog host documents](https://github.com/walkthru-earth/stac-opensensor/blob/7af9be2e69a3a546d3012a272567a488331c6ceb/PROFILE.md#catalog-host-documents)
section says, the device Collection has one `child` link per UTC year from
the extent start year to the year of `updated`, `./year=YYYY/catalog.json`
(`yearsOf` in `canonical.mjs`). The host writes only year and month Catalogs.
A year Catalog links each month with a File Item, `./month=MM/catalog.json`.
A month Catalog links each File Item, `./day=DD/<file>.json`, and an Item's
`parent` is `../catalog.json`. There are no day Catalogs. The device then
never lists Items, and a late backlog upload never rewrites a host file.
Without the host the bucket still holds a valid STAC Collection with Items
beside it, but not a complete Portolan catalog.

A new Thing with no valid Collection gets no link and no year or month Catalogs,
as the profile says, and the root README.md names it. So its files are not
reachable from the root until the owner has set the name and link the board
needs for its Collection.

## Storage worker handoff

The rule that the storage worker alone touches files after startup stays
true. The upload task pulls everything through the worker command queue,
and the worker never waits on the network.

1. **Plan.** The upload task posts an `upload-plan` job. The worker walks
   the archive in bounded steps like `LIST`, asks the ledger through
   `plan_next`, and answers with the next object (name, bytes, kind) or
   nothing pending.
2. **Read.** The upload task posts `upload-read` jobs of at most 4096 bytes
   (name, offset). The worker reads into a static handoff buffer the upload
   task owns until its next job and answers with the byte count. Pass one
   hashes, pass two streams the body to the socket. A file whose size or
   CRC-32 changed between passes is refused and retried later.
3. **Record.** After a 2xx or a 412 the upload task posts `upload-ledger` with the entry. The worker appends
   and syncs the line. A 412 that is not our own retry is recorded as `taken`
   and not as uploaded, see [0007](0007-predictable-names-and-day-index.md).
   The Item of such a file is only read, and its line has the etag `unsent`.
   A file the rules of the store do not take gets the etag `refused`, see
   [Refused files](../ble-sync-protocol.md#refused-files).
   One that comes [too early](../ble-sync-protocol.md#files-that-come-too-early)
   gets no line, as it goes later.
4. **Render.** For the Collection, README.md and AGENTS.md the worker renders
   the bytes into a bounded PSRAM buffer and hands its ownership to the
   upload task, which hashes and puts it and then frees it.

Each job is one bounded step, so the worker keeps its heartbeat and its 10 s
sampling. The upload task waits on each reply with a timeout and backs off on
a timeout. The ledger lives on the card, one folder per destination
(`upload/ledger/<8 hex id>/`, see
[Ledger and destination](../ble-sync-protocol.md#ledger-and-destination)), so
a new destination uploads every dated file of this Thing again. Files of
another Thing stay local, and going back to an
earlier destination reuses its ledger. While no card is usable the
uploader waits (`wait_storage`), and files spooled to flash
([0004](0004-flash-fallback-archive.md)) upload after their copy back. A
ledger on flash is a later change.

Uploads run only while Wi-Fi station has an IP. The Waveshare modem is not
used for upload in this round.

## Threat model

| Risk | Today | Mitigation and limit |
| --- | --- | --- |
| Flash dump of a stolen board | Secrets sit in clear NVS, as the Wi-Fi PSK and LAN token already do. `esptool read_flash` over USB shows them | Least privilege keys per Thing ([how-to](../upload-providers.md)), revocation at the provider, flash and NVS encryption later under #81 stage 2. Never claim protected key storage |
| Old secret bytes after a change | NVS marks the old entry erased and keeps the bytes until it reclaims the page ([#170](https://github.com/walkthru-earth/opensensor-space-firmware/issues/170)) | Rotate the key at the provider when a board leaves the owner |
| Heap copies | esp_http_client copies header values (Authorization, session token, the SAS URL) to its heap and frees them without zeroing | Our buffers wipe through volatile stores. Never claim full zeroing on device |
| Logs and replies | | No log line, `LOG_TAIL`, page, ERROR detail or core dump field names a secret or a SAS URL. ERROR details are key names or fixed words (#220) |
| LAN sniffing | LAN sync is plain TCP with a bearer token | Secrets are refused over LAN, so a LAN observer never sees one |
| Azure Shared Key | Would put a key with full control of every container in the account on the board | Not supported. A container SAS can only add, create and write blobs in one container and cannot read, list or delete |
| source.coop scope | A write grant covers the whole product, with no prefix scope and no delete split | Boards write to a private intake product and an OIDC Action copies to the public one (#81 H8). For a hosted Thing only, [OD-2026-12-28-2](https://github.com/walkthru-earth/stac-opensensor/blob/770f0886eb8c72a7b3a3abd609f17c245ea10ec0/docs/decisions.md#owner-decisions-of-2026-12-28) replaces the intake. Its board writes to the public store through a gateway that speaks S3, as a `generic` target with a [public endpoint](../ble-sync-protocol.md#public-endpoint). Source Cooperative hosts the files, and Walkthru.Earth runs the gateway. The gateway holds the key of the store, and each Thing has a key of its own that reaches only its own folders. The gateway is not deployed yet |
| Revocation windows | source.coop stops new STS exchanges and writes within about a minute of a key revoke or account disable, already issued credentials live up to 1 h. An Azure SAS dies when its stored access policy is deleted. An S3 static key dies when the provider deletes it | The owner revokes at the provider. The device stops on the next 401 or 403 and waits for a new key or `up.retry` |
| Overwrite of finalized files | A stolen key can overwrite or delete wherever the provider allows | Create only headers, versioning or object lock at the provider ([steps and limits](../upload-providers.md#object-lock), not bench tested), AWS policy conditions on `s3:if-none-match`, write only keys where the provider has them |
| TLS downgrade | | Verification always on, no redirects, http only to a private IPv4 literal behind an explicit flag |
| Pairing mode `none` | Encrypted, unauthenticated BLE | Secrets refused. Non secret keys still accepted |

The bundled Mbed TLS must be 4.1.1 or later, or carry a dated note of the
fixes the Espressif fork holds, before any board opens a TLS session (#144
audit, 2026-11-11).

## Options not taken

- **Azure Shared Key.** Full account control on a field device.
- **A stored `s3` session token.** Every session token expires, AWS
  GetSessionToken after at most 36 hours, and a board cannot refresh one, so
  it would stop with `expired` within 36 hours. Two slots of a 2048 byte token
  would also cost about 134 NVS entries, close to all 171 the CoreS3 has
  free with a target. source.coop
  keeps its STS exchange, whose token lives in RAM only.
- **The CA in NVS.** Two slots of a 4096 byte CA cost about 262 NVS entries,
  more than the partition has free.
- **An Azure endpoint override.** The profile publishes a fixed
  `https://{account}.blob.core.windows.net` platform, so an override could
  not be described in the Collection.
- **User delegation SAS.** Revocable, but it cannot outlive 7 days, too short
  for a field device.
- **Secrets over LAN.** Plain TCP, so the bearer token holder and any LAN
  observer would see them.
- **`UNSIGNED-PAYLOAD` or aws-chunked trailers.** Saves a pass but loses the
  end to end check, and several stores do not support trailers.
- **The storage worker streams into the socket.** It would wait on the
  network and break the heartbeat and the socket ownership rules.
- **The device writes item links.** Unbounded and it would need read access.
- **A `proto` bump.** The protocol number feeds `proto_min` in every board
  template, so a bump moves every description digest. Support is detected
  by GET_CONFIG page 8 instead, as #143 did for sidecars.

## Consequences

- The app builds a per device Cloud upload screen against
  [Upload target](../ble-sync-protocol.md#upload-target) now. The firmware
  implementation PRs under #144 ship the keys, the task and their own mobile
  migration entries with new firmware identities.
- `up.` joins the runtime prefixes a board key may not start with.
- The policy key generation becomes the `up.gen` commit counter, and the dev
  and prod `Target` split of `os_upload_policy.h` gives way to the owner
  prefix. `kDevPrefix` stays as the convention for bench uploads.
- The STS parser, session and transport change as decision 11 lists, each
  with host vectors, including the proxy's real `Expiration` form.
- The Collection builder gains the Portolan fields once stac-opensensor
  accepts them.
- Bench claims per provider need the checklist in the
  [how-to](../upload-providers.md#bench-checklist) and a dated record.

## What would reopen it

Flash encryption landing (the threat model changes), a provider that needs
another signing scheme, a second target per device, cellular upload, or a
Portolan rule the device and host split cannot meet.
