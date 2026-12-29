# Upload providers, an owner how-to

How to make a bucket and a least privilege key for a Thing to upload into.
The contract is [decision 0006](decisions/0006-upload-to-any-object-storage.md)
and [Upload target](ble-sync-protocol.md#upload-target). Every board
builds the uploader (#144), and it stays off until you set a target and turn
it on. Only source.coop has received files from real boards, a CoreS3
([bench record](../boards/m5stack-cores3/bench-verified.md)) and, since 2026-12-23,
an ePaper-3.97
([bench record](../boards/waveshare-esp32-s3-epaper-397/bench-verified.md#2026-12-23-new-names-lean-columns-and-first-upload-329)).
No other provider on this page is bench proven. Run the app's test action and keep a dated record before
you rely on a provider, see [bench checklist](#bench-checklist).

The app's preset for each provider fills in the endpoint, region, style and
create only setting. You type the bucket, the prefix and the key over
Bluetooth. Keys never go over LAN, a cable or a chat message.

## What a key needs

A Thing only ever writes. It never reads, lists or deletes.

| Object under `<prefix>/` | Write |
| --- | --- |
| `thing=<uuid>/year=*/month=*/day=*/*.parquet` and `*.json` | create, ideally create only |
| `thing=<uuid>/collection.json`, `README.md`, `AGENTS.md` | overwrite |
| `_probe/thing=<uuid>/create/*.json` | create, under the same rule as the data, for the test action |
| `_probe/thing=<uuid>/overwrite/*.json` | overwrite, under the same rule as the Collection, for the test action |

Give the create probe the same rule as the data and the overwrite probe the
same rule as the Collection. The app's test then fails when the data rule
would refuse a real upload, instead of passing on a probe the policy treats
differently.

Use one key per Thing when the provider allows it, and scope it to
`<prefix>/thing=<uuid>/` plus `<prefix>/_probe/thing=<uuid>/`. With an empty
prefix, drop `<prefix>/` from every path below. Placeholders such as
`<bucket>` and `<prefix>` stand for your own values. The `<uuid>` is the
Thing id the app shows.

A key on the board sits in plain flash. Someone who takes the board can read
it, see the [threat model](decisions/0006-upload-to-any-object-storage.md#threat-model).
Scope it as tightly as the provider allows and revoke it at the provider when
a board is lost or leaves you.

**Caches.** With create only on, finished files carry `immutable`, but not on
source.coop or Backblaze B2. It follows the header the device sends, not whether the store honours it. A store that ignores
`If-None-Match` still gets `immutable` in `auto`. If a name is then used twice,
which takes a lost or unsaved name record, a cache can keep the first file for a
year. The app's test says `ignored` for such a store, so set create only to `off`
there.

## Who hosts the data

The Thing Collection names you, from `owner.provider` and `owner.url`, as
the producer. If you run the bucket yourself, leave the data host empty in
the app and set your own link (`owner.url`), and the Collection is the
official copy. If another service stores the files, enter its name and https
link as the data host, both are needed, and give a source URL, an https page
about the Thing. The Collection is then a Portolan mirror that links back to
that page. The data host is the service that stores the files, not whoever
runs the upload service or gives you the key. Without `owner.provider`, without your own link
when you host the bucket, or for a mirror without a source URL, the Thing
still uploads its files but publishes no Collection, and the app says why.

The files of a hosted Thing are hosted by
[Source Cooperative](https://source.coop/walkthru-earth/opensensor-space). So
its data host is `Source Cooperative` with that link. Walkthru.Earth runs the
shared place there and the upload service, and is who to ask for a key or a
removal. The upload service is not running yet.

If the board uploads to one address and people read at another, for example
behind a gateway that speaks S3, set the public endpoint
(`up.public_endpoint`) to the address people read at. It works for a generic S3
target only. The Collection, README.md and AGENTS.md then name that address and
not the upload address. It must serve every object under the same bucket and
key, as `<public endpoint>/<bucket>/<key>`. For a store that people read at
`https://data.source.coop`, the bucket is the account and the prefix starts with
the product. The board cannot check the address, so open one uploaded file there
after the setup.

Bucket and prefix names follow the stac-opensensor profile. A bucket, or a
source.coop account, is 3 to 63 lower case letters, digits, dots and
hyphens, with no underscore. Each prefix segment starts with a letter or
digit and holds only letters, digits, `.`, `_` and `-`, so no `=`.

The host tool that writes the root, year and month Catalogs
(the [catalog tool of opensensor-registry](https://github.com/walkthru-earth/opensensor-registry/blob/main/docs/store-catalogs.md))
needs its own key with read, list and write. Keep that key on your computer or
in CI, never on a board or the phone.

## AWS S3

1. Create the bucket in the region you want. Leave Block Public Access on
   unless the data must be public.
2. Create an IAM user for the Thing with no console access and an access
   key. It needs no identity policy when the bucket policy below names it.
3. Add this bucket policy. The first statement allows Parquet, Items and the
   create probe only with `If-None-Match`, so they can never be overwritten.
   AWS documents the `s3:if-none-match` condition key. The second allows the
   three Collection files and the overwrite probe to be overwritten.

```json
{
  "Version": "2012-10-17",
  "Statement": [
    {
      "Sid": "ThingCreateOnly",
      "Effect": "Allow",
      "Principal": {"AWS": "arn:aws:iam::<account id>:user/<thing user>"},
      "Action": "s3:PutObject",
      "Resource": [
        "arn:aws:s3:::<bucket>/<prefix>/thing=<uuid>/year=*",
        "arn:aws:s3:::<bucket>/<prefix>/_probe/thing=<uuid>/create/*"
      ],
      "Condition": {"Null": {"s3:if-none-match": "false"}}
    },
    {
      "Sid": "ThingOverwrite",
      "Effect": "Allow",
      "Principal": {"AWS": "arn:aws:iam::<account id>:user/<thing user>"},
      "Action": "s3:PutObject",
      "Resource": [
        "arn:aws:s3:::<bucket>/<prefix>/thing=<uuid>/collection.json",
        "arn:aws:s3:::<bucket>/<prefix>/thing=<uuid>/README.md",
        "arn:aws:s3:::<bucket>/<prefix>/thing=<uuid>/AGENTS.md",
        "arn:aws:s3:::<bucket>/<prefix>/_probe/thing=<uuid>/overwrite/*"
      ]
    }
  ]
}
```

4. In the app pick AWS S3, the region, and keep create only on `auto`.

## Cloudflare R2

1. Create the bucket. Note its jurisdiction, because EU and FedRAMP buckets
   use their own endpoint.
2. Create an Account API token with the permission Object Read and Write,
   scoped to that one bucket. Copy the Access Key ID and Secret Access Key it
   shows.
3. R2 tokens cannot be write only or scoped to a prefix. This token can also
   read, list and delete objects in that bucket. Use one bucket per Thing or
   per group you trust. R2 temporary credentials can be prefix scoped, but
   they expire, so they do not fit a board.
4. In the app pick R2 and type your account id. Region is `auto`.

## Backblaze B2

1. Create a private bucket.
2. Create an application key restricted to that bucket, with the file name
   prefix `<prefix>/` and only the `writeFiles` capability. Use the key id
   as the access key id and the application key as the secret.
3. B2 did not accept `If-None-Match` in 2025, so the preset sets create only
   to `off`. A retried file is written again with the same bytes. With create
   only `off`, a second file under the same name replaces the first with no
   error. A name is used twice only after a lost or unsaved name record, see
   [record 0007](decisions/0007-predictable-names-and-day-index.md#when-the-store-already-has-the-name).

## Wasabi

1. Create the bucket in your region.
2. Create a sub user with programmatic access and attach an identity policy
   that allows only `s3:PutObject` on `<bucket>/<prefix>/thing=<uuid>/*` and
   `<bucket>/<prefix>/_probe/thing=<uuid>/*`. Leave out the
   `s3:if-none-match` condition of the AWS example, because Wasabi does not
   document that condition key, and a store that does not fill it would deny
   every upload.
3. Wasabi does not document `If-None-Match` on PUT either. Run the test, and
   set create only to `off` if it says `rejected`.

## DigitalOcean Spaces

1. Create the Space in a region such as `fra1`.
2. Create a limited access key with Read/Write/Delete on that one Space and
   no other. Spaces has no write only or prefix scoped key, and a limited key
   cannot share a bucket with a bucket policy. Use one Space per Thing or
   per group you trust.
3. Spaces does not document `If-None-Match` on PUT. Run the test, and set
   create only to `off` if it says `rejected`.

## Hetzner Object Storage

By default every Hetzner key can read and write every bucket of its project.

1. Create the bucket in one project. Leave versioning off, because Hetzner
   does not support conditional PUT on versioned buckets.
2. Create a second project that holds no buckets and make the Thing's S3
   key there.
3. On the bucket add a bucket policy that allows only `s3:PutObject` on
   `<bucket>/<prefix>/thing=<uuid>/*` and
   `<bucket>/<prefix>/_probe/thing=<uuid>/*`, with the principal
   `arn:aws:iam:::user/p<id of the key project>:<access key>`. Leave out the
   `s3:if-none-match` condition of the AWS example, because Hetzner does not
   document that condition key. Hetzner ignores `NotAction`, so list actions
   explicitly.
4. In the app pick Hetzner and the location `fsn1`, `nbg1` or `hel1`.

## MinIO and RustFS

Note that the MinIO community repository is archived and its last release is
RELEASE.2025-10-15T17-29-55Z. RustFS reads MinIO style policies but is young,
so run the test.

```json
{
  "Version": "2012-10-17",
  "Statement": [
    {
      "Effect": "Allow",
      "Action": ["s3:PutObject"],
      "Resource": [
        "arn:aws:s3:::<bucket>/<prefix>/thing=<uuid>/*",
        "arn:aws:s3:::<bucket>/<prefix>/_probe/thing=<uuid>/*"
      ]
    }
  ]
}
```

```sh
mc admin user add <alias> <thing user> '<secret you choose>'
mc admin policy create <alias> thing-<uuid> policy.json
mc admin policy attach <alias> thing-<uuid> --user <thing user>
```

Use the user name as the access key id. A private CA goes in `up.ca`. A
plain `http://` endpoint works only to a private IPv4 address with
`up.s3.http_lan` on, and the app warns that nothing is encrypted.

## Ceph RGW

1. `radosgw-admin user create --uid=<thing user> --display-name=<name>`
   prints the access key and secret.
2. Add a bucket policy like the MinIO one with the principal
   `arn:aws:iam:::user/<thing user>`.
3. Create only works from Ceph 19.2.1 and not on versioned buckets.

## Garage

1. `garage key create <thing key>`, then
   `garage bucket allow --write <bucket> --key <thing key>`.
2. Garage permissions are per bucket, with no prefix scope. Use one bucket
   per Thing or per group you trust.
3. Garage ignores `If-None-Match` on PUT, so the preset sets create only to
   `off`, with the same risk as [Backblaze B2](#backblaze-b2). The region is
   `s3_region` from your Garage config.

## SeaweedFS

Give the Thing identity only the `Write` action on the bucket in the S3
identity config. `If-None-Match` is honoured.

## Google Cloud Storage

1. Create the bucket with uniform bucket level access, which IAM conditions
   need.
2. Create a service account for the Thing and an HMAC key for it,
   `gcloud storage hmac create <service account email>`. The access id starts
   with `GOOG`.
3. Grant `roles/storage.objectCreator` on the bucket with a condition on the
   prefix.

```sh
gcloud storage buckets add-iam-policy-binding gs://<bucket> \
  --member=serviceAccount:<service account email> \
  --role=roles/storage.objectCreator \
  --condition='title=thing-prefix,expression=resource.name.startsWith("projects/_/buckets/<bucket>/objects/<prefix>/thing=<uuid>/") || resource.name.startsWith("projects/_/buckets/<bucket>/objects/<prefix>/_probe/thing=<uuid>/")'
```

4. `objectCreator` cannot overwrite, so the Collection and the probe fail the
   overwrite step. Add a custom role with `storage.objects.create` and
   `storage.objects.delete`, bound with a condition that matches only
   `collection.json`, `README.md`, `AGENTS.md` and `_probe/` under that
   prefix. This step is not yet proven, the test action tells you.
5. In the app pick Google Cloud Storage. The device sends
   `x-goog-if-generation-match: 0` for create only.

## Azure Blob Storage

The device takes only a container SAS, never the account key.

1. Create a private container.
2. Create a stored access policy on the container with permissions add,
   create and write and no expiry. A container holds at most 5 policies.

```sh
az storage container policy create --account-name <account> \
  --container-name <container> --name thing-<n> --permissions acw
```

3. Make a SAS tied to that policy, https only, with an expiry about a year
   out.

```sh
az storage container generate-sas --account-name <account> \
  --name <container> --policy-name thing-<n> --https-only \
  --expiry <YYYY-MM-DDT00:00Z>
```

4. Paste the query string, without the leading `?`, into the app. The
   device refuses an account SAS, a user delegation SAS, any read, list or
   delete permission and an `spr` other than `https`.
5. To revoke, delete or change the stored access policy. Every SAS tied to
   it stops at once. The app shows the SAS expiry, renew it before then.

## source.coop

Source.coop grants are per product, with no prefix scope and no write only
role.

1. Create a product for intake, private, such as `<product>-intake`.
2. Create a service account under your account. Its id is
   `<account>--<name>`. Grant it Read and write on that product only.
3. Create an API key for the service account with an expiry. It starts with
   `sck_` and is 40 characters.
4. In the app pick source.coop and type the account, product, service
   account id and the key.
5. Publish by copying from intake to the public product with a separate job
   you control, never with the board key.
6. Revoking the key stops new sessions within about a minute. Credentials
   already issued live up to one hour. Disabling the service account cuts
   everything within about a minute.
7. A device whose key was refused stops and does not try again by itself. A new
   key starts it. When the same key works again, for example because you enabled
   the service account, send `up.retry=1` or restart the device.

## Object Lock

Object Lock keeps every stored version of a file for a time you set, so a
stolen key cannot destroy it. **No board has uploaded into a locked bucket yet.
Nothing in this section is bench tested.** Only source.coop has evidence from real
boards. The steps come from the provider docs and server sources below.

AWS needs `Content-MD5` or an `x-amz-checksum-*` header on every PUT into a
bucket with a default retention. The device sends `Content-MD5`, so AWS should
accept its files. You set nothing in the app.

1. Create the bucket with Object Lock on. This turns versioning on, and on AWS
   neither can be turned off again.
2. Set a **default retention** on the bucket, for example `GOVERNANCE` for 30
   days. The device never sends a retention of its own, so without a default
   nothing is locked. In `COMPLIANCE` mode nobody can shorten the time, you
   neither, so try `GOVERNANCE` first.

```sh
aws s3api create-bucket --bucket <bucket> --region <region> \
  --create-bucket-configuration LocationConstraint=<region> \
  --object-lock-enabled-for-bucket
aws s3api put-object-lock-configuration --bucket <bucket> \
  --object-lock-configuration '{"ObjectLockEnabled":"Enabled","Rule":{"DefaultRetention":{"Mode":"GOVERNANCE","Days":30}}}'
```

   In `us-east-1` leave out `--create-bucket-configuration`.
3. Keep the bucket policy of [AWS S3](#aws-s3). Never give the Thing
   `s3:BypassGovernanceRetention`, `s3:PutObjectRetention` or a delete right.
4. Run the app's test, then check one Parquet with
   `aws s3api get-object-retention`.

What to know before you use it.

- **A lock protects versions, not names.** A PUT without the create only header
  still adds a newer version under the same name, and readers get that one. The
  old version stays. Keep create only on where the store has it.
- **It costs storage.** `collection.json`, README.md, AGENTS.md and the overwrite
  probe are written again and again. Each old version stays until its retention
  ends, and after that until a lifecycle rule removes it.

| Provider | What its docs or source say |
| --- | --- |
| AWS S3 | Needs the checksum header. Create only works with versioning, it looks at the current version |
| Hetzner, Ceph RGW | Lock and default retention exist, but no conditional PUT on a versioned bucket, and a lock needs versioning. Set create only to `off`, a name used twice then gets a newer version, and the files carry no `immutable` |
| MinIO, Wasabi, SeaweedFS, RustFS | They read `Content-MD5`. Their lock was not checked for this page |
| Backblaze B2 | Has Object Lock. The device sends no `Content-MD5` there, because the B2 docs do not name the header. Whether B2 asks for one is not known |
| Garage, Cloudflare R2, DigitalOcean Spaces | They accept `Content-MD5`. No lock steps here |
| Google Cloud Storage | A locked object cannot be replaced, only made noncurrent. So the three Collection files need Object Versioning on the bucket |
| Azure Blob | A container with a time based retention policy refuses every overwrite. The Collection would fail and the upload would stop. Do not set one on the container of a Thing |

## A day ledger that stalls uploads

The board keeps one ledger file per destination and UTC day on the card,
`upload/ledger/<8 hex id>/thing=<id>/year=YYYY/month=MM/day=DD.log`. A
board on a firmware from before the #297 fix could grow a new one to about
4 GiB. A day ledger longer than 323,072 bytes (`kDayLedgerBytes`, about
316 KiB) cannot be read, so the upload stops at that day for that destination and page 11
stays in `backoff` with `err` `io`. The firmware never repairs, truncates or
rewrites a ledger, so the owner fixes it by hand.

1. Before any update or power off, send a FLUSH ("sync now" in the app, or
   `pixi run ble-sync flush`), because a reset drops the rows still in RAM
   (STATUS `buf`). A board that shows `err` `io` already has UTC this boot,
   so it holds no undated rows ([decision 0005](decisions/0005-record-only-with-time-and-setup.md)).
   If FLUSH answers `ERROR` 8, for example `full` when the long ledger
   filled the card, those rows cannot reach a file and the reset loses
   them, the card copy cannot bring them back.
2. Update the board to a firmware with the #297 fix, or the next new day
   can grow again.
3. Power the board off, take the card out and make a full copy of it on
   the host before you change anything.
4. Find the long files, for example
   `find upload/ledger -name '*.log' -size +323072c`.
5. Move each one off the card into your copy folder, never delete it. The
   board then reads that day as having no ledger.
6. Put the card back and power the board on.

What is lost is the record of that day only. Every file of the day is put
again. With create only on, each answers 412 (Azure 409
`BlobAlreadyExists`) and no stored object changes. The board no longer knows
that it sent them, so it counts them in `taken` and the app shows its note. The
Collection still covers them, from their Items on the card.
The Parquet files are in the store. A `taken` Parquet never gets its Item
uploaded, so an Item that was not up before stays on the card only, copy it from
there if you need it. With create only off the object is written again with the
same bytes. The old ETags and upload times of that day are gone from the
card, the copy keeps them. Moving the file off also frees its 4 GiB.

## Bench checklist

Before a provider is called supported, record on a dated bench note,

- the provider, region and store version,
- the app test result (`create_only`, `overwrite`, `http`),
- that a Parquet, its Item and the Collection arrive with the right
  Content-Type,
- that a second PUT of a Parquet answers 412 where create only is on, and that
  the board says `taken` for other bytes under that name,
- that `collection.json` comes back with `Cache-Control: no-cache`, and a Parquet
  with `max-age=31536000, immutable` where create only is on (not on source.coop
  or Backblaze B2),
- that a bucket with a default Object Lock retention takes a Parquet and the
  Collection, when you claim [Object Lock](#object-lock),
- that a revoked key stops the upload with `err` `auth`,
- the firmware identity of the board.

## Sources

Fetched 2026-12-16 and 2026-12-17, the entries on `Content-MD5` and Object Lock 2026-12-23.

- AWS, conditional writes and enforcing them with `s3:if-none-match`,
  https://docs.aws.amazon.com/AmazonS3/latest/userguide/conditional-writes.html
  and https://docs.aws.amazon.com/AmazonS3/latest/userguide/conditional-writes-enforce.html
- AWS, virtual hosting of buckets,
  https://docs.aws.amazon.com/AmazonS3/latest/userguide/VirtualHosting.html
- Cloudflare R2, tokens, temporary credentials and conditional operations,
  https://developers.cloudflare.com/r2/api/tokens/ ,
  https://developers.cloudflare.com/r2/api/s3/temporary-credentials/ ,
  https://developers.cloudflare.com/r2/api/s3/conditional-operations/
- Backblaze, application keys and capabilities,
  https://www.backblaze.com/docs/cloud-storage-application-keys ,
  https://www.backblaze.com/docs/cloud-storage-application-key-capabilities
- Proxmox pbs-devel, B2 and `If-None-Match`, 2025-07-28,
  https://lists.proxmox.com/pipermail/pbs-devel/2025-July/014234.html
- Wasabi service URLs,
  https://docs.wasabi.com/docs/what-are-the-service-urls-for-wasabi-s-different-storage-regions
- DigitalOcean Spaces S3 compatibility and access keys,
  https://docs.digitalocean.com/products/spaces/reference/s3-compatibility/ ,
  https://docs.digitalocean.com/products/spaces/how-to/manage-access/
- Hetzner, overview, supported actions and per key access,
  https://docs.hetzner.com/storage/object-storage/overview/ ,
  https://docs.hetzner.com/storage/object-storage/supported-actions/ ,
  https://docs.hetzner.com/storage/object-storage/faq/s3-credentials
- MinIO repository (archived), https://github.com/minio/minio
- Ceph `src/rgw/rgw_rest_s3.cc`, https://github.com/ceph/ceph , Red Hat
  Bugzilla 2380443
- Garage v2.6.0 `src/api/s3/put.rs`, https://git.deuxfleurs.fr/Deuxfleurs/garage
- SeaweedFS 4.58, https://github.com/seaweedfs/seaweedfs
- RustFS 1.0.7, https://github.com/rustfs/rustfs
- Google Cloud, interoperability, HMAC keys, request preconditions and V4
  signatures, https://cloud.google.com/storage/docs/aws-simple-migration ,
  https://cloud.google.com/storage/docs/request-preconditions ,
  https://cloud.google.com/storage/docs/authentication/signatures
- Microsoft, Put Blob, service SAS and conditional headers,
  https://learn.microsoft.com/en-us/rest/api/storageservices/put-blob ,
  https://learn.microsoft.com/en-us/rest/api/storageservices/create-service-sas ,
  https://learn.microsoft.com/en-us/rest/api/storageservices/specifying-conditional-headers-for-blob-service-operations
- Source Cooperative, data.source.coop at commit `2109f6c0` (STS handler and
  key format), https://github.com/source-cooperative/data.source.coop , and
  https://docs.source.coop/automated-access
- multistore at commit `d59372cb`, https://github.com/developmentseed/multistore
- `Content-MD5` and Object Lock,
  - AWS, https://docs.aws.amazon.com/AmazonS3/latest/API/API_PutObject.html and
    https://docs.aws.amazon.com/AmazonS3/latest/userguide/object-lock-managing.html
  - R2, https://developers.cloudflare.com/r2/api/s3/api/ (PutObject lists it) and
    https://developers.cloudflare.com/r2/api/error-codes/
  - B2, https://www.backblaze.com/apidocs/s3-put-object (does not list it)
  - Wasabi, https://docs.wasabi.com/docs/rest-api-introduction (`BadDigest` and
    `InvalidDigest`)
  - Spaces, https://docs.digitalocean.com/reference/api/spaces/
  - Hetzner, a Ceph cluster by its overview page, and
    https://docs.hetzner.com/storage/object-storage/howto-protect-objects/protect-object-lock-retention
  - MinIO `7aac2a2c` `cmd/object-handlers.go`, Ceph `a3390994`
    `src/rgw/rgw_op.cc`, Garage v2.6.0 `src/api/s3/put.rs`, SeaweedFS `d6f519ea`
    `weed/s3api/s3api_object_handlers_put.go`, RustFS `d1b8f3c4`
    `rustfs/src/app/object/put.rs`
  - Google Cloud, https://docs.cloud.google.com/storage/docs/xml-api/put-object-upload
    and https://docs.cloud.google.com/storage/docs/object-lock
  - Azure, https://learn.microsoft.com/en-us/rest/api/storageservices/common-rest-api-error-codes
    and https://learn.microsoft.com/en-us/azure/storage/blobs/immutable-container-level-worm-policies
  - multistore `25a306f1` (0.8.0) `crates/core/src/proxy.rs` forwards it on a plain
    PUT, data.source.coop `a973e7a3` pins 0.8.0
