# Mobile app migration notes

Companion app builds and firmware wire contracts may both break. There is no
backward compatibility, each firmware change ships with a matched app build and
a reflash. Each section below records one change
the Android and iOS apps (opensensor-space-mobile) can observe, newest first,
with what changed, why, and what the app must do. The wire contract itself
lives in [ble-sync-protocol.md](ble-sync-protocol.md). Files already on a phone
or SD card are never rewritten by the firmware. After a matched reflash the
owner wipes them and starts again.

## Auto rotation right in landscape (fix/epaper-397-rotation)

**ePaper-3.97 only.** Firmware `idf-epaper397-parquet-v0.21`, which is not released yet.
No column, LIVE key, digest or Parquet layout changes.

**What changed.** With Rotation on Auto the picture is no longer upside down in
landscape. In the log line `OS IMU ... quarter=`, 0 and 2 have changed places, and the
value no longer jumps when the device leans at a limit. `OS PANEL rotation=` and the
fixed settings 0, 90, 180 and 270 keep their meaning.

**Why.** One sign of the axis table was wrong.

**What the app must do.** Nothing.

## No battery percent without a battery voltage (fix/cores3-battery-percent, #351)

**CoreS3 only.** Firmware `idf-cores3-parquet-v6.51`, which is not released yet. No
column, LIVE key, digest or Parquet layout changes.

**What changed.** LIVE `pct` and the column `battery_percent` are null whenever `bat`
and `battery_mv` are. A battery that is empty keeps its 0. The screen of the board
shows `--`.

**Why.** The gauge reads 0 with no battery, so a board on USB looked like one with an
empty battery. A missing reading is null, never 0.

**What the app must do.** Nothing new. It shows a null `pct` as not available. Files
that are written already keep the 0, so a `battery_percent` of 0 in a row with no
`battery_mv` means no battery there.

## Files that a store takes only later (feat/upload-wait-too-early)

**All boards. An app that does not know the new key keeps working.** Firmware
identities are now `idf-cores3-parquet-v6.51`, `idf-waveshare-parquet-v2.45`,
`idf-crowpanel-parquet-v0.21` and `idf-epaper397-parquet-v0.21`, which are not
released yet. `proto` stays 3. No column, LIVE key, digest or Parquet layout
changes.

**What changed.**

- **Upload page 11** can have a new key `wait_until` after `queued`, Unix seconds.
  It is there only while files wait that the store takes later, `state` is
  `uploading` or `idle` and `err` is null. The longest page 11 stays 477 of 480
  bytes.
- A store can answer a Parquet or a File Item with HTTP 429, the code
  `ObjectTooEarly` and a time. The device then leaves out this file and every later
  one until that time and up to 30 minutes more. Older files and the
  Collection still go. Before, it backed off like for any 429, and the
  Collection fell behind. See
  [Files that come too early](ble-sync-protocol.md#files-that-come-too-early).
- While only such files are left, page 11 has `state` `idle`, `err` null and
  `queued` above 0.
- `up.retry` also ends this wait, so the device asks the store once.
- When only the Collection fails, its backoff now grows up to 1 hour as for a
  file. Before, it stayed at 30 s, and README.md and AGENTS.md went up each time.
  New data files do not wait for it. They go up at once, and page 11 then goes
  back to `backoff` with the `err` of the Collection.
- The log has `UPLOAD reason=too-early wait_s=<n>`.

**Why.** The place of Walkthru.Earth will take the files of a moving sensor one
day late. Without this change the Collection of such a sensor never goes up
again.

**What the app must do.** Read `wait_until` as an optional whole number. While it is
there, say that the files wait until that time and that nothing is wrong,
and not "Up to date". Never warn of it. Read page 11 again after that time. Show
it in the time zone of the phone. Without the change the app shows `idle` as up
to date and the number of files that wait beside it, and no error.

## The upload steps over a file a store refuses (feat/upload-step-over-refused, #340)

**All boards. An app that does not know the new key keeps working.** Firmware
identities stay `idf-cores3-parquet-v6.50`, `idf-waveshare-parquet-v2.44`,
`idf-crowpanel-parquet-v0.20` and `idf-epaper397-parquet-v0.20`, which are not
released yet. `proto` stays 3. No column, LIVE key, digest or Parquet layout
changes.

**What changed.**

- **Upload page 11** has a new key `refused` after `taken`, a u32 or null, counted
  like `taken`. It is the number of files on the card that the rules of the store do
  not take. The longest page 11 is 477 of 480 bytes.
- A Parquet or File Item that a store answers with exactly HTTP 400 and the code
  `ObjectNotAccepted` no longer stops the upload. The device goes on with the next
  file and does not offer this one to the same store again by itself. The file stays
  on the card. See [Refused files](ble-sync-protocol.md#refused-files).
- `up.retry` also offers the refused files once more. `refused` goes to 0 then and
  grows again with each file the store still does not take.
- The log has `PARQUET ERROR operation=upload reason=refused`, and the `UPLOAD`
  line ends with `refused=`.

**Why.** One such file stopped the upload for good, with every newer file behind
it.

**What the app must do.** Read `refused`, and above 0 tell the owner that the
store does not accept these files and that they are still on the card, until a
person confirms it and again when the number grows. Offer `up.retry` there, for a
store whose rules changed. Without the
key, from an older image, show nothing. Until the app does so, the owner sees a
lower `done` and no warning.

## Another SEN6x model on the e-paper boards (fix/epaper-refuse-other-sen6x)

**CrowPanel and ePaper-3.97. The app needs no change.** Firmware identities stay
`idf-crowpanel-parquet-v0.20` and `idf-epaper397-parquet-v0.20`, which are not
released yet. No column, key, status value, digest or wire format changes. A
board with a SEN63C behaves as before.

**What changed.** The two boards now refuse a SEN6x that is not a SEN63C, as the
SIM7670G does.

- `sensor_status` (LIVE `st`) is 0, missing, and all sensor values and
  `sensor_flags` are null. The footer `sensors` does not list that sensor.
- The log prints `OS SEN6X absent reason=wrong-model product=...`, or
  `reason=no-name` when the name is empty. `OS SEN6X present` always ends with
  `match=1` now.

**Why.** Before, the board logged `match=0` and still read the other model with
the SEN63C layout. Wrong values could be stored as valid.

**What the app must do.** Nothing. It shows a missing sensor and says to check
the cable, which does not name the real reason. The log of the board does.

## The Collection names the mobility of its latest file (fix/collection-mobility-latest-file)

**All boards. The app needs no change.** Firmware identities stay
`idf-cores3-parquet-v6.50`, `idf-waveshare-parquet-v2.44`,
`idf-crowpanel-parquet-v0.20` and `idf-epaper397-parquet-v0.20`, which are not
released yet. No column, key, digest or wire format changes. A Thing whose
mobility never changed writes the same Collection as before.

**What changed.** `opensensor:mobility` in the uploaded `collection.json`, and the
text that follows from it in README.md and AGENTS.md, is now that of the latest
uploaded file. Before, it was the present `thing.mobility`. After the owner
changes the setting, the Collection follows with the first file that has the new
value.

**Why.** The Collection goes up right after the last older file, so after each
change it said `moving` while its latest file said `fixed`, or the other way round.

**What the app must do.** Nothing. The setting itself is on CONFIG page 1 as before.

## Managed component refresh (chore/component-pins-2026-12-31)

**No board has to be reflashed for this. The app needs no code change unless it
pins `configuration_id`.** A board with the older firmware keeps working with the
app. Firmware identities move to
`idf-cores3-parquet-v6.50`, `idf-waveshare-parquet-v2.44`,
`idf-crowpanel-parquet-v0.20` and `idf-epaper397-parquet-v0.20`. `proto` stays
3. Columns, field ids, LIVE keys, decimals, the schema and dictionary strings,
the `dict` and `desc` digests, the wire protocol and the Parquet layout do not
change.

**What changed.**

- Every image builds with mDNS 1.16.1. The CoreS3 builds with M5Unified 0.3.2
  and M5GFX 0.3.2. led_strip 3.1.1, embedded-h3-location v2.1.0 and ESP-IDF
  6.1.1 stay.
- The sensor drivers come from embedded-sensor-codecs 1.3.0 in place of 1.2.0.
  No board uses a call whose result changed, so rows, footers and documents stay
  as they were. The app has nothing to do for it.
- The same images hold LZ4 1.12.0 (#357). It writes the same compressed bytes as
  1.11.0, so the app has nothing to do for it.
- The CoreS3 footer `acquisition.config_id` moves from `cores3-acquisition-v8`
  to `cores3-acquisition-v9`, and the `acquisition.config` JSON now records
  `"m5unified":"0.3.2"`.
- The mDNS `_ossync._tcp` service name, port, host name and TXT keys are
  unchanged, and so is our cap of 32 queued replies.

**Why.** Each component moves to its newest stable release that is at least 3
days old, except embedded-sensor-codecs. Its version 1.3.0 is a commit of
2026-12-31. It is our own library, and it got its tag right before the firmware
release that uses it. mDNS 1.16.1 fixes how a board
leaves the multicast groups when its network goes down.

**What the app must do.** Accept the new firmware strings. If the app pins
`configuration_id`, accept `cores3-acquisition-v9`. Check that LAN discovery
still finds a board with the new firmware over mDNS, also after the router was
off for a while.

## Version 0.2.0 of the spec (yharby/spec-0.2.0, stac-opensensor#47)

**All four boards. The app must change with it.** Firmware moves to
`idf-cores3-parquet-v6.49`, `idf-waveshare-parquet-v2.43`,
`idf-crowpanel-parquet-v0.19` and `idf-epaper397-parquet-v0.19`. `proto` stays 3.
No column, field id, LIVE key, STATUS key, config key, decimals, dictionary,
`dict`, schema string, opcode, log line or frame layout changes.

**What changed.** Every place that names the version of stac-opensensor says
0.2.0 now, and nothing else moves.

- The footer `version` and the `template_version` of the board template are
  `0.2.0`.
- The File Item and the Collection name `/v0.2.0/schema.json` and
  `/v0.2.0/profile.json`.
- Each board has a new `desc`, so page 1 and the footer name a new template.

| Board | `dict`, as before | New `desc` |
| --- | --- | --- |
| `m5stack-cores3` | `66a8ddb5c75809db24018273705fbe1a53899818fcebce878d7846e235c80fa6` | `e5df3fbdd5296f2249354b94f70983085bff161a5d0881a1748a91183748c425` |
| `waveshare-esp32-s3-sim7670g` | `af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c` | `19eaf306ba90f8e204f666c1180ca25585d4a8872b965dbc2b894de5cf8af40f` |
| `elecrow-crowpanel-epaper-42` | `4d346d345f8035bdf6e51f88e28e182223ef916e125bb33f7febc8e03907ed12` | `70026c8c0f79b2fbce6d01e95e02851408d4c3119df7a9876287f76b2088b75e` |
| `waveshare-esp32-s3-epaper-397` | `158c62c61074d1d1cd48622792f693b94f24255b8c3ae8d52e5ac0f9ad923c63` | `e419f1ddbe5f356d06ffb74eea094989d0a639d4647058606a1d292edeef23ae` |

**Why.** The changes of the spec since 0.1.0 break it, so it needs a new minor.

**What the app must do.** Bundle the four new templates. Write and accept 0.2.0
in the footer, the File Item and the Collection, and only that. The owner decided
on 2026-12-29 that the app does not need to read 0.1.0. A finished file never
changes, so a card and a phone can still hold files of 0.1.0 that the new app
refuses. This is no order to delete them.

**The order for boards that upload.** The refusal goes both ways. A registry
that checks 0.1.0 marks a Thing with files of 0.2.0, and one that checks 0.2.0
marks a Thing with files of 0.1.0. For this switch it read the newest 24 files of
a Thing, about 6 hours of data. From 2027-01-01 on it reads the newest 200, two
full days. It does so once a day and after each merge that changes `things/`. The
app is the same. One that reads 0.1.0 refuses the files of an updated board, and
one that reads 0.2.0 refuses the files of a board that is not updated.

The steps below are for this switch only. A later one needs its own plan, since a
daily run always falls into the two days that 200 new files take.

Before the day of the switch.

1. The first real upload with the firmware of before has worked.
2. stac-opensensor#47 is merged, then #343 here, then the validator.
3. The spec release v0.2.0 is published. Until then the addresses under
   `/v0.2.0/` answer 404, and a new board writes links to them.
4. The firmware has its tag.

On the day, in this order.

5. The daily run of the registry has **finished**. It is planned for 02:41 UTC, but
   GitHub can start it hours later. It was 10:23 on 2026-12-28 and 10:00 on
   2026-12-29. So look at the Actions tab and do not go by the clock. No board has
   waiting files at that moment, also none of the first real upload.
6. The app that reads 0.2.0 goes out, and every board of the registry gets this
   firmware by a normal update. No factory reset, since that makes a new Thing id,
   PIN and token and erases the Wi-Fi and the upload target.
7. The store has 24 new files of each Thing, and no board has files that wait. Count
   the 6 hours from the first new file and not from the update. A board sends its
   oldest waiting files first and its Collection last.
8. The registry moves its pins before its next daily run. No board has waiting
   files at that moment or when the next run starts. In the check of that change
   each Thing is `valid`, with no warning that its store was not checked, or not in
   full.

From step 5 to the end of step 8 nobody changes the upload target of a board, since
a new target gets the whole archive again. Nothing in `things/` is merged, and
nobody starts a daily run by hand.

## The public summary covers files the store had before (yharby/taken-files-range, #336)

**All four boards. No new field, the app checks its words.** No column, field id,
LIVE key, STATUS key, config key, decimals, dictionary, digest, schema string,
template, footer key, opcode, log line or frame layout changes. Page 11 keeps its
keys. `proto` stays 3. The firmware strings move when it ships.

**What changed.**

- A board that moves to another address of the same files gets a 412 for each file
  and counts it in `taken`, as before. The Collection, README.md and AGENTS.md now
  cover these files. Before, their time range and box started again at the first new
  file.
- After the update a board with such files reads their Items from the card. Page 11
  can then say `uploading` with `queued` 0 until it is done. `taken` keeps its value.
- The contract no longer says that the store holds *other bytes* under a `taken` name.
  The board has never compared them.

**Why.** On 2026-12-28 a board moved to the hosted address of its own folder. The next
summary would have hidden all files from before the move.

**What the app must do.** Do not say that the files differ, and do not call it an
error. After a change of the target it is normal. Do not show an `uploading` with
`queued` 0 as a fault.

## Public endpoint of an upload target (yharby/public-endpoint, #336)

**All four boards. The app needs a field for it.** The rules are in the spec
since [stac-opensensor#44](https://github.com/walkthru-earth/stac-opensensor/pull/44).
No column, field id, LIVE key, STATUS key, decimals, dictionary, digest, schema
string, template, footer key, opcode, log line or frame layout changes. `proto`
stays 3. The firmware strings move when it ships.

**What changed.**

- New draft key `up.public_endpoint` for `s3` `generic`, the https address people
  read the bucket at when it is not `up.endpoint`. The form is in its row of
  [Keys](ble-sync-protocol.md#keys), the meaning in
  [Public endpoint](ble-sync-protocol.md#public-endpoint). Optional, not a
  secret, allowed on every link, empty clears.
- Page 9 is `{"up":{"endpoint":"","public_endpoint":""}}`, at most 267 bytes. Both
  members are always there.
- `up.commit` checks it right after `up.endpoint`. A bad value is `ERROR` 12
  `detail="up.public_endpoint"`. `https://data.source.coop` with an empty prefix
  is `ERROR` 12 `detail="up.prefix"`, only at `up.commit`. The same holds for that
  address in `up.endpoint` while the new key is empty.
- A commit that changes only this key writes the Collection, README.md and
  AGENTS.md again and sends no data file again.

**Why.** A board can upload to a gateway while people read at the public store.
Without the key the documents name the gateway.

**What the app must do.** Read `public_endpoint` from page 9. When the member is
missing, the firmware does not know the key, so do not set up a target that needs
it there. Show the published address from it. When the owner changes
`up.endpoint`, send `up.public_endpoint` too, empty when it no longer fits. Test
with `fixtures/upload-targets.json` of the profile. An empty text there is
refused as a target field, but on the wire it clears the key. Stored targets stay
as they are after the update. The one exception is a `generic` target with
`https://data.source.coop` as `up.endpoint` and an empty prefix. It shows
`complete` 0 and does not upload, because no such place exists there.

For a hosted Thing send `up.host_name` `Source Cooperative` and `up.host_url`
`https://source.coop/walkthru-earth/opensensor-space`, because Source
Cooperative hosts the files. Walkthru.Earth runs the upload service and is not
the host. The firmware takes any host, so nothing changes on the board.

## A refused key in the upload test (yharby/hosted-thing-board-side, #336)

**All four boards. Page 11 values only.** No column, field id, LIVE key, STATUS
key, config key, decimals, dictionary, digest, schema string, template, footer
key, opcode, log line or frame layout changes, and no firmware identity string
moves. `proto` stays 3.

**What changed.** `up.test` with a source.coop key that ended or was revoked now
ends with `err` `auth`, `code` `InvalidIdentityToken` and `create_only`
`untested`. Before, it said `err` `rejected` and `create_only` `rejected`, which
told the owner to turn that header off. These cases read the same way before and
now have their own class, with `create_only` `untested`.

- An HTTP 400 for a wrong region (`AuthorizationHeaderMalformed`) is `region`, for
  a busy store (`SlowDown`) `throttled`, on every kind of target. For an ended key
  (`ExpiredToken`) it is `auth`, but source.coop takes a new session there.
- A session that source.coop refuses twice with a 400 is `sts`, with an empty
  `code`.
- A probe with no reply after an older 400 is the class of that error, with an
  empty `code`.

A key refused with a 403 at the source.coop session during the overwrite probe
now leaves `overwrite` `untested`. Before, it said `denied`.

**Why.** None of these answers says anything about the create only header, or
about the right to overwrite.

**What the app must do.** Nothing. The note about a refused create only header
no longer shows for these cases.

## Upload checksum and cache headers (yharby/upload-integrity, #144)

**All four boards. No app change.** Firmware moves to
`idf-cores3-parquet-v6.48`, `idf-waveshare-parquet-v2.42`,
`idf-crowpanel-parquet-v0.18` and `idf-epaper397-parquet-v0.18`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode, log line or frame layout changes.
`proto` stays 3. There is no new setting.

**What changed.**

- Each upload PUT carries `Content-MD5`, but not to source.coop or Backblaze B2.
- A Parquet and its Item carry `Cache-Control: max-age=31536000, immutable` when
  the create only header goes out, but not to source.coop or Backblaze B2. The
  requests to these two are the same as before.
- On page 11, `BadDigest`, `XAmzContentSHA256Mismatch` and Azure `Md5Mismatch`
  are `err` `io` with `backoff`. Before, they were `rejected` with `stopped`.
- `code` on page 11 is always the code of the error in `err`. An error with no
  store reply, such as a failed read of the card, now shows an empty `code`.
  Before, the code of an older error could stay, and a test could replace it.
- In a test, a digest error leaves `create_only` as it was. Before, a 400 of any
  kind read as `rejected`.

**Why.** AWS refuses a PUT without a checksum header into a bucket with a default
Object Lock retention. Finished files never change, so a cache may keep them.

**What the app must do.** Accept the new firmware strings. An app that words
`io` can add that the store may have received damaged data, `code` tells which.

## Lean columns (yharby/lean-columns-build, decision 0008)

**All four boards. The app must change with it.** Firmware moves to
`idf-cores3-parquet-v6.47`, `idf-waveshare-parquet-v2.41`,
`idf-crowpanel-parquet-v0.17` and `idf-epaper397-parquet-v0.17`. `proto` stays 3.
It ships with the file names of [record 0007](decisions/0007-predictable-names-and-day-index.md),
so the app changes once. The rule, the ids and what is lost are in
[record 0008](decisions/0008-lean-columns.md).

| Board | Schema | Dictionary | `dict` | `desc` |
| --- | --- | --- | --- | --- |
| `m5stack-cores3` | `cores3-telemetry-v7` | `cores3-telemetry-v10` | `66a8ddb5c75809db24018273705fbe1a53899818fcebce878d7846e235c80fa6` | `8fe6cad169ea26034dbb8daec7ca669b9f3c24d6fd679d50b786ffbdf7a95a13` |
| `waveshare-esp32-s3-sim7670g` | `waveshare-sim7670g-telemetry-v8` | `waveshare-sim7670g-telemetry-v11` | `af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c` | `00fa3381673873e446264449fed5e9cf1b2006f6ab0726c0f230e648b886af08` |
| `elecrow-crowpanel-epaper-42` | `crowpanel-epaper-telemetry-v2` | `crowpanel-epaper-telemetry-v3` | `4d346d345f8035bdf6e51f88e28e182223ef916e125bb33f7febc8e03907ed12` | `652a65adab044132ab473c06d4bfa67307c6c2eef73e14064ce8ef11a01a54ae` |
| `waveshare-esp32-s3-epaper-397` | `waveshare-epaper-397-telemetry-v2` | `waveshare-epaper-397-telemetry-v3` | `158c62c61074d1d1cd48622792f693b94f24255b8c3ae8d52e5ac0f9ad923c63` | `964d137d78e9f055f0cf08824a6e5c83033e02d18bd853ca986cdcd18d09e234` |

**What changed.**

- **Columns.** CoreS3 has 38, the CrowPanel and the ePaper-3.97 16, Waveshare V2 50.
  `boot_id`, `time_source`, `sensor_status` and `pm1_ug_m3`, `pm25_ug_m3`,
  `pm10_ug_m3` have one meaning on every board. The plain names are the main
  sensor. A second sensor on a V2 has the prefix `sen6x_` or `sps30_`.
- **Field ids** come from one list for all boards, `registry/columns.json` of
  stac-opensensor `a2d1d03f6b5d4b2c72d59a875858a4e4ef9fdbe5`. They are no longer
  the position in the file. Older files never go in the same Iceberg table.
- **Types.** `sequence` and the flags are INT32, a Plantower PM value and
  `battery_percent` are FLOAT, status columns are UINT8. `battery_percent` of a V2
  is the gauge value with no cap and can pass 100.
- **Footer.** New are `clock`, `sensors` and `health`, between `acquisition` and
  `file`. The serial the owner typed is `serial` of the main sensor in `sensors`, and
  a new one starts a new file.
- **LIVE.** `mono` and `pms` are gone. `st` is new on every board, `pm4` on the
  e-paper boards. `pm1`, `pm25` and `pm10` are on every board. `m1`, `m25`, `m4`,
  `m10` and `sen` are only on a V2. `t` and `rh` are gone on CoreS3.
- **Settings.** `sensor.batch_candidate` is gone from `CONFIG`. A `SET_CONFIG` with it
  answers `ERROR` 12 `unknown-key`. A serial that was typed before stays.
- **STATUS, `INFO` and the opcodes** do not change.
- **Serial log.** `POWER STATE` of a V2 has `gauge=` at the end. New is
  `PARQUET ERROR operation=columns`.

**Why.** Store only what is necessary. A file is about 40 % smaller, and all boards
fit one table.

**What the app must do.**

- Read `boot_id` and `sequence` as the row key, with the Thing. Never drop repeats in
  a file with no `boot_id`.
- Take the time since boot from the footer `clock`, as
  `event_time_utc_us - anchor_utc_us + anchor_mono_us`. It is exact for rows after the last
  clock correction. An earlier row is off by the sum of the corrections after it,
  each at most 2 s, so a row close to `settle_s` can be judged wrong by that much.
- Use the new column names and LIVE keys, and show at most 100 % for the battery.
- Take the sensor model and serial from `sensors`, and the counters from `health`.
- Stop sending `sensor.batch_candidate`.
- Open older files without a crash.

**Before the update** move the old files off the card. A tool that reads both layouts
at once finds old and new names side by side.

## File names from the time (yharby/slot-names-build, #145)

**All four boards. The app must change with it.** Firmware moves to
`idf-cores3-parquet-v6.46`, `idf-waveshare-parquet-v2.40`,
`idf-crowpanel-parquet-v0.16` and `idf-epaper397-parquet-v0.16`. No column,
field id, LIVE key, config key, decimals, dictionary, digest, schema string or
template changes. `proto` stays 3. The rule is
[record 0007](decisions/0007-predictable-names-and-day-index.md).

**What changed.**

- **Names.** `data_HHMM.parquet`, then `data_HHMM_02.parquet` up to `_99`, with
  `.json` for the Item. `HHMM` is the UTC start of a 15 minute slot. A number can
  be missing. **This is the only form.** `LIST`, `LIST_SINCE` and `OPEN` do not
  serve a file with any other name, `unsynced/`, `legacy-parquet/` and
  `benchmarks/` too. The board leaves such files as they are.
- **Item.** `id` is `YYYY-MM-DD_data_HHMM[_NN]`. New are `opensensor:boot_id`,
  `opensensor:sequence_range` and `opensensor:file_counter`. The spec commit is
  stac-opensensor `a2d9d4267afa41b8eb1f6498c1799d0b839344d2`.
- **Footer.** New `file.counter`, the number of the file in its boot.
  `rotation_interval_s` is always 900.
- **STATUS** has no `int_s`. The widest one is 459 bytes.
- **Upload page 11** has a new key `taken` after `done`. It counts files whose
  name holds other bytes in the store. `done` counts a 412 only for our own
  lost retry. Files of the slot in use wait in `queued`, with `state` `idle`.
- **LIST_SINCE.** The cursor has the same 32 bytes. An answer holds a zero `boot`
  and the highest `seq`, and flag bit 1 is always 0.
- **Collection texts.** `AGENTS.md` in the store tells how to find a file.
- **Serial.** `parquet interval` and `PARQUET CONFIG interval_s=` are gone, and
  `PARQUET BEGIN` and `PARQUET STATUS` have no `interval_s=`. The `BOOT_RING` lines are
  gone. New are `PARQUET NAMES`, `PARQUET RECOVERY other-names=`,
  `PARQUET ERROR operation=name` and `operation=upload reason=taken`. The `UPLOAD` line has
  `taken=`. `OS HISTORY` on the CrowPanel loses `ring_boots`, `dated_boots`,
  `placed` and `fallback`, `cut=order` is now `cut=boots`, `reason=no-boots` is
  `reason=no-files`, and `reason=order-unknown` is gone.

**Why.** A reader with a clock and the Thing id can now work out the address of a
file without a listing.

**What the app must do.**

- Parse only the one name form, and take the day from the folder.
- Key every file by its full name. `data_1300` exists once per day.
- Read the new Item id and the three fields, and drop `int_s` and its row.
- Read `taken`, and above 0 warn that the store already holds these names and the
  files are still on the card.
- Keep files with other names on the phone, and never delete them in a repair.

**Before the update** the owner moves old files off the card and empties the
internal flash. After it the board does not serve them.

## More stack for three SDK tasks (yharby/stack-check, #297)

**All four boards. No app change.** Firmware moves to
`idf-cores3-parquet-v6.45`, `idf-waveshare-parquet-v2.39`,
`idf-crowpanel-parquet-v0.15` and `idf-epaper397-parquet-v0.15`. The app sees
only these new strings. No column, field id, LIVE key, STATUS key, config key,
decimals, dictionary, digest, schema string, template, footer key, opcode, log
line or frame layout changes. `proto` stays 3.

**What changed.** The stacks of the `ipc` tasks, the event loop and `esp_timer`
grow to 2,048, 3,072 and 4,480 bytes. That takes 3,200 bytes of internal memory.

**Why.** The static worst case of these tasks did not fit the ESP-IDF defaults.

**What the app must do.** Accept the new firmware strings. Nothing else changes.

## Panel BUSY time in the refresh log line (yharby/cli-crowpanel-mem, #297)

**CrowPanel and ePaper-3.97 only. No app change.** Firmware moves to
`idf-crowpanel-parquet-v0.14` and `idf-epaper397-parquet-v0.14`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode or frame layout changes. `proto`
stays 3. The other boards keep their identity.

**What changed.** The serial line `OS DISPLAY refresh=... ok=... ms=...
error=...` gains `busy_ms=<ms>` at the end, the time the panel itself worked.
`refresh=` now names the mode the driver used, before it was the mode asked for.
The CrowPanel now prints this line too.

**Why.** Some full refreshes of the ePaper-3.97 take 2.0 s longer, and the log
could not tell the panel from the firmware.

**What the app must do.** Accept the new firmware strings. Nothing else changes.

## Boot crash of the allocation hook fixed (yharby/cli-heap-hook, #297)

**All four boards need a reflash. No app change.** Firmware moves to
`idf-cores3-parquet-v6.44`, `idf-waveshare-parquet-v2.38`,
`idf-crowpanel-parquet-v0.13` and `idf-epaper397-parquet-v0.13`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode or frame layout changes. `proto`
stays 3.

**What changed.** `DIAG heap` loses `dma_low` and `dma_low_largest`, which came
with `idf-cores3-parquet-v6.41`, `idf-waveshare-parquet-v2.35`,
`idf-crowpanel-parquet-v0.9` and `idf-epaper397-parquet-v0.9`. `dma_min` stays,
it reads at or below the real low.

**Why.** Their value came from code that ran inside the allocations of every
task. In `ipc0`, with a stack of 1,280 bytes, it overflowed the stack and
damaged the heap. The ePaper-3.97 crashed in 4 of 9 starts about 2 s after boot
and then started again by itself. All boards on those images or later have the
same code, and an overflow can also do damage without a crash.

**What the app must do.** Accept the new firmware strings. Nothing else changes.

## Room for more sensors (yharby/cli-column-room, #292)

**All four boards. No app change needed.** Firmware moves to
`idf-cores3-parquet-v6.43`, `idf-waveshare-parquet-v2.37`,
`idf-crowpanel-parquet-v0.12` and `idf-epaper397-parquet-v0.12`. No column,
dictionary digest, template digest, LIVE key, STATUS key, config key or frame
layout changes. `proto` stays 3. Parquet files, Items, `collection.json`,
`README.md` and `AGENTS.md` of today's boards keep the same bytes, except for
the firmware string and what follows from it. The string is in the Parquet
footer, so the checksum of the Parquet file in its Item changes too.

**What changed.**

- A board may have up to 128 columns. The most was 96.
- A STAC File Item sidecar may be up to 435,024 bytes. The most was 426,832.
- The `opensensor` footer JSON may be up to 8,192 bytes. The most was 4,096.
- `collection.json` may be up to 16,384 bytes plus 960 for each allowed column,
  so 139,264 bytes at most. `README.md` and `AGENTS.md` may be up to 24,576.

**Why.** The Waveshare V2 has 88 columns, so one more sensor set did not fit.

**What the app must do.** Accept the new firmware strings. An app with its own
limit on columns, footer or sidecar size must allow the numbers above.

## Display frames of the CrowPanel in PSRAM (yharby/cli-crowpanel-mem, #297)

**CrowPanel and ePaper-3.97 only. No app change.** Firmware moves to
`idf-crowpanel-parquet-v0.11` and `idf-epaper397-parquet-v0.11`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode, frame layout or log line changes.
`proto` stays 3. The other boards keep their identity.

**What changed.** The CrowPanel panel driver keeps its frame in PSRAM and sends
it through one 4,092 byte block of internal memory. Before, it held two frames
of 15,000 bytes there. The ePaper-3.97 driver already worked that way and now
shares the code. Both screens get the same bytes as before.

By estimate the CrowPanel now has about 31,700 bytes of DMA memory free with
upload off, over the 18,432 the upload task needs. So it should no longer stay
in `backoff` with `io` for low memory, as the entry on the upload task below
says. No board has shown this yet.

**Why.** The two frames left too little internal memory for upload (#297).

**What the app must do.** Accept the new firmware strings. Nothing else changes.

## Larger Collection limit, the Waveshare V2 publishes again (yharby/cli-collection-limit, #145)

**All four boards. No app change.** Firmware moves to
`idf-cores3-parquet-v6.42`, `idf-waveshare-parquet-v2.36`,
`idf-crowpanel-parquet-v0.10` and `idf-epaper397-parquet-v0.10`. No column,
dictionary digest, template digest, LIVE key, STATUS key, config key or frame
layout changes. `proto` stays 3.

**What changed.** A board can publish a `collection.json` of up to 98,304
bytes. The limit was 65,536. Only the size limit moves, the text is the same.

**Why.** The Waveshare V2 has 88 columns since `idf-waveshare-parquet-v2.34`
and its Collection takes at least 67 KB. That image refuses to build it, so
the bucket gets no new `collection.json`, `README.md` or `AGENTS.md`. The
device log says `json-overflow` and upload STATUS shows no error. Parquet files
and their Items upload as before.

**What the app must do.** Accept the new firmware strings. An owner of a
Waveshare V2 on that image needs a reflash. The three files are written after
the next file uploads.

## Upload task on demand and the real DMA low (yharby/cli-uploadmem, #297)

**Needs a matched reflash of every board. The app needs the new firmware
strings and one wording change for `io`.** Firmware identities move to
`idf-cores3-parquet-v6.41`, `idf-waveshare-parquet-v2.35`,
`idf-crowpanel-parquet-v0.9` and `idf-epaper397-parquet-v0.9`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, opcode, page layout or frame layout changes. `proto`
stays 3.

**What changed.**

- The upload task runs only while `up.on` is 1 with a complete target, or for
  one `up.test`. It ends after the PUT in flight and gives its 12,288 byte
  internal stack back.
- The task starts only with at least 18,432 bytes of free DMA memory and with
  a free block of 4,096 bytes left after its stack. Below that, page 11 shows `state`
  `backoff`, `err` `io` and `retry_s`. The device tries again after 30 s,
  doubling to 1 h. `up.retry` or a new commit tries at once. An `up.test`
  that cannot start ends with `result` `failed` and `err` `io`, and that result
  stays until a newer test ends. Sampling and
  storage go on.
- `test.state` now reads `running` from the reply to `up.test` until the test
  ends, and a second `up.test` in that time answers `ERROR` 7 `up-test`.
  Before this, page 11 kept the previous test result until the new test ended.
- While no task runs, page 11 changes to `no_target`, `off` or a new
  `collection` value with the reply to the request. A running task finishes
  its step first. After `up.on=0` or `up.forget` inside a PUT, page 11 shows
  `uploading` until that PUT ends, then `off` or `no_target`. A forget or a
  new commit clears `err` and `code` then.
- `DIAG heap` gains `dma_low=<bytes>` and `dma_low_largest=<bytes>` at the end.
  `dma_low` is the lowest total of free internal DMA memory seen after an
  allocation since the logger started. `dma_low_largest` is the largest free
  block, read just after it. `dma_min` stays and keeps its meaning, the sum of the
  minimum of each heap region. The real low lies at or above `dma_min` and
  close to `dma_low`.
- `DIAG tasks` gains `os-upload=<bytes>` at the end, `-1` while the task does
  not run.
- The boot line `UPLOAD task=started stack=12288` becomes `UPLOAD task=ready`.
  `UPLOAD task=started stack=12288` now shows at each start of the task and
  `UPLOAD task=stopped stack_free=<bytes>` at each end. A failed start logs
  `UPLOAD ERROR operation=start reason=<reason> stack=12288
  dma_free=<bytes> dma_largest=<bytes> retry_s=<s>` on one line. `low-memory`
  is less than 18,432 bytes free, `no-room` is no 4,096 byte block left beside
  the stack, `no-task` is no block for the stack and `no-memory` is full
  PSRAM.

- The CrowPanel will stay in `backoff` with `io`. Its display frames leave by
  estimate only 2,000 to 7,000 bytes of DMA memory free. A separate change
  moves them to PSRAM.

**Why.** With upload off the task and its request buffer held about 18 KB of
internal memory on every board. On the ePaper-3.97 only 5,507 bytes were left
at the low of a boot, while `dma_min` printed 3,352.

**What the app must do.**

- Accept the new firmware strings.
- Word `err` `io` as a storage or memory problem on the device, not only as a
  card problem.
- Nothing for the log lines. A reader that splits `key=value` pairs ignores
  keys it does not know.

## SEN63C and SPS30 on the Waveshare V2 (yharby/cli-292, #292)

**Waveshare V2 only. Needs a matched reflash of that board and the matching
app build.** Dictionary `waveshare-sim7670g-telemetry-v10`, digest
`b872d333e2f680b18069dcb0c308d5595f62bf7146a4c7739317551f6ed0e5d8`, template
desc `1e60a35ec77fd9e63cb5e14420ed4a51df71b099b39b6e898e95bdfd891f5028`,
schema `waveshare-sim7670g-telemetry-v7`, `schema_version` 7, 88 columns,
`configuration_id` `waveshare-sim7670g-acquisition-v5`, firmware
`idf-waveshare-parquet-v2.34`. The first 62 columns keep their name, type,
field id, LIVE key and decimals. The other boards change nothing. `proto`
stays 3. No opcode, STATUS key, config key or frame layout changes.

**What changed.**

- Field ids 63 to 71 are the SEN63C, `sen6x_status`, `sen6x_device_status`,
  `pm1_mass_ug_m3`, `pm25_mass_ug_m3`, `pm4_mass_ug_m3`, `pm10_mass_ug_m3`,
  `sen6x_temperature_c`, `sen6x_humidity_percent` and `co2_ppm`.
- Field ids 72 to 76 are its number concentrations, `sen6x_nc05_per_cm3`,
  `sen6x_nc1_per_cm3`, `sen6x_nc25_per_cm3`, `sen6x_nc4_per_cm3` and
  `sen6x_nc10_per_cm3`.
- Field ids 77 to 88 are the SPS30, `sps30_status`, `sps30_device_status`,
  four mass columns, five number columns and
  `sps30_typical_particle_size_um`.
- `sen6x_temperature_c` and `sen6x_humidity_percent` are the columns the
  e-paper boards call `ambient_temperature_c` and
  `relative_humidity_percent`. The PMS5003T already has those two names on
  this board and keeps them. The renamed columns carry the same
  `opensensor:property` as before and no LIVE key.
- `sen6x_device_status` and `sps30_device_status` go null when the board could
  not read them for more than 8 s. The log then has one
  `OS SEN6X status_read=stale` or `OS SPS30 status_read=stale` line, and one
  `status_read=ok` line when it works again. Readings are not affected.
- LIVE gains `sen`, `m1`, `m25`, `m4`, `m10` and `co2`, with the meaning they
  have on the e-paper boards, and two keys no board sent before. `sps` is
  `sps30_status` and `s25` is `sps30_pm25_mass_ug_m3` with one decimal. LIVE
  `t` and `rh` stay the PMS5003T. The widest object grows from 268 to 367
  bytes, under the 480 limit.
- Three columns now share the PM2.5 property, `pm25_atmospheric_ug_m3`,
  `pm25_mass_ug_m3` and `sps30_pm25_mass_ug_m3`, each with its own
  `opensensor:procedure`. PM1, PM10, temperature and humidity repeat the same
  way.
- Both new sensors are optional. An absent one writes status 0 and nulls in
  every other column of its own. `sps30_device_status` is also null on SPS30
  firmware before 2.2, which has no status register.
- The boot lines name the new parts. `OS BOARD` ends its sensor list with
  `optional=SEN63C,SPS30`, `OS GAUGE bus_ready` adds `sen63c`, `sps30` and
  `hz`, and there are new `OS SEN6X` and `OS SPS30` lines.

**Why.** #292 puts three particle sensors side by side on one Thing for
co-location.

**What the app must do.**

- Accept the new dict, desc, schema and firmware strings and bundle the new
  template.
- Accept the LIVE keys `sps` and `s25`. The codes of `sps` are those of `sen`,
  0 missing, 1 warming, 2 stale, 3 sensor-error and 4 valid.
- Never assume one column per property. Tell columns of one property apart by
  `opensensor:procedure` or by title. Taking the first column of a property in
  template order keeps the PMS5003T as the headline reading.
- Show a missing sensor from its status 0, not as an error.

## Sensor drivers from embedded-sensor-codecs v1.2.0 (feat/codecs-1.2.0, #292)

**Needs a matched reflash of every board. The app needs no code change beyond
accepting the new firmware strings.** Firmware identities move to
`idf-cores3-parquet-v6.40`, `idf-waveshare-parquet-v2.33`,
`idf-crowpanel-parquet-v0.8` and `idf-epaper397-parquet-v0.8`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode, frame layout or log line
changes. `proto` stays 3.

**What changed.** Every board builds its sensor drivers from
embedded-sensor-codecs v1.2.0 in place of v1.0.0. The SEN6x, LTR-553 and
MAX17048 drivers decode the same bytes the same way. Each board keeps its
pinned Plantower model, and `pms_length_errors` and `pms_checksum_errors`
count exactly as before, because the parser reads a command answer only
after the firmware sends a command, and no board sends one.

**Why.** #292 moves the boards to the codecs release that adds the SPS30, the
SEN6x family and board renames, which the Waveshare multi-sensor wiring needs.

These identities also cover two changes that landed on main without their
own bump. #298 and #302 changed the logger and upload code and the shared
connectivity sdkconfig defaults, which every board builds, while main still
reported v6.39, v2.32, v0.7 and v0.7. Images built from main after #298 carry
those old strings. #299 changed only host tools, so it changed no image.

**What the app must do.** Accept the new firmware strings. Nothing else
changes.

## Sensor drivers from embedded-sensor-codecs v1.0.0 (feat/use-embedded-sensor-codecs, #17)

**Needs a matched reflash of every board. The app needs no code change beyond
accepting the new firmware strings.** Firmware identities move to
`idf-cores3-parquet-v6.39`, `idf-waveshare-parquet-v2.32`,
`idf-crowpanel-parquet-v0.7` and `idf-epaper397-parquet-v0.7`. No column,
field id, LIVE key, STATUS key, config key, decimals, dictionary, digest,
schema string, template, footer key, opcode, frame layout or log line
changes. `proto` stays 3.

**What changed.**

- The SEN6x, LTR-553 and MAX17048 drivers, the Plantower frame parser and
  warm-up rule and the board-neutral half of the sensor module contract moved
  out of `firmware/common/sensors/src` and `os_sensor_module.h` into
  [walkthru-earth/embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs)
  v1.0.0 (commit `a850abb515e508a14a368503066810eaad2e5ab1`). Every board
  fetches it as a git component and records the commit in its
  `dependencies.lock`.
- The drivers decode the same bytes the same way. The library API takes
  `std::span` bus callbacks and returns `std::optional` and `std::expected`
  results, and the board code was adapted to it. Two new Plantower cases (a bad
  length word on a fresh header, and two bad headers after a cut frame) pass
  on both the old firmware parser and the library. Rows, `pms_status` and
  every log line keep their meaning.

**Why.** Owner decision of 2026-12-18 (#17). The drivers are board neutral and
now live in their own CC-BY-4.0 repository that other projects can pin.

**What the app must do.** Accept the new firmware strings.

## One mirror name rule for page 11, up.commit and the Collection (fix/mirror-trim-287, #287)

**Config rule and page 11 value.** Needs a reflash of every board with the
matched app build. No column, field id, LIVE key, STATUS key, decimals,
dictionary, digest, schema string, template, footer, opcode, page layout,
log line or frame layout changes, and no firmware identity string moves.
`proto` stays 3.

**What changed.**

- The board decides whether `up.host_name` names the owner
  (`owner.provider`) with one rule in all three places, the page 11
  `collection` reason, the `up.commit` check of an empty `up.source_url`
  and the Thing Collection builder. Both names are trimmed as JavaScript
  `String.prototype.trim()` trims, every ECMAScript WhiteSpace and
  LineTerminator (TAB, LF, VT, FF, CR, space, U+00A0, U+1680, U+2000 to
  U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 and U+FEFF), then compared
  with only ASCII letters case folded. Bytes past ASCII must match exactly.
  This is the rule the builder already used. The trim is the stac-opensensor
  `canonical.mjs` trim. Its `toLowerCase()` also folds letters past ASCII,
  so an owner `É` and a host `é` are a mirror on the board and not in the
  script, and the board asks for an `up.source_url` the script would not
  need.
- Page 11 and `up.commit` used to trim only space and tab. A host name that
  equals the owner name but for a leading or trailing U+3000, U+00A0,
  U+FEFF, U+2028 or another such space, with no `up.source_url`, used to get
  `ERROR` 12 `detail="up.source_url"` at commit and page 11
  `"collection":"no_source_url"`, while the builder would have treated it as
  the owner. That commit is now accepted, and page 11 says `"ok"`, and the
  Collection gets no `via` link. Names that were the owner or a mirror under
  the old rule keep their answer, apart from these.
- Why. The gate and the builder disagreed, so a board could skip a
  Collection the contract allows (#287, found in the review of mobile #405).

**What the app must do.**

- Use one comparison for both its `NO_SOURCE_URL` refusal before
  `up.commit` and its `via` link preview, JavaScript `trim()` of both names
  and an ASCII only case fold, as above. Drop the space and tab only trim.
  Kotlin `String.trim()` trims `Char.isWhitespace()`, which is not the
  ECMAScript set (it trims U+001C to U+001F and keeps U+FEFF),
  so trim with the explicit list above.

## CA body rule and resubscribe during an upload draft (fix/upload-review-285, #285)

**Config rule and doc.** Needs a reflash of every board with the matched app
build. No column, field id, LIVE key, STATUS key, decimals, dictionary,
digest, schema string, template, footer, opcode, page layout, log line or
frame layout changes, and no firmware identity string moves. `proto` stays 3.

**What changed.**

- `up.commit` now checks each `CERTIFICATE` body of `up.ca` exactly as the
  pinned mbedtls `mbedtls_base64_decode` reads it for the TLS client
  (`tf-psa-crypto/utilities/base64.c`, Mbed TLS 4.1.1 in ESP-IDF 6.1.1).
  Lines end in LF or CRLF, and spaces may stand only right before a line end
  or at the end of the body, so a line of only spaces is a line end. A body
  with a tab, a bare CR or a space followed by base64 data on its line used
  to be stored and then failed in the TLS
  client at upload. It now answers `ERROR` 12 `detail="up.ca"` and nothing
  changes. A body whose last group has nonzero bits below the last byte used
  to be refused and is now stored, as mbedtls reads it. See the `up.ca` row
  of [Upload target](ble-sync-protocol.md#upload-target).
- The doc now says that turning `response` notifications off and on again
  on the same BLE link starts a new connection generation for the `up.`
  keys too. This is how the board already behaved. A request the board has
  not judged yet then counts as not authenticated, so a secret in it is
  refused with `ERROR` 13 `detail="ble-auth"`, its reply never arrives, and
  the draft of the old generation is dropped with its secrets. A request the
  board judged before the resubscribe may have taken effect, a commit
  among them, and its reply is lost too.

**What the app must do.**

- Apply the same body rule in its CA check before it sends `up.ca`, so the
  owner sees the problem on the phone and not as `ERROR` 12 after the last
  `up.ca.add`.
- After it subscribes to `response` again, read page 8. When its `gen` shows
  that a commit in flight landed, the target is saved. Otherwise send the
  draft again from its first key, secrets included. Do not wait for the reply
  to a request sent before the resubscribe.

## Upload target keys, pages 8 to 12 and upload on every board (feat/upload-config-144, #144)

**Config keys, pages and log lines.** Needs a reflash of every board with the
matched app build (mobile #385). No column, field id, LIVE key, STATUS key,
decimals, dictionary, digest, schema string, template, footer, opcode or
frame layout changes, and no firmware identity string moves. `proto` stays 3.

**What changed.**

- Every board builds with `CONFIG_OS_UPLOAD_ENABLE`, so GET_CONFIG pages 8
  to 12 now answer `CONFIG` exactly as
  [Upload target](ble-sync-protocol.md#upload-target) sets them. With no
  target page 8 is
  `{"up":{"on":0,"kind":null,"complete":0,"draft":0,"gen":0,"create_only":"auto","ca_set":0,"ca_sha256":""}}`
  and pages 9, 10 and 12 hold empty strings. A build without the upload
  layer still answers page 8 with `ERROR` 1 `detail="page"`.
- `SET_CONFIG` takes the `up.` keys with the request shapes, the draft,
  `up.commit` and the `.add` split. A good request answers `CONFIG` page 0,
  like any other `SET_CONFIG`, so read pages 8 to 12 after it. Refusals use
  the doc's details, `ERROR` 12 with a key name or `up-mixed`, `up-shape`,
  `up-no-draft`, `nvs`, `ERROR` 7 `up-draft` or `up-test`, and `ERROR` 13
  `ble-only` or `ble-auth` for a secret off an authenticated BLE link. An
  empty `up.s3.key_id`, `up.s3.secret` or `up.sc.key` answers `ERROR` 12
  with that key. `up.s3.region` takes 1 to 32 bytes and refuses empty, and
  `up.s3.secret` takes 8 to 128 bytes.
- The serial console takes the non secret `up.` keys and actions through the
  same parser and refuses a secret with `ble-only`.
- Each destination keeps its own ledger on the card under
  `upload/ledger/<8 hex id>/`. A commit to another bucket, product,
  container, endpoint or prefix uploads the whole archive again before its
  first Thing Collection, see
  [Ledger and destination](ble-sync-protocol.md#ledger-and-destination).
  Nothing on the wire shows the id.
- NVS `osup/ext` moves to version 2, 57 bytes with the ledger id. An older
  record reads as absent and is rebuilt from the ledger.
- A commit over LAN, serial or an unauthenticated BLE link that changes
  `up.endpoint` of an `s3` `generic` target erases the stored key id and
  secret (lead decision 2026-12-17). Page 8 then shows `complete` 0,
  `key_id_set` 0 and `secret_set` 0 with a new `gen`, `on` keeps its value
  and page 11 shows `stopped` with `err` `config`. `up.on=1` in that request
  answers `ERROR` 12 `up.on`. Over authenticated BLE the keys stay.
- Sending the same commit again after a slot failed one read now also
  reaches the uploader with no reboot. `gen` stays, and page 11 leaves
  `stopped` `err` `config` on the next step, at once after `up.retry`.
- `up.forget` answers `ERROR` 12 `nvs` while the flash volume is not
  mounted, as the CA file may still be there. The target is gone anyway
  (page 8 `kind` null), send `up.forget` again later.
- New boot line `UPLOAD config gen=<n> on=<0|1> complete=<0|1>`. The boot
  line `UPLOAD task=started stack=12288` now shows on every board. Treat
  both as text for humans.

**Why.** #144 lets the owner pick the upload target in the app (decision
record 0006), and the owner made upload mandatory on every board on
2026-12-17.

**What the app must do.**

- Show the Cloud upload screen, since page 8 now answers `CONFIG` on every
  board.
- Send secrets only over an authenticated BLE link, and treat `ERROR` 13 as
  "connect over BLE and pair". Expect a full backfill after the owner moves
  the target, and show page 11 `queued` for it.
- After a generic endpoint change over LAN, read page 8 and ask the owner
  for the key id and secret over BLE when `complete` is 0.

## Upload engine and the upload_stopped notice (feat/upload-engine-144, #144, #145)

**STATUS notice bit and log lines.** Needs a
reflash of every board with the matched app build. No column, field id, LIVE
key, decimals, dictionary, digest, schema string, template, footer or
firmware identity changes. `proto` stays 3. GET_CONFIG page 8 still answers `ERROR` 1
`detail="page"` and `up.` keys still answer `ERROR` 12, the config side
lands in a later #144 PR.

**What changed.**

- STATUS `nt` gains bit 6 `upload_stopped`. It is raised while the uploader
  is in page 11 state `stopped` and waits for the owner, a new target commit
  or `up.retry`. It has the lowest priority, the order is now bit 5, 0, 1,
  3, 2, 4, 6. Its English line is "Upload stopped, fix it in the OpenSensor
  app". The e-paper boards show "No upload" in the header and the line on
  the status page, in English or Egyptian Arabic ("الرفع واقف" and
  "الرفع واقف، صلحه من تطبيق OpenSensor"). The CoreS3 shows the line in its
  footer. `PARQUET NOTICE bits=<n> top=upload_stopped` logs the change. No
  board raises it yet, because no board stores a target.
- New boot line `UPLOAD task=off reason=disabled` in the serial log and
  `LOG_TAIL`, on every board while `CONFIG_OS_UPLOAD_ENABLE` is off. An
  image with it on logs `UPLOAD task=started stack=12288`, then
  `UPLOAD state=<page 11 state> err=<class> http=<n> queued=<n> done=<n>`
  on each state change. `UPLOAD ERROR operation=...` lines carry no secret,
  SAS or URL. Treat all of them as text for humans.
- New NVS key `osup/ext`, a 49 byte record of the time and space extent of
  the uploaded File Items, so the Thing Collection survives a reboot. It is
  written only after an Item upload. Nothing on the wire shows it.

**Why.** #144 runs the uploader on its own task with the storage worker as
the only file owner, and #145 needs the uploaded extent to build the Thing
Collection. The owner asked that a stopped upload shows on the device and
the phone without opening page 11.

**What the app must do.**

- Treat `nt` bit 6 as a known notice. Show its line as the lowest priority
  banner, below every other raised bit, with a link to the Cloud upload
  screen once that screen exists. It is not a storage fault, every row is
  still on the card.
- Do not parse `UPLOAD` lines from `LOG_TAIL`. Page 11 is the status API.

## STAC File Item parent is the month Catalog (feat/stac-7af9be2-builders, #144)

**Sidecar bytes change, needs app update and a matched reflash of every
board.** No column, field id, LIVE key, STATUS key, config key, footer key,
template, `dict`, `desc`, schema string or `proto` changes. The extension and
profile URLs stay `/v0.1.0/` (stac-opensensor OD-2026-12-17-2).

**What changed.**

- The STAC File Item a board writes beside each finalized Parquet file
  follows stac-opensensor commit
  `dbcc4a41050c13460b0f7c129f6e66f6e74c52be`, moving from `204365f9`.
- Its `parent` link is `../catalog.json`, the month Catalog, instead of
  `../../../collection.json`. The `root` and `collection` links do not change.
- The data asset gains `"title": "Parquet data file"` and
  `"description": "One rotation window of the Thing samples, one row per
  sample, with a native GEOMETRY point column."`, after `roles` and before
  `file:size`. No other key, value or key order changes.
- Sidecars written before this change are never rewritten. They keep
  `../../../collection.json` and no data `title` or `description`. The
  `parent` href is how the app tells the two Item shapes apart
  (stac-opensensor PROFILE.md "File Item forms").
- No firmware identity string moves in this change, the next release image
  carries it.

**Why.** The bucket is a Portolan catalog. A catalog host writes a month
Catalog beside the day folders and lists an `item` link to each Item, so the
Item names that Catalog as its parent.

**What the app must do.** The card and the phone archive hold no month
Catalog, so the new `parent` dangles there. Never resolve `parent` on a
local copy, read sidecars by path as today. When the app rebuilds an Item to
check a sidecar, pick the form by the `parent` href. With `../catalog.json`
use the dbcc4a41 `buildItem`. With `../../../collection.json` use the same
Item without the data `title` and `description` and with that parent, which
equals the earlier `buildItem`. Upload both forms unchanged.

## Salted device_id, mDNS thash, PIN checked serial commands and factory reset (fix/privacy-170-171-172, #170, #171, #172)

**Identity, discovery and serial changes.** Needs a reflash of every board
with the matched app build. No column, field id, LIVE key, STATUS key, config
key, frame layout, opcode, error code or `proto` changes. Proto stays 3.

| Board | Firmware | Dictionary | `dict` | `desc` |
| --- | --- | --- | --- | --- |
| M5Stack CoreS3 | `idf-cores3-parquet-v6.38` | `cores3-telemetry-v9` | `336d7e6c887e32ec5f6c8daf707883a3da584868dae01a9ce310f8745fe50309` | `621353313c10c6aaa7242bb9b67cc10b578a7635956a012a4f8fcdb46cf8d319` |
| Waveshare SIM7670G | `idf-waveshare-parquet-v2.31` | `waveshare-sim7670g-telemetry-v9` | `c99e8c9551568c4e98dd47663b98cec4f3b25c856aa94b5d8dd878bd6a655d40` | `4a5c4c3c0d337a3ab2797cb4d86cc2f54244b9c83a3a676df5fc1dcbe9363a3b` |
| CrowPanel e-paper | `idf-crowpanel-parquet-v0.6` | `crowpanel-epaper-telemetry-v2` | `c0d0e077186369e6bb68ec598748a538f3d781012cb101ff1d73423ebdd19243` | `838a4e0627abc976a774a7d06a390b42e3d08ab008a2804f09a7959c2c71ecca` |
| Waveshare ePaper-3.97 | `idf-epaper397-parquet-v0.6` | `waveshare-epaper-397-telemetry-v2` | `ebe7a1c200fb2e94d94df6dd6bb1bde8a6633fa6efe34b48e2d833de8bb727db` | `8957ac81d169e66bed8e7e4b82b09374aa1d9ca447165d87d9cdacadaaf0f0dd` |

The schema strings stay. Only the field table comments move `dict`, so the
LIVE keys, decimals and columns are those of the previous dictionary. Each
`desc` moves with its template, see [templates](templates/README.md).

**What changed.**

- `device_id` (field 2, the footer `thing.device_id`, `info` and `HELLO`
  `dev`) is no longer the factory Wi-Fi MAC. It is the first six bytes of
  SHA-256 over `opensensor-device-id-v1`, a 16 byte random salt the device
  stores once in NVS `parquet/devsalt`, and the MAC, as 12 lowercase hex
  digits. It is stable across reboots and reflashes and changes only with a
  factory reset. The first boot of this firmware makes the salt, so every
  board gets a new `device_id`.
- The BLE name `OS-xxxx` and the mDNS host `os-xxxx.local` use the last four
  hex digits of the new `device_id`, so both change once on the first boot of
  this firmware. The BLE public address is still the factory address.
- The `_ossync._tcp` TXT record now holds `proto`, `thash` and `fw`. `thing`
  and `dev` are gone. `thash` is the first eight lowercase hex digits of
  SHA-256 over `opensensor-mdns-thing-v1` and the Thing id.
- Serial `parquet erase-archive <pin>`, `parquet factory-reset <pin>` and
  `parquet config-hex <pin> <hex>` need the six digit device PIN. The old
  `parquet erase-archive CONFIRM` is refused. Three wrong or malformed PINs in
  a row start a lockout of 30 s that doubles per further failure up to
  15 min. A refusal logs `OS PIN ok=0 command=<verb> reason=malformed|wrong|locked
  failures=N retry_after_s=N`, or `OS PIN ok=0 reason=unknown-command|missing-argument|extra-argument`,
  and never the digits.
- New `parquet factory-reset <pin>`. It erases NVS `oscfg` (Wi-Fi, PIN, LAN
  token, owner and setup records), `osup` (upload target) and `nvs.net80211`
  (the Wi-Fi driver's own store), removes the CA files in `/flash/osup/`,
  clears the BLE bonds (through the host, or in NVS `nimble_bond` when BLE is
  not running), gives a new Thing id and a new `device_id`, keeps every
  archive and finalized Parquet file, logs
  `OS FACTORY_RESET ok=0|1 bonds=cleared|erased|busy|timeout|error
  settings=erased|config|upload|wifi ca=none|removed|error
  thing=renewed|<stage> device=renewed|<stage> file=closed|partial reboot=1`
  and reboots into first boot setup. `ok=1` needs every step but the file.
- The PIN lockout count is kept over a reset only when RTC memory keeps it.
  That is unproven on boards whose USB bridge pulls EN, until bench step 3 of
  #277 passes. The app must not promise the owner that a lockout outlasts a
  reset.
- `parquet wifi-profile` answers `OS WIFI_PROFILE ERROR reason=disabled` on
  every shipped image. The PSK readback needs an owner build with
  `CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE=y`.
- A `SET_CONFIG` that arrives while an earlier one still waits for the
  storage worker gets the full queue refusal, the same `ERROR` the app already
  handles for a busy queue.
- New boot fault line `PARQUET ERROR operation=device-identity stage=open|read|write|format|hash|mac
  error=N logging=false`. Logging stays off for that boot.

**Why.** #170, #171 and #172 under the owner decisions of 2026-12-17. A
published file named the factory MAC, the LAN saw the Thing id and the MAC,
anyone with the cable could print the Wi-Fi password or erase the archive, and
secrets stayed in the FreeRTOS queue storage after use.

**What the app must do.**

- Forget any `device_id` or `dev` it keyed on and use the new value. Never
  derive a MAC from `device_id`. Files made before this firmware keep the old
  MAC based value, and their `thing_id` still ties them to the Thing.
- Match LAN devices by computing `thash` from each known Thing id, then
  confirm the Thing id from `HELLO` after the token. Do not read `thing` or
  `dev` from TXT. The hash input is `opensensor-mdns-thing-v1` followed by
  the exact `info` `thing` string as ASCII, with no prefix and no NUL.
  Goldens: `fixture` gives `bb8d19f2`, and
  `0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0` gives `7f346482`.
- Re-pin `dev` only over a bonded BLE link, and only when the Thing id is
  unchanged and `fw` changed, as on the first boot of this firmware. A
  changed `dev` under the same `fw`, or one seen over LAN only, is not a
  reason to re-pin.
- Expect the BLE name and the mDNS host to change once. Keep matching by
  Thing id and the bond, not by name.
- After a factory reset the Thing id, `device_id`, PIN and token are new and
  the bond is gone. Treat the device as a new Thing to pair and set up.
  Files it wrote before the reset stay under `thing=<old>/` with the old
  Thing id and are never moved or relabelled. Only files written after the
  reset go under `thing=<new>/`.

## LAN OTA refuses an older image (fix/40-ota-downgrade, #40)

**Behaviour and error details, no frame change.** Needs a reflash of every
board with the matched app build. No column, field id, LIVE key, STATUS key,
config key, frame layout, opcode, error code, disconnect code, dictionary or
digest changes. Proto stays 3.

**What changed.**

- LAN OTA now has a version rule. The device reads the image's app version
  (`esp_app_desc_t::version`) and the running app's. Both are
  `git describe --always --tags --dirty` output. A build of a tag holds the
  tag, such as `v1.2.0`, ordered as Semantic Versioning 2.0.0 with an
  optional leading `v`. A build N commits after a tag holds
  `v1.2.0-N-g<hash>`, ranked above the tag and by N, so `v1.2.0` <
  `v1.2.0-1-gabc1234` < `v1.2.0-3-gdef5678` < `v1.2.1-rc.1` < `v1.2.1`. The
  hash and a trailing `-dirty` do not count, so the same N ranks equal.
- An older image answers `ERROR` 18 `detail="downgrade"`. It comes on the
  first `OTA_WRITE`, before any byte reaches flash, or at `OTA_END` when the
  copy read from the slot says so. The upload is aborted and the phase is
  `idle`, as for any other `ERROR` 18. An equal version is still accepted.
- An image version that does not parse answers `ERROR` 18
  `detail="version"`, also on the first `OTA_WRITE` or at `OTA_END`.
- A board whose running version does not parse (a build of an untagged
  commit, which holds a bare commit hash, as every board runs today) has the
  rule off and takes any image that passes the other checks. It logs
  `OTA VERSION rule=off reason=running-untagged` after `OTA BEGIN`. The
  `OTA READY` line gains `version_rule=on` or `version_rule=off`.
- The serial and LOG_TAIL line `OTA ERROR op= reason=` can now carry
  `reason=downgrade` or `reason=version`.
- `ERROR` 8 `detail="flash"` can now also come at `OTA_END` when the app
  description in the slot cannot be read back.

**Why.** #40. A token holder, or a phone holding an old file, could push an
older image and silently undo fixes. Images are not signed, so this stops a
mistaken downgrade, not a deliberate one with a forged version string.

**What the app must do.** Keep `IMAGE_REJECTED(18)` as a rejected image and
add the two details. `downgrade` reads as "this firmware is older than the
one on the device". `version` reads as "this file has no release version".
Neither is worth a retry with the same file. When the app reads the device
log it may show `version_rule=off` as "the device runs an untagged build, so
any version is accepted".
Before a push the app may read the image version from bytes 48 to 79 of the
`.bin` (NUL padded ASCII) to show it, but the device decides.

## Insecure BLE link deadline, bounded bond clear, one LAN handshake per address (fix/258-connectivity, #258)

**Behaviour and log lines, no app code change.** Needs a reflash of every
board with the matched app build. No column, field id, LIVE key, STATUS key,
config key, frame layout, opcode, error code, disconnect code, version,
dictionary or digest changes. Proto stays 3.

**What changed.**

- A BLE link that is still not secure at its deadline is closed. It must be
  encrypted, and authenticated in the passkey modes, within 30 s of
  connecting, or within 60 s after the passkey was shown, and never stays
  insecure past 120 s from connect. The close uses the existing reason
  `handshake-timeout` (2), so `DIAG` events, the `dr` STATUS key and the
  reason counters can now show code 2 on the BLE link, where before it was
  LAN only. A new serial and LOG_TAIL line `BLE AUTH result=timeout
  action=disconnect waited_ms=N passkey=0|1`, once per link, comes before
  `BLE DISCONNECT reason=handshake-timeout`.
- `ble.clear_bonds=1` waits at most 5 s for the NimBLE host to take the
  request and 5 s more for it to finish. On a timeout the new line
  `BLE ERROR operation=clear-bonds waited_ms=5000 state=busy|queued` is
  logged and `SET_CONFIG` still answers `CONFIG`. After `state=queued` the
  clear runs later. After `state=busy` nothing was queued, so send it again.
  Then `ble.bonds` in that `CONFIG` can still count the old bonds.
- A second LAN connect from an address whose earlier connection has not sent
  its token yet is refused with `ERROR` op=0 code 7
  `detail="handshake-pending"`, then BYE `sessions-full` (4), even with a
  free slot. A full pool keeps `detail="sessions-full"`. The serial line is
  `LAN REFUSE peer=<ip> reason=handshake-pending`.

**Why.** #258 review. A stranger in radio range could connect without
pairing and keep the only BLE link, so the owner could not pair or read the
token. A stalled NimBLE host could hold the storage worker in the bond clear
until the 60 s watchdog reset the board. One LAN host could fill all three
slots with handshakes that never send a token.

**What the app must do.** Nothing in the code. Show `handshake-timeout` on a
BLE event as "the phone did not finish pairing in time" rather than as a LAN
only reason. Pair as soon as the link is up, which the app already does. On
LAN, treat `handshake-pending` like any busy refusal and retry after the
earlier connection ends, and do not open a second socket to the same device
before the first one has its `HELLO`.

## Cloud upload to any object storage (docs/upload-contract, decision 0006)

**Contract only. No firmware behaviour changes yet.** No identity, column,
field id, LIVE key, dictionary, digest, schema string or `proto` moves in
this change. The firmware PRs under #144 build it, each with its own entry
and firmware identities. Build the app side now against
[Upload target](ble-sync-protocol.md#upload-target). Until a board runs that
firmware, `GET_CONFIG` page 8 answers `ERROR` 1 `detail="page"` and every
`up.` key answers `ERROR` 12 `detail="unknown-key"`. Show the Cloud upload
screen only when page 8 answers `CONFIG`.

**What changed.**

- A Thing will upload its own finalized Parquet files, their STAC File Items
  and its Thing Collection straight to one object store over Wi-Fi, as soon
  as each file is ready. Targets are `s3` (any S3 compatible store), source.coop
  and Azure Blob with a container SAS.
- New `SET_CONFIG` keys under `up.`, written into a draft and saved with
  `up.commit`, plus the actions `up.on`, `up.discard`, `up.forget`,
  `up.test` and `up.retry`. New `GET_CONFIG` pages 8 (target), 9 (endpoint),
  10 (prefix and source URL), 11 (status and test result) and 12 (data host).
- Each request has one of four fixed shapes and is all or nothing, see
  [request shapes](ble-sync-protocol.md#request-shapes).
- New ERROR details `up-mixed`, `up-shape`, `ble-auth`, `up-draft`,
  `up-no-draft`, `up-test` and each `up.` key name. `nvs` now covers upload
  saves too.
- The target fields and the Collection glob and `storage:schemes` follow the
  stac-opensensor profile at `7af9be2e`. The device writes a Collection only
  when `owner.provider` is set, and a mirror (a data host other than the
  owner) also needs `up.source_url`.
- Secrets (access key id, secret key, `sck_` key, SAS) are
  accepted only over a bonded BLE link in pairing mode `random` or `fixed`,
  and never read back.

**Why.** The owner made upload mandatory on 2026-12-17 (#81, #144, #261),
to any object storage on premises or in the cloud, set only from the app.

**What the app must do.**

- **Per device Cloud upload screen** in that device's settings, never a
  global one. It reads pages 8 to 12 and shows the target, `on`, `complete`,
  the `*_set` flags (as "saved", never the value), the SAS expiry from
  `az.se`, and the status from page 11 (`state`, `collection`, `err`, `code`,
  `queued`, `done`, `kib`, `last_ok`, `last_err`). Poll page 11 at most every 2 s
  while the screen is open.
- **Provider presets** prefill these fields and leave the rest to the owner.
  The owner can edit every prefilled value.

  | Preset | `up.kind`, `up.s3.flavor` | `up.endpoint` | `up.s3.region` | `up.s3.style` | `up.create_only` |
  | --- | --- | --- | --- | --- | --- |
  | AWS S3 | `s3`, `aws` | none, the device uses `s3.<region>.amazonaws.com` | owner picks | `virtual`, or `path` when the bucket has a `.` | `auto` |
  | Cloudflare R2 | `s3`, `generic` | `https://<account id>.r2.cloudflarestorage.com`, with `.eu` or `.fedramp` before `.r2` for those jurisdictions | `auto` | `path` | `auto` |
  | Backblaze B2 | `s3`, `generic` | `https://s3.<region>.backblazeb2.com` | owner picks, such as `us-west-004` | `path` | `off` |
  | Wasabi | `s3`, `generic` | `https://s3.<region>.wasabisys.com` | owner picks | `path` | `auto` |
  | DigitalOcean Spaces | `s3`, `generic` | `https://<region>.digitaloceanspaces.com` | owner picks, such as `fra1` | `path` | `auto` |
  | Hetzner | `s3`, `generic` | `https://<location>.your-objectstorage.com` | `fsn1`, `nbg1` or `hel1` | `virtual` | `auto` |
  | MinIO | `s3`, `generic` | owner URL | `us-east-1` | `path` | `auto` |
  | Ceph RGW | `s3`, `generic` | owner URL | `default` | `path` | `auto` |
  | Garage | `s3`, `generic` | owner URL | `garage` | `path` | `off` |
  | SeaweedFS | `s3`, `generic` | owner URL | `us-east-1` | `path` | `auto` |
  | RustFS | `s3`, `generic` | owner URL | `us-east-1` | `path` | `auto` |
  | Google Cloud Storage (HMAC) | `s3`, `gcs` | none, the device uses `storage.googleapis.com` | `auto` | `path` | `auto` |
  | Azure Blob (SAS) | `azure_sas` | none, built from the account | none | none | `auto` |
  | source.coop | `sourcecoop` | none | none | none | `auto` |

  For an owner URL of type `http://`, offer `up.s3.http_lan` only when the
  host is a private IPv4 literal, and say the link is not encrypted. For a
  store that serves only virtual host style, type the endpoint without the
  bucket and set `up.s3.style=virtual`. The device then publishes the
  profile's `{bucket}.` platform form.
- **Data host and source URL.** Ask who runs the bucket. When it is the
  owner, leave `up.host_name` empty, and make sure `owner.provider` and
  `owner.url` are set, or page 11 shows `collection` `no_provider` or
  `no_host_url` and no Collection is published. Otherwise send the host name
  and its https link as `up.host_name` and `up.host_url`, which the commit
  requires together, and ask for `up.source_url`, an https page about the
  Thing, which the commit requires for a mirror.
- **Kind and flavour.** Put `up.kind` first and `up.s3.flavor` second in a
  request. Changing either resets every kind and flavour field to its
  default and drops the stored secrets and CA at commit, so after a provider
  change send the whole target again, secrets included. A key that the
  current kind or flavour does not use answers `ERROR` 12 with that key, so
  show only the preset's fields.
- **Secrets only over BLE.** Show the secret fields only on a BLE link that
  is bonded in pairing mode `random` or `fixed`. Over LAN, show them disabled
  with a line that says to connect over Bluetooth. Keep each secret in memory
  only, send it, then zero the buffer. Never store, sync, back up, log, copy
  to the clipboard or include it in a crash report. Use a secure screen that
  blocks screenshots and screen recording. Send `up.az.sas` and `up.ca`
  in 256 byte parts with `.add`, one part per request. A refused
  part changes nothing, so resend it or restart the value.
- **Key id.** Refuse a `up.s3.key_id` with `/` or `,` before sending it. The
  device answers `ERROR` 12 for either byte, since no store could parse the
  signed request.
- **Order.** Send Draft requests (non secret keys first), then a Commit
  request with the secrets and `up.commit=1`, read pages 8 to 12, run
  `up.test=1` and poll page 11 until `test.state` is `done`, then ask for
  consent and send `up.on=1`. A failed request changes nothing, the draft
  included. On `ERROR` 12 from a Commit request highlight the field named by
  `detail` and resend that whole request after the fix. On `ERROR` 7
  `up-draft` say another phone or session is editing.
- **Test result.** Show `ok`, or the failing step with a plain reason per
  `err`. When `create_only` is `rejected`, say the store refuses the create
  only header and offer to commit `up.create_only=off`. When `create_only` is `ignored` or `off`, say the store cannot refuse
  an overwrite, so a retried file is written again with the same bytes. When
  `overwrite` is `denied`, say the Collection cannot be updated and the key
  needs overwrite rights.
- **Consent before `up.on=1`.** Off by default per device. One confirmation
  lists what the device will upload, every 10 s row of the Parquet files,
  the H3 res 8 cell, the Thing UUID in object paths and Items, the footer
  fields including `device_id` (the factory MAC until #172 lands), the sensor
  serial, and the owner title, provider, URL and description. It says the
  data is labelled CC BY 4.0 and that a public bucket cannot be taken back.
  "Stop uploading" sends `up.on=0`. "Remove target" sends `up.forget=1` and
  says the owner should also revoke the key at the provider.
- **Boundary change.** The phone now carries write credentials for a moment
  on their way to the board. This replaces the rule in
  `devices-and-discovery.md` that the phone never holds source.coop write
  credentials. Update the mobile docs, `PublishGate` and `UploadConsent` to
  match.
- **Provider help.** Link each preset to its section of
  [upload providers](upload-providers.md), which shows the owner how to make a
  least privilege key.

## Battery stop, CoreS3 power line and charge current (fix/power-reporting, #199, #167)

**STATUS notice bit, footer config and serial lines.** Needs a reflash of
every board and a matched app build. Firmware identities move to
`idf-cores3-parquet-v6.37`, `idf-waveshare-parquet-v2.30`,
`idf-crowpanel-parquet-v0.5` and `idf-epaper397-parquet-v0.5`. Configuration
ids move to `cores3-acquisition-v8`, `waveshare-sim7670g-acquisition-v4` and
`waveshare-epaper-397-acquisition-v2`. No column, field id, LIVE key,
decimals, dictionary, digest or schema string changes.

**What changed.**

- A critical battery on no external power now stops recording, after the
  existing close of the open file. Rows are still sent on LIVE and STATUS but
  are not stored, held or counted in `drop`. Recording resumes when the cell
  reads ok again or external power returns. CoreS3 and the ePaper-3.97 now
  run the battery classifier from their PMIC, with VBUS good as external
  power. Waveshare V2 already did, from the MAX17048 voltage only. The
  CrowPanel has no battery gauge and never stops.
- STATUS `nt` gains bit 5 `battery_low`, which outranks every other bit.
  Bit 4 is `flash_fallback` from #216, see the entry below. Priority is now
  bit 5, 0, 1, 3, 2, 4. The widest STATUS stays within 480 bytes.
- The logging state text reads `battery low` during the stop.
- The footer `acquisition.config` of CoreS3 and the ePaper-3.97 gains a
  `battery_health` object like Waveshare V2's, and CoreS3 adds
  `charge_current_ma` 200. `battery_health.critical_action` is now
  `finalize-and-pause-until-recovery` on all three, where Waveshare V2 said
  `finalize-open-file-once`.
- Serial lines. `POWER STATE ... action=resume` ends a stop. `PARQUET ROW ...
  state=battery` marks a row not stored. The CoreS3 boot `DIAG power` line
  prints `battery_current_ma=null` always and takes `charging` from the same
  checked read as the `charging_status` column, so a failed read shows
  `unknown`. A new CoreS3 boot line `DIAG charger register=0x62
  before_ma=<n|null> after_ma=<n|null> target_ma=200 applied=<bool>` records
  the charge current write.

**Why.** Issue #167 asks that a dying cell never leaves a file open or keeps
writing, and #199 that the CoreS3 DIAG line and device page stop showing
library values after a failed PMIC read.

**What the app must do.**

- Show `battery_low` as the top banner with the board line "Battery low,
  not recording, connect power". Expect no new rows while it is raised.
- Accept the new configuration ids and the `battery_health` object on
  CoreS3 and the ePaper-3.97 footers, and the new `critical_action` text.
- A log parser that reads `battery_current_ma` must accept `null`.

## Flash fallback notice and serial export off LOG_TAIL (fix/logger-hardening, #216, #258)

**STATUS notice bit and LOG_TAIL content.** Needs a reflash of every board
and a matched app build. No STATUS key, column, field id, LIVE key, decimals,
dictionary, digest, schema string or firmware identity changes. The widest
STATUS stays 478 of 480 bytes, since `nt` was already sized for a full u16.

**What changed.**

- STATUS `nt` gains bit 4 `flash_fallback`. It is raised while new rows go
  to the internal flash volume because the card cannot take them (decision
  record 0004). Bit 1 `storage_stopped` stays clear then, as before, and the
  two never rise together. Priority is now bit 0, 1, 3, 2, 4, so every other
  notice outranks it. Its English line is "Saving to internal memory, check
  the storage card". The e-paper boards show "Memory only" in the header and
  the line on the status page, in English or Egyptian Arabic. The CoreS3
  shows the line in its footer. `PARQUET NOTICE bits=<n> top=flash_fallback`
  logs the change.
- The serial `parquet get` export now writes its `PARQUET DATA offset=...
  hex=...` lines to the physical console only. They no longer enter the log
  ring, so BLE and LAN `LOG_TAIL` stop returning hex encoded archive bytes.
  `PARQUET DATA BEGIN` and `PARQUET DATA END` still appear in `LOG_TAIL`.
  The serial bytes are unchanged, `tools/parquet_device.py` reads them as
  before.

**Why.** #216 asked that the phone can tell a board saving to its internal
flash from one saving to the card, and the owner chose a notice bit over a
new STATUS key. The export change comes from the #258 review, archive bytes
in the log ring outlived an `erase-archive` and filled `LOG_TAIL`.

**What the app must do.**

- Treat `nt` bit 4 as a known notice. Show its line as a low priority
  banner, below every other raised bit, and show the higher one when two are
  raised. Do not treat it as a fault, rows are still saved and copied back to
  the card once one is ready.
- Do not parse `PARQUET DATA offset=` lines from `LOG_TAIL`. Use `OPEN` and
  `READ` for file bytes, as before.

## Managed component refresh (chore/component-pins, #261)

**Needs a matched reflash of every board. The app needs no code change unless
it pins `configuration_id`.** Firmware identities move to
`idf-cores3-parquet-v6.36`, `idf-waveshare-parquet-v2.29`,
`idf-crowpanel-parquet-v0.4` and `idf-epaper397-parquet-v0.4`. Columns, field
ids, LIVE keys, decimals, the schema and dictionary strings, the `dict` and
`desc` digests, the wire protocol and the Parquet layout do not change.

**What changed.**

- Every image builds with mDNS 1.16.0. The CoreS3 builds with M5Unified 0.3.1
  and M5GFX 0.3.1. led_strip 3.1.1, embedded-h3-location v2.1.0, LZ4 1.11.0
  and ESP-IDF 6.1.1 stay.
- The CoreS3 footer `acquisition.config_id` moves from `cores3-acquisition-v6`
  to `cores3-acquisition-v7`, and the `acquisition.config` JSON now records
  `"m5unified":"0.3.1"`.
- The mDNS `_ossync._tcp` service name, port, host name and TXT keys are
  unchanged. Each board now caps its queue of deferred mDNS replies at 32
  (`CONFIG_MDNS_TX_QUEUE_MAX=32`, from #270, see esp-protocols issue 1141).
  Under an mDNS flood on the LAN a deferred `_ossync._tcp` PTR answer can be
  dropped. The app's 10 s LAN browse may then miss the board and fall back to
  BLE. A repeated query finds the board once the flood ends. On a quiet LAN
  nothing changes.
- mDNS browse is now left out of the image (`CONFIG_MDNS_ENABLE_BROWSE=n`). The
  board never browsed, so the app sees no change.

**Why.** Each dependency moves to its latest stable release.

**What the app must do.** Accept the new firmware strings. If the app pins
`configuration_id`, accept `cores3-acquisition-v7`. Check that LAN discovery
still finds each board over mDNS after the reflash. Keep the BLE fallback for
a board that the LAN browse misses, and browse again on the next sync.

## Record only with a real time and after setup (feat/time-and-setup-gate, decision 0005)

**STATUS key, advert meaning and recording rule.** Needs a reflash of every
board and a matched app build. Firmware identities move to
`idf-cores3-parquet-v6.35`, `idf-waveshare-parquet-v2.28`,
`idf-crowpanel-parquet-v0.3` and `idf-epaper397-parquet-v0.3`. No column,
field id, LIVE key, decimals, dictionary, digest or schema string changes.

**What changed.**

- No row is stored while setup is pending. Setup is pending while a fixed
  Thing has no cell or the wizard has not written its setup record
  (`thing.setup_v` is 0). GET_CONFIG page 1 `thing.setup` and advert bit 6
  now follow both halves, where before they followed the cell alone. LIVE and
  STATUS still publish during setup.
- No row is stored without a UTC anchor. Rows taken before the first anchor
  of a boot wait in RAM, up to 24 hours, and are dated and stored when the
  RTC, Wi-Fi SNTP or the phone's `SET_TIME` gives one. A reset drops them.
  No new file goes under `unsynced/`. Files already there stay and are still
  listed and served.
- STATUS gains `nt`, a u16 of notice bits. Bit 0 `setup_needed`, bit 1
  `storage_stopped`, bit 2 `time_needed`, bit 3 `hold_full`. Priority is
  bit 0, 1, 3, 2, since `hold_full` rises only beside `time_needed`. The widest
  STATUS is now 478 of 480 bytes.
- STATUS `buf` now counts the rows waiting for the first anchor too.
- Advert bit 0 `no_utc` now means rows wait in RAM and a reset loses them.
- Each `PARQUET ROW` serial line ends with `state=stored|held|setup|dropped
  held=N`, and new lines `PARQUET HOLD` and `PARQUET NOTICE` appear.

**Why.** The owner asked on 2026-12-15 that no undated data is ever kept and
that nothing records before first setup, with the owner told why on the
board screen and the phone.

**What the app must do.**

- Show the raised `nt` bit with the highest priority (0, 1, 3, 2) as a
  banner while connected, with the same
  English lines as the board, see
  [Notices](time-and-location.md#notices). Treat unknown bits as reserved.
- On `time_needed` or advert bit 0, send `SET_TIME` without waiting for a
  user action, because rows wait in RAM until then.
- Finish the setup wizard by writing the setup record, since a cell alone no
  longer ends setup.
- Stop expecting new `unsynced/` files from current firmware, but keep
  reading old ones.

## PMS warm-up restarts after a sensor silence (fix/39-pms-wake-warmup, #39)

**Row values only, no app change.** Needs a reflash of CoreS3 and Waveshare
V2. No column, field id, LIVE key, STATUS key, response, config key, version,
dictionary or digest changes. CrowPanel and ePaper-3.97 use the SEN63C and do
not change.

**What changed.** The Plantower warm-up window now runs from the last sensor
wake instead of from boot. Boot is the first wake, so rows after boot read as
before. A checksum-valid PMS frame that follows more than 5,000 ms without
one, after an earlier frame, is a new wake. Rows then carry `pms_status` 1
(warming) with null PM and count values for 30 s from that frame, where
before they went straight back to 4 (valid). Rows are written every 10 s, so
a gap of 5 to 10 s can fall between two rows. Then no row reads 2 (stale)
and rows go from 4 to 1 for 30 s and back to 4. A gap of 5 s or less never
restarts warm-up. A board task that stalls for more than 5 s looks the same
as a silent sensor, because frames are stamped when they are parsed, so it
also starts a 30 s warming window. The LIVE `pms` status key and the PM keys
follow the row. On CoreS3 the screen and the
`MEAS` line show warming too, and on Waveshare V2 the LED stays at its not
ready state for the window.

**Why.** A PMS sensor that lost and regained its own power while the ESP32
kept running sent readings from a fan that had just started, and the rows
called them valid.

**What the app must do.** Nothing. An app that treats `pms_status` 1 as
"only right after boot" should accept it at any time, including right after
a valid row with no stale row between.

## ePaper-3.97 battery detection and OS POWER on change (fix/epaper397-battery-detect)

**Log lines only, no app change.** Needs a reflash of the Waveshare
ePaper-3.97. No column, field id, LIVE key, STATUS key, response, config key,
version, dictionary or digest changes. CoreS3, Waveshare V2 and CrowPanel do
not change.

**What changed.**

- `OS PMIC chip=tg28 ...` gains `bat_det=<0xNN|null>`, the TG28 register
  0x68 as found before boot sets its bit 0, and
  `battery_detect=<on|failed>`, both between `ldo_enables=` and `adc=`.
- `OS POWER vbus=... battery=... battery_mv=... battery_percent=...` and
  `OS POWER error=...` can now repeat after boot. The 30 s power poll prints
  the line again when the read result, `vbus`, `battery` or the presence of
  a percent differs from the last line. The format is unchanged.
- `battery_mv` takes 5 bits from register 0x34 instead of 6, as XPowersLib
  does. A value under 8,192 mV prints the same.

**Why.** With a LiPo attached the board printed `battery=0`, so the header
drew no battery icon. The firmware never turned on battery detection, which
the Waveshare demo does at start.

**What the app must do.** Nothing. A log reader that takes the first
`OS POWER` line as the only one should take the latest instead.

## H3 4.6.0 through embedded-h3-location v2.1.0 (chore/224-h3-460)

**Needs a reflash with the matched app build. The app needs no code change.**
No column, field id, LIVE key, STATUS key, config key, frame layout,
dictionary or digest changes. H3 cell ids are the same.

**What changed.** The firmware now pins embedded-h3-location v2.1.0, which
vendors official H3 4.6.0 in place of 4.5.0. H3 4.6.0 computes latitude with
`atan2` (uber/h3 #1255), so the outline points H3 returns can differ in their
last bits, most near the poles. The STAC File Item sidecar builds its
`geometry` and `bbox` from those outlines, so a sidecar written after the
reflash can show coordinates that differ in the last digits from one written
before it for the same cells.

The cell centre takes the same path. It is the row `GEOMETRY` point (E7, so
the GeoParquet bbox follows it) and the config page 1 `lat`. A host scan of
all 691,776,122 res 8 cells, computing the latitude both ways from the same
H3 vector and rounding to E7 as `center_e7` does, found 40 cells whose centre
latitude moves by exactly one E7 unit (1e-7 degree, about 1 cm). They lie
between 9.8 and 89.1 degrees from the equator. Longitude does not change.
The scan used the host libm, and the board libm can round differently in the
last bits, so treat 40 as the host count, not a device proof.

**Why.** #224. Policy is to pin the latest stable release of every dependency.

**What the app must do.** Nothing in the code. Do not compare sidecar
coordinates or row centres across firmware versions bit for bit. If the app or its tests
compute cell outlines with h3-js, that stays at 4.5.0 for now and can differ
in the same last bits, so compare with a small tolerance.

## LIST and OPEN carry the STAC sidecar next to its Parquet (feat/143-sidecar-sync)

**Needs a matched app build (opensensor-space-mobile#265) and a reflash.** No
column, field id, LIVE key, STATUS key, config key, frame layout, dictionary or
digest changes. The protocol stays 3, because the number feeds `proto_min` in
every board template and a bump would move the description digest.

**What changed.** `LIST` and `LIST_SINCE` now send one more `FILE` frame right
after a dated Parquet whose STAC File Item sidecar exists, named
`thing=<uuid>/year=YYYY/month=MM/day=DD/data_HHMM_<boot>_<first>-<last>-<n>.json`,
the Parquet name with `.json` in place of `.parquet`. `LIST_END` and
`LIST_SINCE_END` count it. `OPEN` accepts that name only. It checks that the
Parquet is beside it, that the json is 2 to 426,832 bytes and starts with `{`
and ends with `}`, and answers `ERROR` 3 with the name otherwise. Any other
`.json` name, including `.json.partial` and json under `unsynced/`,
`flash-conflict/`, `quarantine/` or `legacy-parquet/`, answers `ERROR` 2
`detail="charset"`. `READ` and `CLOSE` work as for a Parquet. The sidecar is
served from the card or the flash volume, wherever it is. `ERROR` 3 now reads
"not a finalized file", a Parquet or a sidecar. The serial `BLE OPEN` line of a
sidecar always says `crc=miss`. The serial archive list and `PARQUET SCAN`
still count Parquet only.

**Why.** #143. The sidecar is the File Item that travels with its Parquet
(decision record 0001), so the phone archive holds both after a sync.

**What the app must do.** Accept a `FILE` name that ends in `.json` when the
same name with `.parquet` is in the same listing, and fetch it like a
Parquet. It always follows its Parquet in the listing. Verify it by `size`,
CRC-32 and a first byte `{` and last byte `}` instead of the `PAR1` magic, and
store it under the same Hive path next to its Parquet. A Parquet with no
sidecar is normal (a board without STAC columns, an undated file, or a failed
sidecar write). Do not count `.json` entries as data files in History. Older
app builds that reject a non `.parquet` name must be replaced, there is no
capability bit.

## Thing id fault detail and the copy back module (refactor/copy-back-module-thing-id)

**Needs a matched reflash of all four boards.** No column, field id, LIVE key,
STATUS key, response layout, config key, dictionary or digest changes. Issues
#225 and #215.

**What changed.**

- The serial line of a Thing id that cannot load now names where it stopped
  and the ESP-IDF error (#225). `PARQUET ERROR operation=thing-identity
  logging=false` becomes `PARQUET ERROR operation=thing-identity
  stage=<open|read|write|format> error=<n> logging=false`. `error` is the
  signed decimal `esp_err_t`, and 0 for `stage=format`, a stored value that
  read fine but is not a lowercase UUID. The line prints once at boot as
  before and then repeats every 30 s on the physical console only, so the
  persistent log ring keeps one copy.
- The board now shows that fault. CoreS3 draws red screen text with
  `thing-id stage=<stage>` and `error=<n>`. The Waveshare V2 LED alternates red
  and blue every 500 ms. The CrowPanel and the ePaper-3.97 draw the settings
  storage fault page in English and Arabic with the new code line `thing-id
  stage=<stage> error=<n>` and start no UI task, and the CrowPanel LED double
  blinks once a second. The new e-paper string is ASCII and kept left to
  right in both languages.
- The board still records nothing and starts no radio on such a boot, as
  before. The firmware never rewrites or repairs a stored value that failed
  to load, it is the owner's Thing id.
- Copy back of the flash fallback root moved into its own source file and
  takes up to 16 files from one walk of the flash root (#215). The order of
  the copies and every `OS FLASH` line keep their text. Only the `bytes=` value
  of `OS FLASH ERROR operation=allocate mem=psram bytes=<n> purpose=copy-back`
  grows, by the 6 KiB of that list.

**Why.** A Thing id fault looked the same for a broken NVS page, a key of the
wrong type and a hand written value, and a board without a serial reader
showed nothing at all. The copy back walk read every flash directory before
each file it copied.

**What the app must do.** Nothing on the wire. A board with this fault never
advertises. When the owner reports "Settings storage error" with a
`thing-id` code, point to the Thing id fault steps in that board's guide and
never suggest erasing the board. A tool that parses the serial log must
accept the two new fields between `operation=thing-identity` and
`logging=false`.

## PARQUET BEGIN names the integer encoding (feat/delta-integer-switch)

**No app change needed. No reflash needed for files to stay readable.** No
column, field id, LIVE key, STATUS key, config key, dictionary, digest, file
encoding or wire frame changes.

**What changed.** The boot serial line `PARQUET BEGIN` gains one last field,
`integers=PLAIN` on every shipped image, or `integers=DELTA_BINARY_PACKED` on
a bench image built with `OS_BENCH=delta` (#135). A new Kconfig switch,
`CONFIG_OS_LOGGER_DELTA_INTEGERS`, picks the encoding of INT32 and INT64
columns at build time. It defaults to off and no board turns it on, so every
file a board writes is byte for byte as before.

**Why.** The #61 bench compares PLAIN and DELTA images on the same board, and
the capture must say which one wrote each file.

**What the app must do.** Nothing for now. A tool that parses `PARQUET BEGIN`
must accept a trailing key it does not know. The phone reader already decodes
DELTA_BINARY_PACKED (mobile PR #103). If a board turns the switch on later,
that change ships with its own entry here, a matched app build and a reflash,
and the phone History over BLE and LAN on Android and iOS is part of the
owner bench in #61.

## LAN OTA staged image ownership, OTA_END heartbeat and IMAGE_REJECTED (fix/ota-lan-hardening)

**Needs a matched reflash and an app check of its OTA cancel and error
handling.** No column, field id, LIVE key, STATUS key, config key, frame
layout, dictionary or digest changes.

**What changed.**

- `OTA_CANCEL` of a staged image (phase `ready`) from a LAN session other
  than the one that staged it now answers `ERROR` 7 `detail="ota-owner"`
  while the staging session is open, and the image stays staged. Before, any
  session could cancel it. Once the staging session closed, the next OTA
  request from any session releases the image and any session may cancel it.
  `OTA_CANCEL` with nothing staged still answers phase `idle` for anyone.
- A new log line, `OTA RELEASE reason=session-closed`, marks that release.
- `OTA_END` keeps the storage worker heartbeat and sample intake moving while
  it checks and reads back the image. The answer and its 120 s budget are
  unchanged.
- No wire change for `ERROR` 18. It is now spelled out for the app, see
  below.

**Why.** A second phone or laptop with the token could undo an update the
first one had just staged. The OTA_END read back of a 6 MiB slot ran with no
heartbeat stamp on the worker (#40).

**What the app must do.**

- Cancel a staged image from the same LAN session that pushed it. If the app
  reconnects first, it gets `ERROR` 7 `detail="ota-owner"` only while the old
  session is still open on the device. Show it as "another session holds
  this update" and retry after that session closes.
- Add `IMAGE_REJECTED` (18) to the error table if the app does not have it.
  Its `detail` is `header`, `chip`, `project`, `verify` or `digest`. Each
  means the file is not an image for this board or is damaged, so the app
  says so and does not retry the same file.
- The device still accepts an older image. The app should show the image's
  version before the push and ask the owner to confirm a downgrade.

## Flash fallback hardening (fix/flash-fallback-hardening)

**Needs a matched reflash of all four boards and an app that accepts
`flash-conflict/` names.** No column, field id, LIVE key, STATUS key, response
layout, config key, dictionary or digest changes. Decision record 0004, items
4, 7 and 9.

**What changed.**

- A flash fallback file whose name the card already held with other bytes
  now moves on flash to `flash-conflict/<name>`, with its sidecar (#212).
  `LIST` and `LIST_SINCE` name it there, first from flash and after its copy
  from the card, and `OPEN` serves it. Before it was never listed, never
  freed and kept `LIST_SINCE` on `full` for good. The serial console prints
  the new line `OS FLASH conflict name=<name> moved=flash-conflict/<name>
  sidecar=<0|1>`, or `moved=none reason=<why> errno=<n>` when the file stays.
- STATUS `ls` on a boot whose flash mount failed, or on an image with the
  fallback off, now includes the copies earlier boots made (#217). Before it
  was the bare volume serial and could repeat an epoch a saved cursor holds.
- A storage probe no longer closes an open flash file for a card that stays
  Full, or again within an hour for a card that just failed its write test
  (#219). Flash files then keep their whole window, and STATUS `sd_state` stays
  3 (retry) after a failed write test until a later test passes.
- A copy back write the card refuses moves STATUS `sd_state` from 0 to 3
  (retry) when no card write passed since the card came back (#218). The
  serial console prints the existing `PARQUET STORAGE state=retry` line after
  the `OS FLASH copy ... result=error` line.
- Each copied file now reads the card free space right away (#213), so STATUS
  `sd_state` can move from 0 to 1 (degraded) or 2 (full) during a copy back,
  and the existing `PARQUET STORAGE` line can follow an `OS FLASH copy ...
  result=copied` line. A reading that fails moves it to 3 (retry). Before, the
  card free space waited for the next batch commit.

**Why.** A conflicting flash file was unreachable by the phone. A Full card
in the band above its reserve took the waiting rows into a card file that then held every later row off flash, and a card that cannot
write cut each flash file at every probe. A card with no rows to test reached
Ready on its mount alone, and a copy back could fill the card past its
reserve before the governor saw it.

**What the app must do.** Accept a listed name that starts with
`flash-conflict/` and holds a Thing path after it. Archive it under that full
name, as one more file. Its rows may repeat or differ from the file of the
plain name, so keep both and never merge, replace or drop either. A reader
that globs `thing=*` skips it, so show it to the owner as a conflict copy.
`sd_state` keeps its values and the app already treats 3 (retry) as not
logging.

## SET_CONFIG error details, the retired PIN and the settings storage fault (fix/config-error-detail-and-nvs-recovery)

**Needs a matched reflash and an app check of its ERROR 12 handling.** No
column, field id, LIVE key, STATUS key, config key, dictionary or digest
changes.

**What changed.**

- `SET_CONFIG` ERROR 12 never echoes request text (#220). A line with no `=`
  now answers `detail="no-equals"` instead of the line itself. Text before the
  first `=` that is not a key the firmware or the board knows, or is empty,
  now answers `detail="unknown-key"` instead of that text. A known key with a
  refused value still answers with the key. A board key goes back by name
  only when the board owns it and refused its value.
- `SET_CONFIG` refuses `ble.pin` set to the retired default with ERROR 12
  `detail="ble.pin"` (#177). Every other six digit value is still accepted.
- The serial `parquet config-hex` reply uses the same two words, so
  `no-equals` and `unknown-key` replace `invalid-key` for those cases.
- When NVS does not start (#177) the board still records nothing and starts
  no radio, as before, and now shows it. CoreS3 shows red screen text, the
  Waveshare V2 logger blinks its LED red at 1 Hz, the CrowPanel and the
  ePaper-3.97 draw a page in English and Arabic, and the CrowPanel LED blinks
  at 4 Hz. The serial line keeps its text and now repeats every 30 s.

**Why.** A phone that sent `wifi.psk secret` without the `=`, or a PSK with a
stray `=` on a malformed line, got its Wi-Fi password back in the ERROR
detail, and that detail can reach logs and screenshots. The retired default
PIN is known to everyone, and load() already rotates it away, so a phone must
not be able to set it again.

**What the app must do.**

- Map `no-equals` and `unknown-key` to a message that says the request was
  malformed, without showing request text. Never display or log the line the
  app sent as a stand in for the detail.
- Before sending `ble.pin`, refuse the retired default in the app too, and on
  ERROR 12 `detail="ble.pin"` ask the owner for another PIN.
- A board with the storage fault never advertises. When the owner reports
  "Settings storage error", point to the recovery steps in that board's guide.
  Never suggest erasing the board, NVS holds its Thing id.

## ESP-IDF 6.1.1 (chore/esp-idf-6.1.1)

**Needs a matched reflash of all four boards. The app needs no code change
unless it pins `configuration_id`.** CoreS3 moves to
`idf-cores3-parquet-v6.34`, Waveshare to `idf-waveshare-parquet-v2.27`, the
CrowPanel to `idf-crowpanel-parquet-v0.2` and the ePaper-3.97 to
`idf-epaper397-parquet-v0.2`. Columns, field ids, LIVE keys, decimals, the
schema and dictionary strings, the `dict` and `desc` digests, the wire
protocol, log lines and the Parquet layout do not change.

**What changed.**

- Every image now builds with ESP-IDF 6.1.1 in place of 6.1. It brings NimBLE
  `544bb66`, Mbed TLS 4.1.1 and new Wi-Fi and PHY libraries. The board BLE
  controller library is unchanged.
- The CoreS3 footer `acquisition.config_id` moves from `cores3-acquisition-v5`
  to `cores3-acquisition-v6`, and the `acquisition.config` JSON now records
  `"esp_idf":"6.1.1"`. It said 6.1 before. The other boards do not record the
  SDK in their config.
- The NimBLE host now refuses a re-pair that would weaken an existing bond
  (`BT_NIMBLE_SMP_HARDENED_REPAIRING`, new SDK default). A phone that deleted
  its bond and pairs again at the same strength is still accepted, so the
  usual forget and pair again flow is unchanged. A re-pair with less
  protection than the stored bond, for example after the board pairing mode
  moved from `random` to `none`, now fails until the board bonds are cleared.

**Why.** ESP-IDF 6.1.1 is the latest stable bugfix release of 6.1, with NimBLE,
Wi-Fi supplicant, SD and event loop fixes.

**What the app must do.** Accept the new firmware strings. If the app pins
`configuration_id`, accept `cores3-acquisition-v6`. Reflash all four boards
with the matched build.

## CoreS3 DIAG power line prints null for a failed read (fix/cores3-power-readouts)

**Needs a matched reflash of the CoreS3. No app change is required.** No
column, field id, LIVE key, STATUS key, response, dictionary or digest changes.

**What changed.**

- The boot `DIAG power` serial line reads the PMIC through the same status
  returning register reads as the stored power columns. A failed read now
  prints `null` for `external_5v`, `usb_output`, `vbus_mv`, `battery_mv` or
  `battery_percent`. Before, it printed `off`, `input` or `0`, because
  M5Unified folds a failed I2C read to 0. A good read prints the same text as
  before.
- `battery_mv` is also `null` outside 2500 to 4500 mV, as in the stored column.
- The device page shows `--` for the same values instead of 0.
- The field order and the other keys of the line are unchanged.

**What the app must do.** Nothing for the phone link. A tool that parses the
serial line as integers must accept `null` for those five keys.

## Internal flash fallback archive (feat/flash-fallback-archive)

**Needs a matched reflash of all four boards. No app change is required.**
No column, field id, LIVE key, STATUS key, response, config key, dictionary
or digest changes. Decision record 0004.

**What changed.**

- Without a writable card the board writes new Parquet files and sidecars to
  its internal flash under `/flash/output`, with the same names and paths as
  on the card, and copies them back to the card once one is Ready. The
  ePaper-3.97 now opts in too, so all four boards do.
- A card that comes back finalizes the open flash file at the next storage
  probe, so that file can hold less than a full window. The rows waiting in
  RAM then start a card file.
- Without a card, `LIST`, `OPEN` and `READ` now answer from flash instead of
  ERROR 8. ERROR 8 means neither root is usable. With a card, `LIST` adds the
  flash files the card does not hold yet, after the card entries.
- `LIST_SINCE` answers `full` while flash holds files or no card can be
  listed, and STATUS `ls` steps by one for each file copied back, so a saved
  cursor from before a copy reads as stale. The count of copies is kept in
  NVS, so after a reboot `ls` stays above every epoch the board handed out
  before a copy. A listing taken while no card can be listed carries epoch 0
  in its cursor, so the next `LIST_SINCE` with the card back is `full`. `ls`
  is 0 when the count cannot be read, and copy back then waits.
- New serial log lines. A phone or log reader may see these on the console
  and in a captured log. None of them is a wire frame.
  - Boot mount. `OS FLASH mount ok=1 label=<l> total=<bytes> free=<bytes>
    formatted=<0|1>`, or `OS FLASH mount ok=0 err=<name> formatted_flag=<0|1|unknown>`
    when the volume stays off. `unknown` means the NVS flag could not be read,
    and the board treats it as set, so it never formats. `OS FLASH ERROR operation=mount err=<name>
    retry=1` marks the one retry before a format, and `OS FLASH ERROR
    operation=<flag-read|flag-save>` marks an NVS flag fault.
  - Root choice. `OS STORAGE target=<card|flash|none>` on each change.
  - Space. `OS FLASH full free=<bytes> reserve=<bytes>` when flash falls below
    its reserve and `OS FLASH room free=<bytes>` when room returns. Each prints
    once per transition. `full` reports the flash volume, so it can print
    while a card is the target.
  - Copy back. `OS FLASH copy name=<relative> bytes=<n>
    result=<copied|identical|conflict|error|cancelled>`, with `reason=` on
    `error` and `cancelled` and `errno=` on `error`. Then `OS FLASH copy
    held files=<n>` when only held files stay and `OS FLASH copy done
    files=<n>` once flash is empty.
  - Suspects. `PARQUET RECOVERY crosslink-suspect file=<relative> action=none`
    follows a copy line with `result=error reason=crosslink-suspect`. It means
    the card holds both a final name and its `.copy` temporary, which may share
    clusters after a power cut. Both card entries and the flash file stay for
    the owner, and it prints once per file and boot.
  - Faults. `OS FLASH ERROR operation=<space|write|directory|allocate|
    copy-walk>`. `OS FLASH ERROR operation=copy-count list_since=full
    copy_back=held` prints once per boot when NVS cannot read or store the
    copy count. A `write` fault also pauses new flash files for 60 s
    (`retry_s=60`).
  - Quarantine. `PARQUET RECOVERY quarantined=<n> repaired=0 deleted=0
    root=flash` for flash `.partial` files moved aside at boot.
  - Boot ring. `PARQUET WARN operation=boot-ring-marker root=flash
    action=none` when a boot whose ring append failed writes an unsynced file
    to flash. The `ringless=` marker is made on the card only.

**Why.** A Thing with no card, or a pulled card, kept its rows in RAM only and
dropped them once the batch filled. Flash keeps a few windows (about an hour
on the CrowPanel, about 19 hours on the 16 MB boards) for the phone and the
card.

**What the app must do.** Nothing. A file can now appear in a listing without
a card and later reappear from the card with the same name and bytes, so a
copy the phone already holds stays valid.

## Shared e-paper UI on the Waveshare ePaper-3.97

**Log lines only, no app change.** The ePaper-3.97 replaces its bring-up
screen with the shared e-paper UI the CrowPanel runs. No column, LIVE key,
response, config key, version, dictionary or digest changes. CoreS3,
Waveshare V2 and CrowPanel do not change.

**What changed.**

- `OS BOARD waveshare-esp32-s3-epaper-397 ...` ends with `keys=<0|1>`, as on
  the CrowPanel.
- `OS DISPLAY ready=... panel=ssd1677 ...` now reads `screen=ui
  history_bytes=<n>` where it read `screen=bringup`. `OS DISPLAY refresh=`
  can now also report `partial`.
- New `OS PANEL settings operation=<load|save> error=<n> refresh_s=...
  start_page=... sleep_s=... altitude_m=... co2_asc=... temp_offset_dc=...
  theme=<light|dark> rotation=<0|90|180|270|auto>` on each settings load and
  save, and `OS PANEL rotation=<0|90|180|270> source=<auto|setting>` each time
  the shown rotation changes.
- New `OS ERROR operation=ui-task-create` and `OS ERROR
  operation=display-show error=... mode=...`, the CrowPanel lines.
- The board declares no `panel.*` or `sen6x.*` phone keys yet, so
  `GET_CONFIG` page 7 stays empty on this board.

**Why.** The board gets the dashboard, charts, status page and settings
popup, and its accelerometer turns the picture when Rotation is Auto.

**What the app must do.** Nothing. A log viewer that matches `screen=bringup`
should match `screen=ui` instead.

## Waveshare ESP32-S3-ePaper-3.97 board with the SEN63C (feat/waveshare-epaper-397)

**A new board. Needs app update to bundle its template, no change for the
other three boards.** The new board is `waveshare-esp32-s3-epaper-397`, the
Waveshare ESP32-S3-ePaper-3.97 (SKU 33810) with a Sensirion SEN63C on the
GPIO43/44 sensor bus. CoreS3, Waveshare V2 and CrowPanel do not change.

**What changed.**

- Firmware `idf-epaper397-parquet-v0.1`, schema and dictionary
  `waveshare-epaper-397-telemetry-v1`, dict digest
  `a19c450b6fc5bc4bb76e9b52e03aa75bee05cd3c1505d961771279366c820439`, desc
  digest `5ef08e04a98cc572a350914b10ae554e85a2823ac923e8c0037b7d376e93f3ac`.
  The template is in
  [`templates/waveshare-esp32-s3-epaper-397/`](templates/waveshare-esp32-s3-epaper-397/)
  and listed in [`templates/index.json`](templates/index.json).
- 39 columns in the same order and with the same names as the CrowPanel
  table. The SEN63C columns are `sen6x_status`, `sen6x_device_status`,
  `pm1_mass_ug_m3`, `pm25_mass_ug_m3`, `pm4_mass_ug_m3`, `pm10_mass_ug_m3`,
  `ambient_temperature_c`, `relative_humidity_percent` and `co2_ppm`.
- `clock_status` gains the class `rtc` (code 2) for rows anchored by the
  onboard PCF85063 RTC. `none` 0, `host` 1 and `network` 3 keep their
  CrowPanel codes. The codes come from the template
  `classification:classes`, never from a table in the app.
- LIVE keys `seq`, `mono`, `utc`, `sen`, `m1`, `m25`, `m4`, `m10`, `t`, `rh`
  and `co2`, the same keys, decimals and null rules as the CrowPanel.
- The board writes the STAC File Item sidecar `<file>.json` next to each
  finalized dated file, the same as the CrowPanel, and logs
  `PARQUET STAC sidecar=true ...` at boot.
- The board advertises `OS-xxxx` and speaks proto 3 like the others. It has
  no settings screen yet, and the e-paper shows a bring-up screen only.
- New boot log lines, all prefixed `OS`. `OS BOARD
  waveshare-esp32-s3-epaper-397 firmware=idf-epaper397-parquet-v0.1 ...`,
  `OS PMIC bus ...`, `OS PMIC chip=tg28 ...`, `OS POWER ...`,
  `OS I2C scan bus=... count=... addresses=...`, `OS DISPLAY ready=...
  panel=ssd1677 ...` and `OS DISPLAY refresh=... ok=... ms=... error=...`.
  The `OS SEN6X ...`, `OS TF mounted=...` and `OS READY ...` lines match the
  CrowPanel ones, and `OS TF` reports `bus=sdmmc`.
- `OS BOARD` carries `imu=qmi8658`. The board logs
  `OS IMU chip=qmi8658 found=... addr=0x6b ... error=...` once at boot, then
  `OS IMU ax=... ay=... az=... quarter=<0..3|null>` on each quarter turn
  change and every 30 s, and `OS IMU error=...` when a read fails. These are
  log lines only. No column, LIVE key or response changes. The firmware hook
  `board::read_orientation()` feeds the on device UI, not the phone.

**Why.** A second e-paper air quality Thing with 16 MB flash, 8 MB PSRAM, a
battery charger and a real time clock that keeps UTC across power loss.

**What the app must do.** Bundle the new template and show LIVE for this
board once it verifies, with no per board LIVE profile
([decision 0003](decisions/0003-metadata-driven-apps.md)). Read labels,
units, scales and `clock_status` classes from the template, as for the
CrowPanel. Read the columns by name when it opens a file from this board.

## A pulled card shows as not logging within about 5 s (#165, fix/165-card-presence)

**What changed.** While the card may take rows, the storage worker now asks it
for its status (SD CMD13) about every 5 s on CoreS3, Waveshare V2, CrowPanel
and the Waveshare ePaper-3.97.
A card that does not answer is a write failure. `sd_state` goes to 3 (retry)
and `fail` to 1 before the next batch commit, and the log shows
`PARQUET ERROR operation=card-status action=retry`. Before, a card pulled in
Ready still read as ready until the next write. Recovery is unchanged. The
retry probe remounts the card once it is back.

**Why.** #165 asks that pulling the card shows not logging within one screen
refresh.

**What the app must do.** Nothing new. Read `sd_state` and `fail` as before.

## SD DMA buffer kept after a failed mount (fix/168-sd-buffer-kept, issue #168)

**No wire, column, LIVE key or `GET_CONFIG` change.** Every board now keeps its
4 KiB internal DMA SD buffer for the whole boot, also when the boot mount
fails. Before, a board that booted without a card freed it, and a card inserted
after radios started could fail to mount with no clear reason.

**What the app can observe.** A card inserted after boot is meant to move the
storage state from retry to ready on the next probe, as a reinserted card
already does. That still needs a CoreS3 bench run. Logs gain `dma_buffer=0|1`
on `OS TF` and a once only `reason=dma_buffer_unavailable` line when a remount
fails without the buffer. CrowPanel also logs a once only
`reason=spi_bus_unavailable` line when its SD SPI bus could not start.

**What the app must do.** Nothing.

## WHO step labels from stac-opensensor 204365f (vendor/stac-scales-204365f)

**Every board moves its `desc`. Needs app update and a matched reflash of all
three boards.** No column, row, footer key, LIVE key, `dict` or `GET_CONFIG`
byte changes. Only the step labels inside `opensensor:scales` change. Part of
#184.

**What changed.**

- The vendored `tools/stac_opensensor/registry/scales.json` moves to
  stac-opensensor commit `204365f929e6f77bcaa6e70a0245c96cadc5c115`. The
  `who-2021-pm25` and `who-2021-pm10` steps keep their bounds and colours.
  Their English labels are now `Within the WHO guideline`,
  `Within WHO interim target 4` to `Within WHO interim target 1` and
  `Above every WHO target`, with matching Arabic labels.
- The generator copies these labels into each template, so every template
  grows by 1538 bytes, to 51578 bytes on CoreS3, 42716 on Waveshare and
  29849 on the CrowPanel.
- New `desc` per board.

| Board | `desc` before | `desc` now |
| --- | --- | --- |
| `m5stack-cores3` | `38b0982d1da0dfea20777af87544f30c8141ef297ed5146c402129133acbea0e` | `4e010301a21f994c2bf73c70922ee155657928afaa1603b8bff6ecfd8ff3778f` |
| `waveshare-esp32-s3-sim7670g` | `f46b72d6f93e1f2077693c32eb03036935d73026d4ee64a149a6c9c347e0af74` | `8a01863d48a935e15f3cff3623df00b6aea1ffbeded036a65de80b3affce6634` |
| `elecrow-crowpanel-epaper-42` | `39da5da001dd662c6c05eddf08bbfdd1400d077dd5a9b7cdf2efaac939d08eb8` | `fe3097b4ca313128e82c15578607accd61e788030f0e2108a7282ffd8f9d7c5c` |

**Why.** stac-opensensor 204365f took the WHO step names the app already
shows, so the template, the registry and the app now use one set of words.

**What the app must do.** Bundle the three new templates and their `desc`
values, then mirror them into stac-opensensor `templates/`. Read the step
labels from the template as before. walkthru-earth/opensensor-space-mobile#350
item 1 lands with that bundle.

## STAC Item rotation and window rules (fix/stac-item-window-rules)

**Needs a matched reflash of all three boards. No app change is required.**
No column, row, footer key, LIVE key, template, `dict` or `desc` changes.
Only which files get a sidecar changes. Part of #184.

**What changed.**

- A board now writes no STAC File Item for a file whose rotation interval is
  not 600, 900, 1800 or 3600 seconds. It prints
  `PARQUET STAC result=skipped file=<path> reason=bad-rotation`.
- A board now writes no STAC File Item for a file whose name HHMM is not the
  UTC window of its earliest row. It prints
  `PARQUET STAC result=skipped file=<path> reason=wrong-window`.
- Both are skipped, never failed. The `.parquet` file is finalized and
  synced as before.
- The canonical pin moves to stac-opensensor commit
  `204365f929e6f77bcaa6e70a0245c96cadc5c115`, and `stac-item-test` checks
  both rules against it.

**Why.** stac-opensensor `canonical.mjs` at that commit refuses both cases.
It takes the window from the earliest row and checks only that row against
the file name. It does not check that later rows fall in the same window.
The board now gives the same answer, so a phone that builds the Item from the
same file agrees with the sidecar.

**What the app must do.** Treat a missing sidecar for a `bad-rotation` or
`wrong-window` file as expected, never as a sync error. Sync still lists only
`.parquet` files (#143). If the app builds its own Item from a file, apply the
same two rules and build none for these files.

## CrowPanel STAC sidecar (feat/crowpanel-stac-sidecar)

**The CrowPanel now writes a STAC File Item next to each finalized dated
file.** No column, row, footer key, LIVE key, template, `dict` or `desc`
changes. Only the CrowPanel must be reflashed. Part of #184.

**What changed.**

- The CrowPanel writes `<file>.json` beside each finalized dated
  `data_HHMM_` file, the same File Item CoreS3 and Waveshare write. Its
  statistics cover the seven measurement columns `pm1_mass_ug_m3`,
  `pm25_mass_ug_m3`, `pm4_mass_ug_m3`, `pm10_mass_ug_m3`,
  `ambient_temperature_c`, `relative_humidity_percent` and `co2_ppm`.
- The PM and CO2 statistics count only rows where `sen6x_status` equals 4.
  Temperature and humidity count every finite value.
- The boot log adds `PARQUET STAC sidecar=true columns=7 psram_bytes=<n>`,
  and each dated file adds one `PARQUET STAC result=...` line.
- `stac-item-test` proves the Item equal to the stac-opensensor CrowPanel
  example at commit `07a4f21f98b9fffcece7055b95c6b9f9c6975bde`. Its
  `buildItem` is the same as at `83787768`.

**What the app must do.** Read a CrowPanel sidecar the same way as a CoreS3
or Waveshare one. Sync still lists only `.parquet` files (#143), so nothing
in sync changes. Drop any rule that expects no sidecar from a CrowPanel.

## LIVE `utc` in microseconds, CoreS3 LIVE `lst` and Arabic titles on every column (feat/live-utc-column-titles)

**Every board changes its LIVE `utc` value and its template.** Every `desc`
moves. The CoreS3 `dict` moves for its new LIVE key `lst`, and the other
boards keep theirs. No column, row, footer key or `GET_CONFIG` byte changes.
All three boards must be reflashed. Part of #184. **Needs app update**,
because the LIVE layout changes and LIVE `utc` changes unit. No firmware with
LIVE `utc` in nanoseconds was ever released.

**What changed.**

- LIVE `utc` is now microseconds since the Unix epoch, the same value as the
  file column `event_time_utc_us` it maps to through `firmware.live_keys`.
  It was nanoseconds. An unsynchronized row still sends `null`. The widest
  LIVE object keeps its size, so the 480 byte checks are unchanged.
- CoreS3 LIVE adds `lst`, the `light_status` code, right after `als`. It is
  sent on every row. `als` is gated on `light_status` equals 3, so the app
  can now check that gate in LIVE and show `als`. The CoreS3
  dictionary is `cores3-telemetry-v8`, dict
  `f4f81218dc80d1a8e6db043197a2f7180c4f075f9e8348df30eaceef44d68370`
  (was `3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9`).
  Its `shipped.lock` gains a baseline release for the `ltr553` core segment.
  The widest CoreS3 LIVE object grows to 344 bytes and the all-null object
  to 276, both under 480.
- Every template column carries an Arabic `opensensor:title_i18n` beside its
  English `title`. Every template names `opensensor:primary`. The plugin
  contract test fails a board that lacks either, and a unit that is not plain
  ASCII UCUM, so a ratio is `m3/m3` and never a superscript.
- The templates grow to 50040 bytes on CoreS3, 41178 on Waveshare and 28311
  on the CrowPanel.
  - `m5stack-cores3`, dict `f4f81218dc80d1a8e6db043197a2f7180c4f075f9e8348df30eaceef44d68370`,
    desc `38b0982d1da0dfea20777af87544f30c8141ef297ed5146c402129133acbea0e`
    (was `31c2043bbe91ce6e06ee08756d5b21bd70ca9bb5a12090614c0da88c47f00de1`).
  - `waveshare-esp32-s3-sim7670g`, desc `f46b72d6f93e1f2077693c32eb03036935d73026d4ee64a149a6c9c347e0af74`
    (was `4bff03290ab46e554db2389a28a3da41574745fffea0bb4e187355dd5b97967d`).
  - `elecrow-crowpanel-epaper-42`, desc `39da5da001dd662c6c05eddf08bbfdd1400d077dd5a9b7cdf2efaac939d08eb8`
    (was `7d675033aa932320b91237d1a68de9646cd40f569806202f4e01a885af2d7eeb`).

**What the app must do.** Bundle the three new templates. Map LIVE `utc`
through `firmware.live_keys` like any other key, as microseconds, and drop
any nanosecond scaling. Gate CoreS3 `als` on `lst` like any other
`valid_when` column. Read Arabic labels from the template.

## Setup record and board keys on page 7 (feat/board-settings-page)

**Every board changes `GET_CONFIG`, and the CrowPanel template changes.**
The CrowPanel `desc` moves and its `dict` does not. No column, row, LIVE key
or footer key changes. All three boards must be reflashed. Part of #184.

**What changed.**

- `SET_CONFIG` takes `thing.setup_v` (1 to 2147483647) and
  `thing.setup_ack` (0 to 2147483647), only together. A request with one of
  them answers `ERROR` 12 with the missing key as detail. The device keeps
  them in a new NVS record `setup` in `oscfg`. See the
  [setup record](ble-sync-protocol.md#setup-record).
- Page 1 `thing` ends with `"setup_v":N,"setup_ack":N`, both 0 while the
  record is unset. The worst case page grows to 271 bytes.
- `GET_CONFIG` takes page 7, the board keys nested by key prefix. CoreS3 and
  Waveshare answer `{}`. The CrowPanel answers
  `{"panel":{"theme":"light","refresh_s":"10","start_page":"dashboard","sleep_s":"0"},"sen6x":{"co2_asc":true,"altitude_m":0,"temp_offset_dc":0}}`
  with its current values. Enum values are strings, integers are numbers.
  See [board keys](ble-sync-protocol.md#board-keys-page-7).
- The CrowPanel takes the `SET_CONFIG` keys `panel.theme`, `panel.refresh_s`,
  `panel.start_page`, `panel.sleep_s`, `sen6x.co2_asc`, `sen6x.altitude_m`,
  `sen6x.temp_offset_dc` and the action `sen6x.fan_clean`. They are the knob
  settings, so a knob change shows on page 7 and a phone change shows on the
  panel. An unknown board key or a bad value answers `ERROR` 12 with the key
  as detail.
- The CrowPanel template declares the eight keys in `firmware.config_keys`
  with English and Arabic labels. `firmware.setup` gains a last step
  `sen6x`, labelled "Air sensor", with `sen6x.altitude_m`, so its `setup_v`
  changes to `1299261043` (`0x4d712673`). `firmware.settings` gains `sen6x` (labelled "Air sensor", all four
  `sen6x` keys) and `panel` (labelled "Display", the four `panel` keys) after
  `site`.
  - `elecrow-crowpanel-epaper-42`, dict `e7279c4edbe87071e4a51889124a43d7ffcd1977c79c8575887ae35bdee10903`,
    desc `7d675033aa932320b91237d1a68de9646cd40f569806202f4e01a885af2d7eeb`
    (was `6b4ecbab4e258f1091cd9048ddfe9260e160ef73166ee0c6b29669501c0c077a`),
    24289 bytes.

**What the app must do.** Bundle the new CrowPanel template. Write
`thing.setup_v` and `thing.setup_ack` in one `SET_CONFIG` as steps finish and
read them back from page 1. Read page 7 for the values of the declared
`config_keys` and render the `panel` and `sen6x` sections as generic forms.
Send an action key only from an explicit tap. Map a `{"min","max"}` range to
the integer field bounds.

## Display hints and the setup manifest in the template (feat/display-hints-setup-manifest)

**Every board template changes, `desc` moves and `dict` does not.** No
column, row, LIVE key, footer key or `GET_CONFIG` byte changes. The image
must be reflashed so `GET_DESCRIPTOR` serves the new template. Part of #184.

**What changed.**

- New desc digests, with the dict digests unchanged.
  - `m5stack-cores3`, dict `3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9`,
    desc `31c2043bbe91ce6e06ee08756d5b21bd70ca9bb5a12090614c0da88c47f00de1`
    (was `4dd6c4b1ef19187ed2c011ab86018e43be0f28edc3af63a0f6a27b70ff203ef3`).
  - `waveshare-esp32-s3-sim7670g`, dict `a8605aafb6f76b794e9e7fb32927be6d203afeeb14527206c0e49c1eb0436809`,
    desc `4bff03290ab46e554db2389a28a3da41574745fffea0bb4e187355dd5b97967d`
    (was `d4e4fa499e20c414b3b1fd61343982e5735687d67cfb8b4591efaa5ed5f96bd4`).
  - `elecrow-crowpanel-epaper-42`, dict `e7279c4edbe87071e4a51889124a43d7ffcd1977c79c8575887ae35bdee10903`,
    desc `6b4ecbab4e258f1091cd9048ddfe9260e160ef73166ee0c6b29669501c0c077a`
    (was `40544faf12a82d7895a5231758a2901cd4be851b918e839258f4c764879e0a98`).
- Each column carries `title` from the registry English label,
  `opensensor:group` and `opensensor:decimals`. It carries
  `opensensor:title_i18n` only where the registry has other labels, and the
  app falls back to `title` without one. Decimals are on every column and
  follow the firmware LIVE rounding, so they can differ from the registry
  default and by board, for example 0 on the CoreS3 PMS atmospheric columns,
  2 on CoreS3 `ambient_temperature_c` and 1 on Waveshare and CrowPanel.
- The PM2.5 and PM10 columns name a scale in `opensensor:scale`, and the
  template copies the registry scales into a top level `opensensor:scales`.
  There is no CO2 scale yet.
- Classes of `pms_status` and `sen6x_status` have a `title`.
  `sen6x_device_status`, `imu_fresh_mask` and `gauge_status_flags` carry
  `classification:bitfields`, one bit per field. The bits of
  `imu_fresh_mask` have classes `0 none` and `1 fresh`, the others `0 ok`
  and `1 set`.
- A top level `opensensor:primary`, `pm25_atmospheric_ug_m3` on CoreS3 and
  Waveshare and `pm25_mass_ug_m3` on the CrowPanel.
- `firmware.setup` is `name`, `mobility`, `location` (required), `site` and
  `wifi` on every board. `firmware.settings` is `location`, `site`, `wifi`,
  `pairing`, `lan` and `bonds`, with `sensor` after `site` on Waveshare, the
  only board with a sensor identity. Each board lists every section that
  applies to it. No step lists keys and no board declares
  `firmware.config_keys` yet.
- A step or section may carry `label` and `label_i18n`, the same shape as a
  config key label. A catalog id may omit it. A board's own step or section
  must carry `label`. No board step has one yet.
- The templates grow to 40075 bytes on CoreS3, 33274 on Waveshare and 21683
  on the CrowPanel.
- A board config key may not start with `ntp.`, which joins `ble.`, `wifi.`,
  `lan.`, `location.`, `thing.`, `owner.` and `sensor.` as app owned.
- `setup_v` is the first four bytes of SHA-256 over the ordered setup step
  ids joined by `\n`, read big endian with the top bit cleared, and 0 reads
  as 1. The empty list gives `0x63b0c442`. The step list above gives
  `1499644209` (`0x5962c131`) on every board, and
  `pixi run plugin-contract-test` prints it per board.
- The vendored stac-opensensor schemas move to `07a4f21`, whose template
  schema carries the setup manifest. No template byte changes from it.

**What the app must do.** Bundle the new templates and their digests.
Resolve labels, decimals, scales and the primary column from the template
as [decision 0003](decisions/0003-metadata-driven-apps.md) orders them, and
build the wizard and Device settings from `firmware.setup` and
`firmware.settings`, titled by `label` when the app has no title for the id. The setup record and page 7 come in the entry above.
Mirror the three templates into stac-opensensor `templates/`.

## Clock floor and one day jump rule (fix/164-173-clock-rule, issues #164 and #173)

**Behaviour change, no new wire field or error code.** No frame layout, opcode,
STATUS key or column changes.

**What changed.** Every clock source now has a floor of 2026-10-29 UTC, the
same date as the app's phone floor. SET_TIME before it answers ERROR 9, as an
epoch before 2020 did. An anchor that moves the clock more than one day is
still taken but is logged and not saved to the RTC. The phone clock rule and
the LAN reply bounds in the shared docs now match the app, see
[the clock rule](time-and-location.md#clock-rule) and the LAN Transmit row of
the [sync protocol](ble-sync-protocol.md).

**What the app must do.** Nothing. The app already never sends a time before
its floor and already uses 15 s for the first frame and 20 s between frames.
Its comment that the contract states no inter-frame bound can now point to the
Transmit row.

## CoreS3 power columns are null on a failed read (fix/166-cores3-power-null, issue #166)

**No wire, image layout, digest or column change.** Column names, types and
LIVE keys are the same.

**What changed.**

- CoreS3 reads the AXP2101 and AW9523 registers with their read status. A
  failed read now leaves `vbus_mv`, `battery_mv`, `battery_percent`,
  `external_5v_enabled` or `usb_output_enabled` null. Before, M5Unified
  folded a bus fault to 0, which read as "USB unplugged, battery empty,
  outputs off".
- `battery_mv` is null outside 2500 to 4500 mV, the plausible range the
  template already declares. A CoreS3 with no cell fitted no longer logs
  values such as 9 or 16,381 mV.
- A good read gives the same value as before, except `battery_mv`, which is
  now the exact ADC count and can read 1 mV higher than the old float round
  trip. `vbus_mv` is still 0 when the PMIC reports no USB input.
- `charging_status` is unchanged. It still comes from the M5Unified charge
  state, so a failed read gives 2 unknown, not null.

**What the app must do.** Treat a null LIVE `vbus`, `bat` or `pct` from a
CoreS3 as "not read", not as 0. Show no number for it.

## One PMS status rule and range gates (fix/169-165-pms-status)

**No schema, dictionary, LIVE key or wire change.** CoreS3 and Waveshare
rows keep their columns and codes.

**What changed.**

- `pms_age_ms` saturates at 4294967295 on both boards. Before, a sensor
  silent for 2^32 ms wrapped to a small age and read valid again (#169).
- Waveshare writes `ambient_temperature_c` only from -10.0 to 60.0 and
  `relative_humidity_percent` only up to 100.0. Out of range both are null
  and PM stays. A PMSA003 wired on the PMS5003T port sends its counts above
  5 and 10 um in those two words, and the 32-byte frame cannot tell the two
  models apart. The temperature word is a signed tenth of a degree, so a count
  up to 600 reads 0.0 to 60.0 and a count from 65436 reads -10.0 to -0.1, and
  both pass. A humidity count up to 1000 passes. Those are stored as a
  temperature and humidity with PM still valid, and every other count is null.
  The board config names PMS5003T, and only that model gives real values there.
- CoreS3 `MEAS pmsa003` gains `status=<name>`, missing before the first
  frame. `values_valid` is true only when the frame `MEAS` evaluates
  classifies as valid under the row's rule. `MEAS` runs that rule itself at
  its own time, so it can disagree with a stored row about the same frame,
  for example stale at 5,001 ms where the row stored valid at 5,000 ms. Before, it followed the sensor
  error byte alone and called warming and stale frames valid (#165).

**What the app must do.** Nothing. Treat a null temperature or humidity next
to a valid PM as a missing reading, never as zero. A log viewer that parses
`MEAS pmsa003` reads `values_valid` the new way.

## LAN task never waits on BLE, and three log lines (fix/178-lan-scan-row-status, issue #178)

**No wire, image layout, digest, column or LIVE key change.** Frames, opcodes
and `WIFI_SCAN` replies keep their bytes and order.

**What changed.**

- A `WIFI_SCAN` asked over BLE no longer holds the Wi-Fi task while the BLE
  phone takes the frames. The reply leaves as the notify queue takes it, so a
  LAN phone on the same device keeps reading. `WIFI SCAN END found= reported=`
  is now logged when the last frame is queued. A BLE reply with no frame taken
  for 15 s is dropped with the new line
  `WIFI SCAN REPLY STALLED sent=<n> of=<total>`, and a second `WIFI_SCAN`
  still answers busy until the first reply ends.
- A row that meets a batch from another window is kept when the write moved
  the batch to the card and only the finalize or the free space read failed.
  `rows_dropped` no longer counts that row.
- `PARQUET STATUS` prints the real `deployment=` and `calibration=`, the
  same values the next footer writes. The deployment is the open file's
  snapshot, else the first buffered row's, else the owner's live
  `thing.deployment_id`, and the board default `unknown` when that is empty.
  They were literal `unknown` before.
- A USB provisioning line that refuses an owner value now says
  `OS CONFIG ok=0 key=owner.title` (or `owner.description`, `owner.provider`,
  `owner.url`, `thing.deployment_id`) and not `key=invalid-key`.
- The Plantower parser counts a bad length word found after a resync as a
  length failure, not a later checksum failure.

**What the app must do.** Nothing is required. An app that parses
`LOG_TAIL` text for humans may show the new stall line. Do not parse it as an
API.

## Metadata-driven apps, decision 0003 (docs/metadata-driven-contract)

**Contract only, no firmware or wire change.** No image, digest, column, LIVE
key or `GET_CONFIG` byte changes. [Decision 0003](decisions/0003-metadata-driven-apps.md)
(owner, 2026-11-17) records the plan.

**What changed.** The LIVE rule in the
[sync protocol](ble-sync-protocol.md#live-key-stability) drops the reviewed
dict digest list. A phone may show LIVE for any template it has verified,
the full SHA-256 matching the footer `template.sha256` or the template link
`file:checksum` and starting with the served 16 hex `desc`, filtered by
`opensensor:plausible_range` and `opensensor:valid_when`. Display hints in the
template, the board setup and settings manifest, `thing.setup_ack` and
`setup_v` on page 1 and a board settings page were planned and marked so.
The hints and the manifest shipped in the entry above.

**What the app must do.** Drop the per digest LIVE profile gate and read
meaning from the verified template (opensensor-space-mobile #219). Build
nothing for the planned parts until a firmware entry says they shipped.

## CrowPanel e-paper board with the SEN63C (feat/crowpanel-epaper-sen63c)

**A new board. The app reads its LIVE keys, labels and scales from the
verified template, with no per board profile.** CoreS3 and Waveshare do not
change. The new board is `elecrow-crowpanel-epaper-42`, the ELECROW CrowPanel
ESP32-S3 4.2" E-paper HMI v1.2 with a Sensirion SEN63C on I2C.

**What changed.**

- Firmware `idf-crowpanel-parquet-v0.1`, schema and dictionary
  `crowpanel-epaper-telemetry-v1`, dict digest
  `e7279c4edbe87071e4a51889124a43d7ffcd1977c79c8575887ae35bdee10903`, desc
  digest `40544faf12a82d7895a5231758a2901cd4be851b918e839258f4c764879e0a98`.
  The template is in
  [`templates/elecrow-crowpanel-epaper-42/`](templates/elecrow-crowpanel-epaper-42/)
  and listed in [`templates/index.json`](templates/index.json).
- 39 columns. The sensor columns are `sen6x_status` (Int32 code, 0 absent,
  1 warming, 2 stale, 3 sensor error, 4 valid), `sen6x_device_status` (Int64
  bitmask, the raw SEN63C device status register), `pm1_mass_ug_m3`,
  `pm25_mass_ug_m3`, `pm4_mass_ug_m3`, `pm10_mass_ug_m3`,
  `ambient_temperature_c`, `relative_humidity_percent` (all Float) and
  `co2_ppm` (Int32). The system, clock and location columns are the same ones
  the other boards write.
- LIVE keys `seq`, `mono`, `utc`, `sen`, `m1`, `m25`, `m4`, `m10`, `t`, `rh`
  and `co2`. Every float prints with one decimal. PM and `co2` keys are null unless
  `sen == 4`. `co2` is also null while the SEN63C reports no CO2 value, as
  in the first 24 s after a start. The widest LIVE
  object is 175 bytes and the all-null one 118 bytes.
- No STAC File Item sidecar on this board yet. Its dated files have no
  `<file>.json` next to them until stac-opensensor carries a CrowPanel example.
- The board advertises `OS-xxxx` and speaks proto 3 like the others. While a
  phone pairs, the e-paper shows the six digit passkey. It never reaches a log.
- New boot and runtime log lines, all prefixed `OS`. `OS BOARD
  elecrow-crowpanel-epaper-42 firmware=idf-crowpanel-parquet-v0.1 ...`,
  `OS SEN6X bus ...`, `OS SEN6X present ...`, `OS SEN6X started ...`,
  `OS SEN6X absent ...`, `OS SEN6X lost ...`, `OS SEN6X stale ...`,
  `OS SEN6X start-failed ...`, `OS SEN6X status=...`, `OS DISPLAY ready=...`,
  `OS TF mounted=...` and `OS READY ...`.
- At boot the board seeds its charts from its own finalized files of earlier
  boots and logs one line before logging starts, `OS HISTORY restored
  boots=N files=N rows=N span_s=N ms=N skipped=N cut=... ring_boots=N
  dated_boots=N placed=N fallback=N` or `OS HISTORY restore=none
  reason=... ms=N ring_boots=N dated_boots=N placed=N fallback=N`. Boots
  are ordered by the NVS boot ring and dated folder names, and where those
  prove nothing by the `sd_used_bytes` footer bounds. It only reads the
  card. Files, columns and the wire do not change.
- The panel settings popup adds `OS PANEL settings operation=load|save
  error=... refresh_s=... start_page=... sleep_s=... altitude_m=...
  co2_asc=... temp_offset_dc=... theme=light|dark`, with `theme` last.
  `OS SEN6X config when=start|change altitude_m=... co2_asc=...
  temp_offset_dc=...`, `OS SEN6X config-change action=restart`,
  `OS SEN6X config-failed ...`, `OS SEN6X fan-cleaning started ...`,
  `OS SEN6X fan-cleaning done` and `OS SEN6X fan-cleaning-failed ...`. A
  temperature offset set on the panel is applied by the sensor, so the stored
  `ambient_temperature_c` already includes it. During a fan cleaning the
  sensor columns are null for about 10 s plus the warm up.

**Why.** A low power air quality Thing with its own screen, using a Sensirion
sensor that also measures CO2.

**What the app must do.** Show LIVE for this board once its template
verifies, as the sync protocol describes, with no per board LIVE profile
([decision 0003](decisions/0003-metadata-driven-apps.md), owner decision
2026-11-17). Read each key's column through `firmware.live_keys`, and its
label, UCUM unit and scale from the template hints and the stac-opensensor
property registry, so `m1`, `m25`, `m4`, `m10` read as PM mass in ug/m3, `t`
in degC, `rh` in % and `co2` in ppm. Filter values by
`opensensor:plausible_range` and `opensensor:valid_when`, which gates the PM
and CO2 keys on `sen6x_status`. Until the hints and registry exist, the
mobile refactor (opensensor-space-mobile #219) derives labels from the
column `cf:standard_name` and UCUM unit, and from the `opensensor:property`
URI where a column has no `cf:standard_name`, so `pm4_mass_ug_m3` reads as
PM4 from `pm4_mass_concentration`. Read the new columns by name when it
opens a CrowPanel file. This release wrote no STAC sidecar next to a CrowPanel file. The CrowPanel STAC sidecar entry below adds it. Nothing changes for CoreS3 or Waveshare.

## H3 from the embedded-h3-location library (feat/h3-lib-v2)

**Needs a matched reflash. The app needs no code change beyond the new
firmware strings.** CoreS3 moves to `idf-cores3-parquet-v6.33` and Waveshare
to `idf-waveshare-parquet-v2.26`. Columns, field ids, LIVE keys, decimals, the
schema and dictionary strings, the GET_CONFIG keys, the `dict` and `desc`
digests, the wire protocol, the Parquet layout and the STAC File Item do not
change.

**What changed.**

- The firmware gets H3 from walkthru-earth/embedded-h3-location v2.0.0,
  which vendors the same official H3 4.5.0 the boards used before. The copy
  that lived in `firmware/common/location` is gone.
- Cell text, the res 8 rule, the accepted country codes, the cell centre in
  the `geometry` column and in GET_CONFIG page 1, and the STAC outline
  coordinates are computed the same way as before. `location-test` checks
  the accepted country set against the 249 codes of the removed firmware
  table, kept in `tools/fixtures/location/iso_alpha2.txt`.
- Only the firmware strings move, because both images now build from a
  different dependency, as the #157 refresh did. The one log line that
  carries one is the Waveshare boot line `OS BOARD waveshare-sim7670g-v2
  firmware=idf-waveshare-parquet-v2.26 ...`, which shows the new string and
  is otherwise unchanged. CoreS3 prints its firmware string in no log line.
  No other log line changes.

**Why.** One maintained H3 library for the firmware and other projects,
instead of a hand copy in each repository.

**What the app must do.** Accept the new firmware strings. Nothing else.

## Phone cell age limit (fix-140b-phone-cell-age, issue #140)

**Needs a matched reflash and an app change.** CoreS3 moves to
`idf-cores3-parquet-v6.32` and Waveshare to `idf-waveshare-parquet-v2.25`.
Columns, field ids, LIVE keys, decimals, the schema and dictionary strings,
the GET_CONFIG page 1 keys and the `dict` and `desc` digests do not change.

**What changed.**

- The board drops `location.phone_cell` 300 seconds after the last accepted
  `SET_CONFIG` that carried the key. It had no age bound before.
- A new value and the same value again both restart the 300 s. A request
  without the key does not, and a refused request changes nothing.
- A BLE or LAN disconnect does not clear it. BLE and LAN behave the same.
- On expiry the board clears the cell as an empty value would. Moving rows
  fall back to a fresh GNSS fix (`location_source` 2) or nulls. Fixed rows
  keep `location.cell` with `location_source` 1, as before. No file splits,
  nothing is stored and no log line is written.
- GET_CONFIG page 1 shows `location.phone_cell` as `""` once the cell has
  expired. There is no new key for its age.

**Why.** Owner decision 2026-11-09 on #140. A phone that walked away, lost
its fix or crashed must not keep labelling a moving Thing with an old cell.

**What the app must do.** While it is connected to a moving Thing, send
`location.phone_cell` about once a minute, plus once on connect and whenever
page 1 shows it empty, even when the cell has not changed
(opensensor-space-mobile #264). Expect the board to clear the cell 300
seconds after the last send. Expect moving rows written
after an expiry to carry `location_source` 2 or nulls until the next send.

## CoreS3 on M5Unified and M5GFX 0.3.0 (#160)

**Needs a matched CoreS3 reflash. The app needs no code change unless it pins
`configuration_id` or reads meaning into `charging_status` beyond its legend.**
Follows the dependency refresh (#157). CoreS3 moves to
`idf-cores3-parquet-v6.31`. Waveshare is unchanged at
`idf-waveshare-parquet-v2.24`. Columns, field ids, LIVE keys, decimals, the
`charging_status` legend `0=discharging,1=charging,2=unknown`, the schema and
dictionary strings, the `dict` and `desc` digests, the wire protocol and the
Parquet layout do not change.

**What changed.**

- CoreS3 builds with M5Unified 0.3.0 and M5GFX 0.3.0.
- The CoreS3 footer `acquisition.config_id` moves from `cores3-acquisition-v4`
  to `cores3-acquisition-v5`, and the `acquisition.config` JSON now records
  `"m5unified":"0.3.0"`.
- `charging_status` (LIVE `chg`) now comes from the AXP2101 charger state
  through M5Unified `getChargeState()`. Before, it came from the battery
  current direction bit. 1 still means charging. 0 now covers every not
  charging state, which is not charging, full, charge disabled, discharging
  and idle. 2 means the state could not be read, for example on an I2C error.
  Before, the CoreS3 never wrote 2, so a 2 can now appear in real files.
- The `DIAG power` serial line keeps its `charging=charging|discharging|unknown`
  names, mapped by the same rule.

**Why.** M5Unified 0.3.0 replaced the three value `is_charging_t` with the
`charge_state_t` charger state, and `isCharging()` now returns a bool.

**What the app must do.** Accept the new firmware string. If the app pins
`configuration_id`, accept `cores3-acquisition-v5`. Treat `chg` 2 as unknown,
as the legend already says. Reflash the CoreS3 with the matched build.

## STAC File Item sidecar at finalize (fix/142-stac-file-item, issue #142)

**Needs a matched reflash. No app change is required yet.** CoreS3 moves to
`idf-cores3-parquet-v6.30` and Waveshare to `idf-waveshare-parquet-v2.24`.
Columns, field ids, LIVE keys, decimals, Parquet bytes, both footer keys, the
schema and dictionary strings and the `dict` and `desc` digests do not change.

**What changed.**

- Next to each finalized dated file the board writes its STAC File Item as
  `<file>.json` in the same folder, for example
  `thing=<uuid>/year=2026/month=11/day=09/data_1200_<boot>_<first>-<last>-<attempt>.json`.
  It is the canonical File Item of stac-opensensor commit
  `83787768cc8451109d48a03d4ef5493ffcd403dd`, with a relative data href
  `./<file>.parquet`, `file:size`, a SHA-256 `file:checksum`, the H3 geometry
  and the column statistics.
- No sidecar is written for an `unsynced` file, a file with no located row, a
  file with a row that has no UTC, a cell that is not resolution 8, a fixed
  Thing file with more than one cell or a board with no Thing id. Each of
  these prints one skipped line.
- New serial lines.
  `PARQUET STAC sidecar=true columns=<n> psram_bytes=<n>` at boot.
  `PARQUET STAC result=written file=<path> bytes=<n> rows=<n> polygons=<n> write_us=<n>`
  after each `PARQUET READY` of a dated file.
  `PARQUET STAC result=skipped file=<path> reason=<r>` and
  `PARQUET STAC result=failed file=<path> reason=<r> errno=<n>` otherwise.
  `PARQUET ERROR operation=allocate mem=psram bytes=<n> purpose=stac-item sidecar=false`
  and `PARQUET ERROR operation=stac-config reason=<r> sidecar=false` when the
  sidecar cannot start. Logging goes on in every case.
- `storage_errors` and STATUS `err` also count sidecar open, write, sync,
  close, rename and unlink failures.
- A reset during the sidecar write can leave `<file>.json.partial`. At boot it
  goes to `quarantine/` like a Parquet partial, or stays in place as a
  crosslink suspect when its `.json` exists.

**What the app must do.** Nothing yet. LIST, LIST_SINCE and the archive
transfer still list only `.parquet` files, so the phone does not see the
sidecar. Listing and syncing it is #143. Expect the new log lines in
captured serial logs and do not treat a `PARQUET STAC result=skipped` line as
an error.

## Firmware dependency refresh (deps/firmware-latest)

**Needs a matched reflash. The app needs no code change unless it pins
`configuration_id`.** CoreS3 moves to `idf-cores3-parquet-v6.29` and Waveshare
to `idf-waveshare-parquet-v2.23`. Columns, field ids, LIVE keys, decimals, the
schema and dictionary strings, the `dict` and `desc` digests, the wire protocol
and the Parquet layout do not change.

**What changed.**

- The images now build with mDNS 1.15.1, led_strip 3.1.1 (Waveshare),
  M5Unified 0.2.29 and M5GFX 0.2.36 (CoreS3) and vendored LZ4 1.11.0.
  ESP-IDF stays at 6.1.
- The CoreS3 footer `acquisition.config_id` moves from `cores3-acquisition-v3`
  to `cores3-acquisition-v4`, and the `acquisition.config` JSON now records
  `"m5unified":"0.2.29"`. It said 0.2.26 before.
- LZ4 1.11.0 may pick different matches than 1.10.0, so the compressed bytes
  of a page can differ for the same rows. Files stay `LZ4_RAW` and decode to
  the same values.
- The mDNS `_ossync._tcp` service name, port and TXT keys are unchanged.

**Why.** Each dependency moves to its latest stable release. M5Unified and
M5GFX 0.3.0 change rotation, charging and RTC behaviour, so they move in a
separate change.

**What the app must do.** Accept the new firmware strings. If the app pins
`configuration_id`, accept `cores3-acquisition-v4`. Reflash both boards with
the matched build.

## Phone cell accepted in RAM (fix-140-phone-cell, issue #140)

**Needs a matched reflash and an app change.** CoreS3 moves to
`idf-cores3-parquet-v6.28` and Waveshare to `idf-waveshare-parquet-v2.22`.
Columns, field ids, LIVE keys, decimals, the schema and dictionary strings and
the `dict` and `desc` digests do not change.

**What changed.**

- `SET_CONFIG location.phone_cell` is accepted. It was reserved and answered
  `ERROR` 12 before. The value is a 15 digit H3 cell hex at resolution 8 or
  finer, or empty to clear. A finer cell is kept as its resolution 8 parent.
  A coarser cell or a value that is not a valid cell answers `ERROR` 12 with
  detail `location.phone_cell` and nothing changes.
- The board keeps the cell in RAM only. The phone cell is never stored and a
  reboot clears it. A request that holds only this key still rewrites a record
  an earlier failed save left unsure, without the phone cell. There is no age
  bound.
- On a moving Thing every row carries it with `location_source` 3 while it is
  set, ahead of a fresh GNSS fix. When it is cleared, rows go back to source 2
  or nulls.
- A fixed Thing accepts and reports it but ignores it for rows. They keep
  `location.cell` with `location_source` 1, as the stac-opensensor profile
  requires. A fixed Thing with no `location.cell` writes nulls and keeps
  `setup` 1.
- A phone cell change never splits a file.
- GET_CONFIG page 1 adds `location.phone_cell` after `country`. It holds the
  res 8 cell, or `""` when unset or after a reboot. The worst case page is now
  227 bytes.

**What the app must do.** For a moving Thing, send `location.phone_cell` with
the res 8 cell of the phone's own fix, never coordinates. Send it empty to
clear it. Read page 1 and send the cell again when `location.phone_cell` is
`""` after a reconnect, because a reboot cleared it. Expect `location_source`
3 in moving rows written while the phone cell was set. For a fixed Thing, set
`location.cell` with the map picker. A phone cell sent to a fixed Thing is
accepted but never reaches its rows. Do not copy the phone cell into
`location.cell`.

## H3 resolution 8 only (fix-139-h3-res8, issue #139)

**Needs a matched reflash and an app change.** CoreS3 moves to
`idf-cores3-parquet-v6.27` and Waveshare to `idf-waveshare-parquet-v2.21`.
Columns, field ids, LIVE keys, decimals, the schema and dictionary strings and
the `dict` and `desc` digests do not change.

**What changed.**

- Every published cell is H3 resolution 8, for fixed and moving Things
  (OD-2026-11-04-B). `h3_resolution` is 8 in every located row.
- `SET_CONFIG location.resolution` accepts only `8`. Any other value, such as
  `0`, `7`, `9`, `15` or `16`, answers `ERROR` 12 with detail
  `location.resolution` and nothing changes. The key stays so a client may
  restate 8.
- `SET_CONFIG location.cell` with a cell coarser than resolution 8 answers
  `ERROR` 12 with detail `location.cell`. A finer cell is stored as its
  resolution 8 parent, as before.
- GET_CONFIG page 1 always reports `"resolution":8`, and `cell_resolution` is
  8 or null. `location.gnss_cell` is no longer `""` because of a low
  resolution, only because no fix is fresh. The worst case page is 196 bytes.
- A stored record from older firmware with another resolution keeps its bytes
  in NVS. At boot it reads as 8 and the serial log prints one line, for example
  `CONFIG location.resolution=7 reset to 8`. A stored cell coarser than 8 makes
  the whole location record boot as unset with
  `CONFIG LOCATION invalid-stored-profile=true`. The cell, the country and the
  mobility all go back to their defaults (empty cell, empty country, fixed).
- A moving Thing indexes the GNSS fix straight at resolution 8.

**What the app must do.** Drop the resolution picker. Send cells at
resolution 8, or finer if the app prefers, and never coarser. Do not send
`location.resolution`, or send only `8`. Read page 1 back as before and
expect `resolution` 8. Show the setup wizard again when page 1 reports
`thing.setup` as 1. Do not key on an empty cell, because a moving Thing has
an empty cell by design. A Thing whose old coarse cell was dropped lost its
country and mobility too, so the wizard sends the cell, `location.country`
and `thing.mobility` again.

## Config save recovery and no user info in owner.url (fix-151-coderabbit, PR #152)

**Needs a matched reflash and a small app change.** Follows #148. CoreS3
moves to `idf-cores3-parquet-v6.26` and Waveshare to
`idf-waveshare-parquet-v2.20`. Columns, field ids, LIVE keys, decimals, the
schema and dictionary strings and the `dict` and `desc` digests do not change.

**What changed.**

- `owner.url` refuses user info. Any `@` in the authority, the part after
  `https://` up to the first `/`, `?` or `#` or the end, answers `ERROR` 12
  with detail `owner.url`, for example
  `https://a@example.org/x` or `https://a:b@example.org:8443/x`. Page 5
  echoes the link and STAC metadata publishes it, so credentials must never
  be stored. `https://medium.com/@name` and `https://example.org?to=a@`
  still pass.
- A failed save writes the previous value of each record back, `cfg` as well
  as `owner`, because a save can commit and still fail its readback. A new
  serial line `CONFIG ERROR operation=cfg-rollback` sits beside
  `CONFIG ERROR operation=owner-rollback` when that write back fails too.
- A record left unsure by such a failure is written again by the next
  `SET_CONFIG`, even one that changes nothing in it. The reply is still the
  page 0 snapshot. Before #151 a request equal to the live value skipped the
  write and answered success while flash held the refused value.
- A request writes the owner record only when an owner value changes, and
  writes `cfg` whenever it carries any other key, even one equal to the
  stored value.
- While `cfg` is unsure, an owner only `SET_CONFIG` also rewrites `cfg`. If
  that rewrite fails the owner change is refused with `ERROR` 12 detail `nvs`
  and the owner record is written back. A first boot whose seed write fails
  leaves `cfg` unsure the same way.
- Each row takes its location and deployment id from one snapshot, so a
  request that changes both never labels one row with half of it.

**What the app must do.** Refuse an `owner.url` with an `@` in its
authority, after `https://` and before the first `/`, `?` or `#` or the end,
before sending. After an `nvs` error, send the
owner keys again or any other `SET_CONFIG` and read pages 0, 1, 5 and 6 back
once it succeeds. Host tools must assemble BLE `CONFIG_CHUNK` replies,
`tools/ble_sync.py config` now does.

## Owner site keys and the deployment id (fix-148-owner-config, issue #148)

**Needs a matched reflash and an app change.** Pairs with mobile #266 and
#272. Waveshare firmware moves to `idf-waveshare-parquet-v2.19` and CoreS3 to
`idf-cores3-parquet-v6.25`. Columns, field ids, LIVE keys, decimals and the
schema and dictionary strings do not change. The `dict` and `desc` digests do
not move.

**What changed.**

- Five new `SET_CONFIG` keys, see the
  [key table](ble-sync-protocol.md#device-configuration-v2).
  `owner.title` (64 bytes), `owner.description` (160), `owner.provider` (64),
  `owner.url` (`https://` plus a host that starts with a letter or digit, 96
  bytes, no spaces, `"`, `\` or control characters) and
  `thing.deployment_id` (`[a-z0-9-]`, 32 bytes, a letter or digit at each end,
  never the literal `unknown` because that is the footer value while unset).
  Values are UTF-8, an empty value clears the key, and invalid UTF-8 or a
  control character rejects the whole request with `ERROR` 12 and a detail
  that names the key. There is no contact email key.
- `GET_CONFIG` accepts pages `0..6`. Page 5 is
  `{"owner":{"title":"","provider":"","url":""},"thing":{"deployment_id":""}}`
  and page 6 is `{"owner":{"description":""}}`. Values come back raw UTF-8,
  with JSON escaping only. The worst cases are 458 and 348 bytes. Page 7 and
  above answer malformed `ERROR` with detail `page`.
- The footer `thing.deployment_id` is the stored value, or `unknown` while it
  is unset. A change closes the open file, like a location change, so each
  file holds one deployment id. Title, description, provider and url never
  reach Parquet and never split a file.
- The owner keys live in a new NVS record. A damaged record reads as empty and
  prints `CONFIG OWNER invalid-stored-profile=true` once at boot. No serial
  line ever carries an owner value.
- A `SET_CONFIG` that mixes owner keys with other keys writes two records and
  is not atomic across a power cut. A failed save answers `ERROR` 12 with
  detail `nvs` and changes nothing live. If its rollback also fails, the new
  owner values can appear after the next reboot.
- `PARQUET BEGIN row_bytes` grows from 880 to 920 on both boards, because each
  queued sample now carries its deployment id.

**What the app must do.** Send the owner keys in their own `SET_CONFIG`,
never mixed with other keys, and read them back from pages 5 and 6. After an
`nvs` error, read pages 5 and 6 again after the next reboot. Check
`thing.deployment_id` against `[a-z0-9-]`, the letter or digit at each end,
the `unknown` ban and each byte cap before sending. Check that `owner.url` has
a letter or digit right after `https://`.
Expect a new file after a deployment id change. Read `thing.deployment_id`
from each file's footer, never from the current config, because older files
keep the value they were written with.

## The board says when it needs setup (fix-147-setup-bit, issue #147)

**Needs a matched reflash and an app change (mobile #272).** CoreS3 moves to
`idf-cores3-parquet-v6.24` and Waveshare to `idf-waveshare-parquet-v2.18`.
Columns, field ids, LIVE keys, decimals, status JSON, the schema and
dictionary strings and the `dict` and `desc` digests do not change. Rows still
log with null location until a cell is set.

**What changed.**

- Advert flags bit 6 `setup` is set while `thing.mobility` is `fixed` and
  `location.cell` is empty. It clears as soon as a `SET_CONFIG` sets a cell or
  `thing.mobility=moving`, and the flip starts the 60 s fast advertising
  window. A moving Thing never sets it. Nothing new is stored, the board
  derives it from the location settings.
- GET_CONFIG page 1 ends with `"thing":{"mobility":"fixed","setup":1}`.
  `setup` is 1 or 0 and matches the advert bit.
- Waveshare V2 page 1 adds `location.gnss_cell`, the newest receiver fix as an
  H3 res 8 cell, or `""` without a fix from the last 15 s or when
  `location.resolution` is below 8. It is never a coordinate. CoreS3 has no
  receiver and omits the key.
- The CoreS3 footer shows `Setup needed, open the OpenSensor app` in yellow
  while the bit is set. Page 1 stays under 480 bytes, 198 at worst.

**Why.** Workers install about 18 Things on site (owner decision
2026-11-08). Any phone that sees the bit can open the setup wizard without
knowing the board first, and the GNSS readback lets the wizard show the
board's own cell beside the map picker.

**What the app must do.** Decode advert bit 6 as `setup` and offer the setup
wizard for that board. Read page 1 `thing.setup` after connecting, and read it
again after the wizard's `SET_CONFIG` to confirm it is 0. Treat a missing
`location.gnss_cell` as "no receiver" and `""` as "no fresh fix". Show a
`gnss_cell` as a suggestion on the map only, never write it to `location.cell`
without the owner confirming the cell. See mobile #272.

## Moving Things write GNSS cells or nulls (yharby/gnss-moving-thing, issue #83)

**Needs a matched reflash, app change is small.** Waveshare firmware moves to
`idf-waveshare-parquet-v2.17` and CoreS3 to `idf-cores3-parquet-v6.23`,
because a moving CoreS3 now writes location nulls. Columns, field ids, LIVE
keys, decimals, CONFIG keys and the schema and dictionary strings do not
change. The `dict` and `desc` digests do not move.

**What changed.**

- `thing.mobility=moving` now changes what each row holds. A fixed Thing still
  writes the configured cell with `location_source` 1. A moving Waveshare V2
  writes the GNSS cell coarsened to `location.resolution` with
  `location_source` 2 while the fix is at most 15 s old, and four location
  nulls (`location_source` null too) otherwise. A moving Thing never writes `location.cell`. A
  moving CoreS3 has no receiver, so all its rows are null.
- A GNSS cell change does not split a file. One file from a moving Thing holds
  many cells. A change of `thing.mobility`, `location.cell`,
  `location.resolution` or `location.country` still splits.
- No raw latitude or longitude is logged, stored or sent. Only the H3 cell
  leaves the parser.
- New serial lines on Waveshare, `OS GNSS state=<unknown|no-reply|off|on|fix|no-fix>
  uart=2 tx=18 rx=17` on each state change, `OS ERROR operation=gnss-start
  reason=<n>` when the reader cannot start and `OS ERROR
  operation=gnss-power-on` when the modem supply cannot be switched on. None
  carries a position.

**What the app must do.** Read `location_source` per row, never per file, and
draw a moving Thing as a track of cells. Treat null location rows from a
moving Thing as no fix, not as an error, and never fill them from the
configured cell. Show the owner that `moving` without a receiver writes no
location. The phone cell path (`location.phone_cell`, source 3) is still
reserved.

## LAN OTA requests and a boot self test (yharby/ota-software, issue #40)

**No app update needed.** Sync, CONFIG, LIVE and the file list do not change.
The `dict` and `desc` digests do not move. The app may add an update screen.

**What changed.**

- Four new LAN only requests, `OTA_BEGIN` `0x12`, `OTA_WRITE` `0x13`,
  `OTA_END` `0x14` and `OTA_CANCEL` `0x15`, and a new frame `OTA_STATE`
  `0x50`. See [LAN OTA](ble-sync-protocol.md#lan-ota). Over BLE they answer
  `ERROR` 13 `detail="lan-only"`.
- A new error code 18 `image rejected`, with the details `header`, `chip`,
  `project`, `verify` and `digest`.
- The device never reboots after `OTA_END`. The app sends `REBOOT` when the
  owner agrees.
- After boot the logger prints one `SELFTEST` line on serial and marks a
  healthy app valid. Nothing new reaches BLE or LAN.

**What the app must do.** Nothing, unless it adds OTA. An app that adds OTA
sends `OTA_BEGIN` with the size and SHA-256 of the `.bin`, then chunks of at
most `max_chunk` bytes at offset `next`, then `OTA_END` with a 120 s timeout,
then `REBOOT`. On any error it starts again with `OTA_BEGIN`. It never pauses
more than 30 s between chunks, or the device drops the upload. It shows the
error detail to the owner and never retries a rejected image.

## BREAKING. Gauge validity tokens, pms_status 6, created_by and repo URLs (yharby/contract-bump, issues #28 #39 #111)

**Needs app update.** Every board needs a matched reflash with the app build
that bundles the new templates. Firmware moves to `idf-cores3-parquet-v6.22`
and `idf-waveshare-parquet-v2.16`. The Waveshare dictionary moves to
`waveshare-sim7670g-telemetry-v8`. Schemas, columns, field order, LIVE keys
and decimals do not change. Old archives are not read (owner decision 14).

**What changed.**

- Waveshare validity tokens (#28). `battery_mv` reads
  `battery_installed_vcell_read_ok`, `battery_percent` reads
  `battery_installed_soc_read_ok_range_0_100` and `battery_soc_raw_percent`
  reads `battery_installed_soc_read_ok_uncapped`. The old token
  `battery_installed_gauge_read_ok` claimed both words had to read, which the
  code never required. Only the field table moves, so the Waveshare `dict`
  moves. Its `shipped.lock` gains a `baseline` release that names this entry.
- Waveshare `pms_status` gains class 6 `sleeping` (#39). It is reserved for the
  PMS duty cycle. No image writes it yet. CoreS3 stays at 0 to 4.
- Parquet `created_by` is `opensensor-space-firmware version 0.3 (build
  <firmware>)` on both boards (#111). It was `m5stack-aq-parquet version 0.2`
  on CoreS3 and `aq-parquet version 0.1` on Waveshare. The partial rebuild
  tool writes `opensensor-space-firmware rebuild_partial version 1`.
- Pinned URLs use the renamed repository,
  `https://raw.githubusercontent.com/walkthru-earth/opensensor-space-firmware/<commit>/...`
  (#111). The template embeds the dictionary URL, so both `desc` digests move.
  The CoreS3 `dict` does not.

| Board | New `dict` | Old `dict` | New `desc` | Old `desc` |
| --- | --- | --- | --- | --- |
| CoreS3 | `3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9` (unchanged) | same | `4dd6c4b1ef19187ed2c011ab86018e43be0f28edc3af63a0f6a27b70ff203ef3` | `1c9511bd6836876bf90bbdbe3224b00bd5d176e0fdd5293d5ee6dd73ef6ea45a` |
| Waveshare | `a8605aafb6f76b794e9e7fb32927be6d203afeeb14527206c0e49c1eb0436809` | `50a53393e940be182ded0b1119de6ac6d9521e7d28dfd244a24666ccf2a616c7` | `d4e4fa499e20c414b3b1fd61343982e5735687d67cfb8b4591efaa5ed5f96bd4` | `1180e7273bf1dd4cce94ba02b84af61bdddeeb11dc7ddcef61967aca7031c472` |

Published files, byte exact, SHA-256 equal to the new `desc`.

- `docs/shared/templates/m5stack-cores3/3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9.json`
- `docs/shared/templates/waveshare-esp32-s3-sim7670g/a8605aafb6f76b794e9e7fb32927be6d203afeeb14527206c0e49c1eb0436809.json`

**Why.** Owner decisions of 2026-10-27. One PR moves `dict` and `desc` once
for all four changes.

**What the app must do.**

1. Copy both published files byte for byte into the bundled templates and pin
   each SHA-256 to the new `desc`. Drop the old Waveshare `dict` and both old
   `desc` entries.
2. Accept the new Waveshare `dict` in the LIVE layout table. The keys and
   decimals equal those of `waveshare-sim7670g-telemetry-v7`.
3. Add `pms_status` codes 5 `model-mismatch` and 6 `sleeping` to `PmsStatus`.
   Today `PmsStatus.fromCode` has 0 to 4, so a Waveshare board that reports 5
   shows as waiting. Treat 5 and 6 as not ready, PM values are null for both.
   Read the names from the template `classification:classes`.
4. If the app matches `created_by`, match the prefix
   `opensensor-space-firmware version `. Never parse it for identity, use the
   `opensensor` footer key.
5. Show the `dictionary_uri` and describedby links only. They now name
   `walkthru-earth/opensensor-space-firmware`. Trust the digests, never the
   URL.
6. `location_source` 3 `phone` (#83) is unchanged. The class was already in
   both templates. No image writes it yet, see #83.

## Settings no longer read per-key values (issue #111)

**No app update needed.** Wire, `GET_CONFIG` and `SET_CONFIG` do not change.

**What changed.** A board with no valid `cfg` settings record now does a
first boot. It gets a new random PIN and LAN token, Wi-Fi off and default
location and NTP, and seeds a fresh record. It no longer reads the per-key
values that firmware before the `cfg` record stored. No real board has them in
the `oscfg` namespace. Per-key writes left the firmware in 6727547, the
commit that added the record, and `oscfg` was first used in b37a76b two weeks
later. The log line for a damaged record is now
`CONFIG BLOB invalid=true fallback=defaults` instead of `fallback=legacy`.
Nothing in NVS is erased.

**Why.** No backward compatibility (owner decision 14). The fallback was dead
code on every board.

**What the app must do.** Nothing. If a damaged record ever shows up, the
board looks freshly reset and needs pairing and Wi-Fi setup again, as before.

## BREAKING. Station becomes Thing, native geometry column and geo footer key (feat/thing-ab, issue #83)

**Needs app update.** Every board needs a matched reflash with the app build
that reads the Thing footer, the `thing` INFO key and the new location
columns. Old archives are not read (owner decision 14), the owner wipes them
after the reflash.

**What changed.** The firmware follows stac-opensensor commit
`4408c4e52366bb3d154d22bbfffc88ff09aed6f1` (bridge decisions 31 to 35).

- Station is now Thing (decision 31). The footer group `station` is
  `thing`, with `id`, `device_id`, `board`, `deployment_id` and a new required
  `mobility`. BLE `info` and LAN HELLO name the id `thing` instead of
  `station`. The mDNS TXT record is `thing=<uuid>`. Hive paths start
  `thing=<uuid>/` instead of `station=<uuid>/`, for dated and unsynced files.
  NVS holds the id in `parquet/thing`, so the first boot of this image mints a
  new Thing id. The old `parquet/station` key stays in flash and is never read.
- `thing.mobility` is `fixed` (default) or `moving`. It is a new `SET_CONFIG`
  key, `GET_CONFIG` page 1 returns it as `{"thing":{"mobility":"fixed"}}` after
  the `location` object, and a change splits the file like a location change.
- `thing.board` is the board slug of the template folder,
  `m5stack-cores3` or `waveshare-esp32-s3-sim7670g`. The free text board name
  is the template title. `firmware.boot_id` is the 32 hex boot id that also
  appears in the file name.
- `h3_center_lat_e7` and `h3_center_lon_e7` are gone (decision 32). Their
  places hold `location_source` (INT32 annotated `INTEGER(8,false)`, so UINT8)
  and `geometry` (BYTE_ARRAY with the Parquet `GEOMETRY` logical type, no crs,
  so OGC:CRS84). `geometry` is a 2D little endian WKB Point of 21 bytes at
  the H3 cell centre, null exactly when `h3_cell_id` is null. Its column chunks
  carry `GeospatialStatistics` and no min or max.
- `location_source` codes are 0 none, 1 configured, 2 gnss, 3 phone, null when
  the row has no location. The template lists them as `classification:classes`.
  This firmware only writes 1, it has no GNSS or phone location path yet.
- `location.phone_cell` is a reserved `SET_CONFIG` key for source 3, the
  phone's own fix. The board will coarsen it to `location.resolution`, keep it
  in RAM only and fall back to `location.cell` when it is cleared or on
  reboot. The app may show the key now but must not send it until a firmware
  release says it is accepted. Until then the board rejects it like any
  unknown key, with `ERROR` 12 and `detail` `location.phone_cell`, and the
  whole request changes nothing, so never batch it with other keys.
- A second footer key `geo` holds compact GeoParquet 2.0 JSON,
  `{"version":"2.0.0","primary_column":"geometry","columns":{"geometry":{"encoding":"WKB","geometry_types":["Point"],"bbox":[xmin,ymin,xmax,ymax]}}}`.
  The bbox is left out when the file has no location. A file holds exactly the
  `opensensor` and `geo` keys.
- The default maximum H3 resolution moves from 5 to 8 (about 0.74 km2 on
  average). Locations already saved keep their stored resolution.
- The validity predicate of the four location columns is `location_present`.
- The Thing release is a fresh field table baseline on both boards (owner
  answer to bridge question 36, 2026-10-26). Every `field_id` is a plain
  1-based position. Removing the two H3 centre columns changes the meaning of
  exactly four ids. CoreS3 ids 80 and 81 were `h3_center_lat_e7` and
  `h3_center_lon_e7` and are now `location_source` and `geometry`. Waveshare
  ids 55 and 56 change the same way. Every other id keeps its column. The app
  must still not key on any id from an earlier dictionary, take ids from the
  new template only. From this baseline the
  rule is append only again.
- Template columns follow the spec spelling. `h3_cell_id` is `int64` with role
  `referenceInformation`, `h3_resolution` is `int32` with role
  `referenceInformation`, `location_source` is `uint8` with role
  `qualityInformation` and aggregate `mode`, `geometry` is type `geometry` with
  role `coordinate` and no unit. The data asset has
  `table:primary_geometry` `geometry`.
- Only dated `data_HHMM_` files are meant for publication. Unsynced files stay
  in the local archive.

| | CoreS3 | Waveshare V2 |
| --- | --- | --- |
| Firmware | `idf-cores3-parquet-v6.21` | `idf-waveshare-parquet-v2.15` |
| Schema | `cores3-telemetry-v6` | `waveshare-sim7670g-telemetry-v6` |
| Dictionary | `cores3-telemetry-v7` | `waveshare-sim7670g-telemetry-v7` |
| Columns | 81 | 62 |
| `dict` | `3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9` | `50a53393e940be182ded0b1119de6ac6d9521e7d28dfd244a24666ccf2a616c7` |
| `desc` | `1c9511bd6836876bf90bbdbe3224b00bd5d176e0fdd5293d5ee6dd73ef6ea45a` | `1180e7273bf1dd4cce94ba02b84af61bdddeeb11dc7ddcef61967aca7031c472` |

LIVE keys and decimals are unchanged, neither new column has a LIVE key.

**Why.** The ecosystem names the monitored object a Thing, which may move.
A native GEOMETRY column lets DuckDB, GDAL and Iceberg v3 read the location
without a custom decoder, and the H3 cell stays the privacy unit.

**What the app must do.** Read `thing.id` instead of `station.id` and the
`thing` key from `info`, HELLO and mDNS TXT. Archive under `thing=<uuid>/`.
Read `thing.mobility` and offer `thing.mobility` in settings. Read the
location from `geometry` (WKB Point, x is longitude) and `location_source`,
and use the `geo` key for the file bbox. Send resolution 8 as the default.
Bundle the new templates by `desc` and resolve every column by name or by the
new `field_id` values only.

## BREAKING. One versioned opensensor footer key (fix/88-opensensor-footer, issue #88)

**Needs app update.** Every board needs a matched reflash with the app build
that reads the new footer. An app that reads the old flat keys finds none of
them in a new file.

**What changed.** Every telemetry Parquet file now has exactly one key value
entry, `opensensor`. Its value is compact UTF-8 JSON that follows
stac-opensensor `json-schema/footer.json` v0.1.0 (commit a56dfb0, pinned in
`tools/stac_opensensor/`). The members come in the schema's property order,
and every number is a JSON number, not text. Every old flat key is gone, with
no `opensensor:template_*` keys either. `file.rotation_interval_s` is at most
3600. The firmware identity moves to `idf-cores3-parquet-v6.20` and
`idf-waveshare-parquet-v2.14`. Both `dict` and both `desc` digests are
unchanged, and so are the columns, the LIVE keys and the wire.

**Why.** The owner's stac-opensensor footer schema replaces about 40 flat text
keys with one versioned document that a host validates in one step and that
links each file to its board template by URL and digest.

**What the app must do.** Read `opensensor`, parse it as JSON, check
`version` is `0.1.0`, and take values by path from the table below. Use
`template.href` and `template.sha256` to fetch and verify the board template,
which carries the column units and code meanings. Mobile #205 reads only this
key. It finds the template by `template.sha256` first, then by
`dictionary.sha256`, and moves from `station_id` and `purpose` to `station.id`
and `file.purpose`. This PR and mobile #205 merge as one pair. A file without
the key is an old archive, and the owner wipes those after the reflash.

| Old key | New JSON path |
| --- | --- |
| `schema_version` | `firmware.schema` |
| `device_id` | `station.device_id` |
| `station_id` | `station.id` |
| `boot_id` | `firmware.boot_id` |
| `firmware` | `firmware.version` |
| `dictionary_version` | `dictionary.version` |
| `dictionary_uri` | `dictionary.uri` |
| `dictionary_sha256` | `dictionary.sha256` (the `dict` digest) |
| `acquisition_config_id` | `acquisition.config_id` |
| `acquisition_config` | `acquisition.config` (JSON text, as before) |
| `deployment_id` | `station.deployment_id` |
| `calibration_id` | `acquisition.calibration_id` |
| `time_semantics` | `acquisition.time_semantics` |
| `rotation_interval_s` | `file.rotation_interval_s` (number) |
| `row_groups` | `file.row_groups` (number) |
| `row_group_rows_max` | `file.row_group_rows_max` (number) |
| `compression` | `file.compression` |
| `purpose` | `file.purpose` |
| `board` | `station.board` |
| `sample_interval_ms` | `acquisition.sample_interval_ms` (number) |
| none | `version` (`0.1.0`) |
| none | `template.href` (raw URL of the board template for this `dict` at a pinned commit, #89) |
| none | `template.sha256` (the `desc` digest) |

**Dropped, no slot in the spec.** Each key below is dropped with no alias and
no dual write. `footer.json` v0.1.0 has no member for it, and the reason
column says where a reader finds the information now.

| Old key | New JSON path | Reason |
| --- | --- | --- |
| `h3_cell_id` | dropped | Already in every row, column `h3_cell_id` |
| `h3_resolution` | dropped | Already in every row, column `h3_resolution` |
| `h3_center_units` | dropped | Rows carry `h3_center_lat_e7` and `h3_center_lon_e7`, units are in the board template |
| `h3_max_resolution` | dropped | Lost from the file, rows keep the actual resolution |
| `location_source` | dropped | Lost from the file, the location source is fixed by firmware |
| `country_iso3166_1_alpha2` | dropped | Lost from the file, no country slot in the spec |
| `country_source` | dropped | Lost from the file, no country slot in the spec |
| `reconciliation_anchor_mono_us` | dropped | Rows carry `clock_anchor_mono_us`. The old footer anchor also covered earlier rows in the same file. A host takes it from a later row with the same `boot_id`, except when the file was that boot's last |
| `reconciliation_anchor_utc_ns` | dropped | Rows carry `clock_anchor_utc_us`. The old footer anchor also covered earlier rows in the same file. A host takes it from a later row with the same `boot_id`, except when the file was that boot's last |
| `reconciliation_anchor_source` | dropped | Rows carry `clock_status`. The old footer anchor also covered earlier rows in the same file. A host takes it from a later row with the same `boot_id`, except when the file was that boot's last |
| `clock` | dropped | `clock_status` classes in the board template |
| `durability` | dropped | Lost, it was a fixed text note |
| `pms_status` | dropped | `pms_status` classes in the board template |
| `light_status` (CoreS3) | dropped | `light_status` classes in the board template |
| `proximity_status` (CoreS3) | dropped | `proximity_status` classes in the board template |
| `gauge_status` (Waveshare) | dropped | `gauge_status` classes in the board template |
| `battery_health_state` (Waveshare) | dropped | `battery_health_state` classes in the board template |
| `pm25_batch_candidate_status` (Waveshare) | dropped | `pm25_batch_candidate_status` classes in the board template |
| `battery_presence` (Waveshare) | dropped | Still in `acquisition.config` as `battery_presence` |
| `sensor_model` (Waveshare) | dropped | Lost as a key, `acquisition.config` keeps `pms_model` |
| `magnetic_units` (CoreS3) | dropped | Lost, it was a board text note |
| `unavailable` | dropped | Lost, it was a board text note |
| `gauge_status_flags` (Waveshare) | dropped | Lost, it was a board text note on the bit layout |
| `battery_minutes_to_empty` (Waveshare) | dropped | Lost, it was a board text note |
| `pm25_batch_candidate_formula` (Waveshare) | dropped | Lost, it was a board text note |
| `pm25_batch_candidate_validation` (Waveshare) | dropped | Lost, it was a board text note |
| `hardware_revision` (Waveshare) | dropped | Lost as a key, `station.board` names the revision |
| `storage_bus` (Waveshare) | dropped | Lost, it was a board text note |

**Gap, rebuilt partial files.** `tools/rebuild_partial.py` writes no
`opensensor` key. Its source is a `.partial` file cut before the footer, so
there is no `opensensor` footer to carry over. Every row holds `device_id`,
`boot_id_hi` and `boot_id_lo`, but the partial bytes do not hold
`station.id`, `acquisition.sample_interval_ms` or `acquisition.time_semantics`,
and `file.purpose` has no value for a rebuilt file. The tool keeps its host side
`rebuild_*` provenance keys, so mobile #205 sees a rebuilt file as an old
archive with no `opensensor` key. A source that still has its footer is copied
byte for byte and keeps its `opensensor` key. Closing this gap needs a spec
change, for example a rebuilt `file.purpose` value, and is raised with the
owner.

**Example footers.** The ids are placeholders. CoreS3 writes 1663 bytes and
Waveshare 2287 for a one hour LZ4 file with four row groups.

```json
{"version":"0.1.0","station":{"id":"00000000-0000-4000-8000-000000000000","device_id":"0123456789ab","board":"CoreS3 ESP32-S3 rev0.2","deployment_id":"unknown"},"firmware":{"version":"idf-cores3-parquet-v6.20","schema":"cores3-telemetry-v5","boot_id":"0123456789abcdef0123456789abcdef"},"dictionary":{"sha256":"4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94","version":"cores3-telemetry-v6","uri":"https://raw.githubusercontent.com/walkthru-earth/aq-parquet/ada95144af0cf5191e95a35d0f80768fe58ac73b/firmware/esp-idf-cores3/bringup/telemetry_fields.inc"},"template":{"href":"https://raw.githubusercontent.com/walkthru-earth/aq-parquet/1f37edf350ae5efab0caa59ab4ceedd07d0028e5/docs/shared/templates/m5stack-cores3/4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94.json","sha256":"bb0ab0a3eaafb05e45bbbf5216194ab808110df92e6ee277c8ef2af6f2f314b0"},"acquisition":{"sample_interval_ms":10000,"time_semantics":"event_time_utc_us estimates snapshot start; collection_completed_mono_us bounds sequential reads; pms_received_mono_us is last checksum-valid UART frame receipt, not sensor phenomenon time; result/ingestion time and clock uncertainty unknown; no retroactive UTC assignment","config_id":"cores3-acquisition-v3","config":"{\"sample_interval_ms\":10000,\"pms_warmup_us\":30000000,\"pms_stale_after_ms\":5000,\"pms_uart_rx\":18,\"pms_uart_tx\":17,\"pms_baud\":9600,\"m5unified\":\"0.2.26\",\"esp_idf\":\"6.1\",\"ltr553\":\"raw-v1\",\"snapshot\":\"latest-available-not-average\"}","calibration_id":"unknown"},"file":{"rotation_interval_s":3600,"row_groups":4,"row_group_rows_max":90,"compression":"LZ4_RAW","purpose":"telemetry"}}
```

```json
{"version":"0.1.0","station":{"id":"00000000-0000-4000-8000-000000000000","device_id":"0123456789ab","board":"Waveshare ESP32-S3-SIM7670G-4G V2.0 ESP32-S3 rev0.2","deployment_id":"unknown"},"firmware":{"version":"idf-waveshare-parquet-v2.14","schema":"waveshare-sim7670g-telemetry-v5","boot_id":"0123456789abcdef0123456789abcdef"},"dictionary":{"sha256":"6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb","version":"waveshare-sim7670g-telemetry-v6","uri":"https://raw.githubusercontent.com/walkthru-earth/aq-parquet/ada95144af0cf5191e95a35d0f80768fe58ac73b/firmware/esp-idf-waveshare-sim7670g/logger/telemetry_fields.inc"},"template":{"href":"https://raw.githubusercontent.com/walkthru-earth/aq-parquet/1f37edf350ae5efab0caa59ab4ceedd07d0028e5/docs/shared/templates/waveshare-esp32-s3-sim7670g/6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb.json","sha256":"7f2bbf5314ce8d6f4d0e5ee518991a9c3d43ab7b66d973e8a5921e811059872a"},"acquisition":{"sample_interval_ms":10000,"time_semantics":"event_time_utc_us estimates snapshot start; collection_completed_mono_us bounds sequential reads; pms_received_mono_us is last checksum-valid UART frame receipt, not sensor phenomenon time; result/ingestion time and clock uncertainty unknown; no RTC anchor and no retroactive UTC assignment","config_id":"waveshare-sim7670g-acquisition-v3","config":"{\"sample_interval_ms\":10000,\"pms_warmup_us\":30000000,\"pms_stale_after_ms\":5000,\"pms_uart_rx\":1,\"pms_uart_tx\":2,\"pms_baud\":9600,\"pms_model\":\"PMS5003T\",\"battery_presence\":\"explicit-owner-configuration\",\"battery_percent\":\"integer-percent-truncated-capped-at-100\",\"snapshot\":\"latest-available-not-average\",\"sensor_identity\":\"owner-provisioned-nvs-and-per-row\",\"batch_candidate\":\"off-by-default-not-cairo-validated\",\"battery_health\":{\"source\":\"max17048-vcell\",\"external_power_mv\":4240,\"external_power_hysteresis_mv\":20,\"low_enter_mv\":3500,\"critical_enter_mv\":3350,\"hysteresis_mv\":75,\"debounce_samples\":3,\"settling_minutes\":60,\"calibration\":\"uncalibrated-defaults\",\"critical_action\":\"finalize-open-file-once\"}}","calibration_id":"unknown"},"file":{"rotation_interval_s":3600,"row_groups":4,"row_group_rows_max":90,"compression":"LZ4_RAW","purpose":"telemetry"}}
```

**Query.** DuckDB reads one value per file like this.

```sql
SELECT file_name,
       decode(value)::JSON ->> '$.firmware.version' AS firmware,
       (decode(value)::JSON ->> '$.acquisition.sample_interval_ms')::INTEGER AS period_ms
FROM parquet_kv_metadata('station=*/**/*.parquet')
WHERE decode(key) = 'opensensor';
```

**Proof.** `telemetry-contract-test` and `waveshare-contract-test` build the
footer through `footer::build`, validate it against the pinned `footer.json`
with format checks, match its key order to the example, write a real file and
read back exactly one key. Six mutations must fail, a stray key, a number as
text, a wrong `desc`, a missing field, rotation over 3600 and an extra
member. `logger-footer-test` pins the exact bytes and the escaping.

## BREAKING. Dictionary and template URLs pinned to commits (fix/89-pin-uris, issue #89)

**Needs app update.** Every board needs a matched reflash with the app build
that bundles the new templates. The firmware identity moves to
`idf-cores3-parquet-v6.19` and `idf-waveshare-parquet-v2.13`. Both `dict`
digests are unchanged. Both `desc` digests move, because the template embeds
the dictionary URL.

**What changed.**

- The footer `dictionary_uri` (`kDictionaryUri`) and the template
  `describedby` href are now the same raw GitHub URL at a full 40 hex commit,
  no longer a blob URL on `main`. The bytes at the URL hash to `dict`.
- New `kTemplateHref` in `telemetry_contract.h`, the raw published template at
  a full commit whose bytes hash to `desc`. It is outside the template, so it
  never moves `desc`. The footer carries it once #88 lands, nothing on the
  wire carries it yet.
- `pixi run pinned-uris-test` fails on a `main`, branch or tag URL, a short
  sha, a commit that is not on `main` and a commit whose bytes miss the
  digest.

| Board | `dict` (unchanged) | New `desc` | Old `desc` |
| --- | --- | --- | --- |
| CoreS3 | `4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94` | `bb0ab0a3eaafb05e45bbbf5216194ab808110df92e6ee277c8ef2af6f2f314b0` | `1b7d969abb670579cd1f34f0bd7e224f66b120ed178fbb2fcf024e14a46c3f08` |
| Waveshare | `6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb` | `7f2bbf5314ce8d6f4d0e5ee518991a9c3d43ab7b66d973e8a5921e811059872a` | `e6b32af089b5c0b8389999a09b4a81ffe36d15f908a2002765025f78853b7d32` |

Published files, byte exact, SHA-256 equal to the new `desc`.

- `docs/shared/templates/m5stack-cores3/4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94.json`
- `docs/shared/templates/waveshare-esp32-s3-sim7670g/6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb.json`

The file paths keep their names because `dict` is unchanged. Only the bytes
and `desc` move, and `index.json` maps the new `desc` values.

| Board | `kDictionaryUri` | `kTemplateHref` |
| --- | --- | --- |
| CoreS3 | `https://raw.githubusercontent.com/walkthru-earth/aq-parquet/ada95144af0cf5191e95a35d0f80768fe58ac73b/firmware/esp-idf-cores3/bringup/telemetry_fields.inc` | `https://raw.githubusercontent.com/walkthru-earth/aq-parquet/1f37edf350ae5efab0caa59ab4ceedd07d0028e5/docs/shared/templates/m5stack-cores3/4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94.json` |
| Waveshare | `https://raw.githubusercontent.com/walkthru-earth/aq-parquet/ada95144af0cf5191e95a35d0f80768fe58ac73b/firmware/esp-idf-waveshare-sim7670g/logger/telemetry_fields.inc` | `https://raw.githubusercontent.com/walkthru-earth/aq-parquet/1f37edf350ae5efab0caa59ab4ceedd07d0028e5/docs/shared/templates/waveshare-esp32-s3-sim7670g/6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb.json` |

**Why.** A URL on `main` moves on, so the bytes behind it stop matching the
digest. A commit URL always serves the bytes the digest names.

**What the app must do.**

1. Copy both published files byte for byte into the bundled templates and pin
   each full SHA-256 to the new `desc`. Drop the old `desc` entries.
2. Resolve templates by `desc` first, then `dict`, as before. A board on
   v6.19 or v2.13 reports the new `desc` prefix in `info.desc`.
3. Show or follow `dictionary_uri` only as a link. Trust `dictionary_sha256`
   and `desc`, never the URL. Files written before this change carry a blob
   URL on `main`, which may have moved since.

## BREAKING. Board template over GET_DESCRIPTOR 0x11 and `info.desc` (fix/87-get-descriptor, issue #87)

**Needs app update.** Every board needs a matched reflash with the app build
that reads `info.desc` and knows opcode `0x11`. The firmware identity moves to
`idf-cores3-parquet-v6.17` and `idf-waveshare-parquet-v2.11`. Both `dict`
digests and both `desc` digests are unchanged, so files, LIVE profiles and
cached templates keep working.

**What changed.**

- `info` (BLE `info` characteristic and LAN `HELLO`) gains `"desc"`, the first
  16 hex characters of the board descriptor digest, right after `"dict"`. It is
  always present. The whole document stays under 400 bytes.
- New opcode `0x11` `GET_DESCRIPTOR` over BLE and LAN. The request is the
  opcode, then `offset` u32 and `length` u16, little-endian, 7 bytes in all.
- New frame `0x4F` `DESCRIPTOR_CHUNK`, `total` u32, `offset` u32, then up to
  `min(length, total − offset, payload_max − 9)` template bytes. BLE
  `payload_max` is the negotiated MTU minus 3, up to 512, so a chunk is at
  most 503 bytes over BLE and 1015 over LAN. The board only sends it as the
  reply to a `GET_DESCRIPTOR`, never unsolicited.
- New error code 17, no descriptor, for an image built without a template.
  Other failures reuse codes the app knows. The board checks in this order
  and answers the first match. `ERROR` 1 `detail="descriptor"` for a request
  that is not 7 bytes, then `ERROR` 17, then `ERROR` 1 `detail="length"` for
  length 0, then `ERROR` 6 `detail="offset"` for an offset at or past
  `total`, then `ERROR` 7 `detail="mtu"` when the link budget cannot hold a
  byte.

**Why.** The app needs the board template (the `OpenSensorTemplate` JSON) to describe
a station without a network. The board already carries it in flash, and now
serves it.

**What the app must do.**

1. Read `info.desc`. If the app already holds a template whose SHA-256 starts
   with that prefix, skip the download.
2. Otherwise download by request, one chunk per request. Send offset 0, take
   `total` from the reply, then ask for the next missing offset until all
   `total` bytes are in. The board keeps no state between requests, so a lost
   or late reply costs one more request for the same offset, and any missing
   range can be asked for again later. Drop a chunk whose offset the app did
   not ask for. If `total` changes, drop the bytes and start over from offset
   0 once, and fail the download if it changes again.
3. Hash the exact bytes, without a trailing NUL and without reformatting. The
   full `desc` is the SHA-256 of these bytes. The template cannot carry its own
   hash, so check the hex digest twice. First its first 16 characters must
   equal `info.desc`. Then the full 64 hex must equal the template SHA-256 the
   app trusts, from the Parquet footer or the `file:checksum` of the template
   link on the station Collection. Discard the bytes on any mismatch.
4. Treat `ERROR` 17 as a board with no template and fall back to a bundled
   copy, such as the published file in [`docs/shared/templates`](templates/README.md)
   whose SHA-256 is the board `desc` (#86). Treat `ERROR` 7 `detail="mtu"` as a link to retry after a larger MTU.

The host tool does the same with
`pixi run ble-sync descriptor --out <file>`, and with `--expect <64 hex>` for
the full check.

## Board templates published byte exact (fix/86-publish-templates, issue #86)

**App update needed, no reflash.** Nothing on the board, BLE or LAN changes.

**What changed.** The generated board template of each board is now published
in [`docs/shared/templates`](templates/README.md), exactly the `kTemplateJson`
bytes the board embeds, minified with no final newline. The SHA-256 of each
file is the board `desc`. `index.json` maps each `dict` to the board, schema
name, template `href` and `desc` under `templates`, and each `desc` to the
board, `dict` and `href` under `by_desc`. Only the current `dict` per board is
published, older digests are dropped. The dict digests, `desc`, columns, LIVE
keys and firmware identities are unchanged.

| Board | Published file | `desc` |
| --- | --- | --- |
| CoreS3 | `templates/m5stack-cores3/4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94.json` | `1b7d969abb670579cd1f34f0bd7e224f66b120ed178fbb2fcf024e14a46c3f08` |
| Waveshare | `templates/waveshare-esp32-s3-sim7670g/6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb.json` | `e6b32af089b5c0b8389999a09b4a81ffe36d15f908a2002765025f78853b7d32` |

**Why.** The app bundles hand written template bytes today, whose hashes are
not `desc`. With the generated bytes published, the app and the firmware hold
one template per board, and the app can match it by `desc`.

**What the app must do.** Replace both bundled templates with these files,
copied verbatim (no reformat, no added newline). Resolve a board template by
`desc` first through `by_desc`, then by `dict` through `templates`. Read LIVE
keys through `firmware.live_keys` of the template, which matches the board
LIVE key order.

## BREAKING. AQ wire, NVS and internal names move to OpenSensor (fix/93-renames, issue #93)

**Needs app update.** Every board needs a matched reflash with the app build
that knows the new names. An app on the old names finds no board on LAN and
no service on BLE.

**What changed.** Every name the app, the host tools or a stored blob depends
on moves from its AQ form to an OpenSensor form, with no backward
compatibility. Port 47390, the mDNS TXT keys, the GATT attribute order and
payloads, the `parquet` NVS namespace and every key inside a namespace are
unchanged. Schema names, property ids, URNs, columns, footer keys, LIVE keys
and both `info.dict` digests are unchanged too, so files and LIVE profiles
keep working. The firmware identity moves to `idf-cores3-parquet-v6.16` and
`idf-waveshare-parquet-v2.10`. Both `desc` digests are unchanged.

| What | Old | New |
| --- | --- | --- |
| mDNS service type | `_aqsync._tcp` | `_ossync._tcp` |
| LAN handshake magic | `AQS1` | `OSS1` |
| GATT base UUID | `c0a5e9f0-XXXX-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-XXXX-47ed-8e0d-59994199b680` |
| GATT service (0001) | `c0a5e9f0-0001-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0001-47ed-8e0d-59994199b680` |
| GATT `info` (0002) | `c0a5e9f0-0002-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0002-47ed-8e0d-59994199b680` |
| GATT `status` (0003) | `c0a5e9f0-0003-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0003-47ed-8e0d-59994199b680` |
| GATT `live` (0004) | `c0a5e9f0-0004-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0004-47ed-8e0d-59994199b680` |
| GATT `control` (0005) | `c0a5e9f0-0005-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0005-47ed-8e0d-59994199b680` |
| GATT `response` (0006) | `c0a5e9f0-0006-4b1a-9c3e-2d7f8a6b4e01` | `255f595e-0006-47ed-8e0d-59994199b680` |
| Advert service data UUID | `c0a5e9f0-0001-…` | `255f595e-0001-…` |
| GATT service name | `AQ Sync` | `OpenSensor Sync` |
| NVS config namespace | `aqcfg` | `oscfg` |
| NVS coredump namespace | `aqdump` | `osdump` |
| Serial and LOG_TAIL tags | `AQ BOARD`, `AQ CONFIG`, `AQ DIAG`, `AQ ERROR`, `AQ GAUGE`, `AQ MEMORY`, `AQ OWNER_PIN`, `AQ PMS`, `AQ READY`, `AQ TF`, `AQ WIFI_PROFILE` | `OS BOARD`, `OS CONFIG`, `OS DIAG`, `OS ERROR`, `OS GAUGE`, `OS MEMORY`, `OS OWNER_PIN`, `OS PMS`, `OS READY`, `OS TF`, `OS WIFI_PROFILE` |
| DIAG task names | `aq-lan`, `aq-board`, `aq-wdt`, `aq-diagnostic` | `os-lan`, `os-board`, `os-wdt`, `os-diagnostic` |
| DIAG BLE error key | `aq_ble_error` | `os_ble_error` |
| Kconfig symbols | `CONFIG_AQ_LOGGER_WORKER_WDT*`, `CONFIG_AQ_LOGGER_BENCH_STALL`, `CONFIG_AQ_LOG_PERSIST_*`, `CONFIG_AQ_PM_DFS_*` | `CONFIG_OS_` with the same suffix, no rename shim, an old saved value is dropped and the default applies |
| Release image names | `aq_cores3-bringup-<tag>.bin`, `aq_waveshare-logger-<tag>.bin` | `opensensor_cores3-bringup-<tag>.bin`, `opensensor_waveshare-logger-<tag>.bin` |
| Firmware identity | `idf-cores3-parquet-v6.15`, `idf-waveshare-parquet-v2.9` | `idf-cores3-parquet-v6.16`, `idf-waveshare-parquet-v2.10` |

`PARQUET ...` serial lines keep their names.

**The `oscfg` namespace starts empty.** Nothing is copied from `aqcfg`, so
after the reflash the board loses every stored setting, the pairing mode and
PIN, the display flag, Wi-Fi on, the SSID and password, the `lan.on` switch
(back to its default of on), the LAN sync token, the sensor identity
(`sensor.vendor`, `sensor.model`, `sensor.serial`, `sensor.batch_candidate`),
the location and the NTP settings. The pairing mode, PIN and display flag go
back to the first boot default. Until the sensor identity is set again,
Waveshare files carry no sensor identity and `pm25_batch_candidate_status`
stays 0, disabled. Provision all of them again and pair again, as on a new
board. The station UUID and the saved codec live in `parquet` and stay.

**Pair again cleanly.** Bonds survive the reflash and the phone may cache the
old GATT table, so forget the board in the phone's Bluetooth settings and send
`ble.clear_bonds=1` before pairing again.

**The old namespaces stay in flash.** The firmware never reads or erases
`aqcfg` and `aqdump`, so they still hold the old Wi-Fi password and LAN token.
Only a full flash erase removes them, and that also erases the station UUID.

**Why.** The product is OpenSensor. The owner dropped backward compatibility on
2026-10-26, so the wire and stored names move now instead of carrying two
names.

**What the app must do.** Browse `_ossync._tcp`, send `OSS1` in the LAN
handshake, use the new GATT UUIDs for the service, every characteristic and the
advert service data filter, match the `OS ` tags when it parses LOG_TAIL lines,
and run first time provisioning again after the reflash.

## Board template and desc digest in the firmware (fix/85-template-generator, issue #85)

**No app update needed yet.** A matched reflash brings the template, nothing
on BLE or LAN changes.

**What changed.** Each board now embeds one stac-opensensor v0.1.0 board
template, a minified JSON built on the host from `telemetry_fields.inc`,
`telemetry_semantics.inc`, the new `telemetry_classes.inc` (code and boolean
column classes, such as `pms_status` 0 `missing` with `nodata`) and the board
title and keywords. `desc` is the SHA-256 of exactly the embedded bytes. The
`parquet schema` console command now ends its BEGIN line with `desc=<sha256>
desc_bytes=<n>`. The dict digests, the Parquet files, LIVE keys and every BLE
reply other than the firmware identity are unchanged. The firmware identity
moves to `idf-cores3-parquet-v6.15` and `idf-waveshare-parquet-v2.9`, the
first builds that carry `desc`.

- CoreS3 `desc` `1b7d969abb670579cd1f34f0bd7e224f66b120ed178fbb2fcf024e14a46c3f08`,
  29,244 bytes, dict `4f80c26c...`.
- Waveshare `desc` `e6b32af089b5c0b8389999a09b4a81ffe36d15f908a2002765025f78853b7d32`,
  23,284 bytes, dict `6f567b38...`.

**Why.** The STAC contract keys each board build by `desc`, so a reader can
fetch one document that says what every column means, with its unit, role,
classes, gates and ranges.

**What the app must do.** Nothing today. When #86 puts `desc` on the wire,
copy it verbatim and use it as the key for the template. Never hash a
re-serialized copy, the digest covers the exact bytes.

## Per field LIVE precision and new dictionary digests (fix/91-live-precision, issue #91)

**Needs app update.** Bench boards need a matched reflash with the app build
that knows the new digests.

**What changed.** Each `FIELD` row in `telemetry_fields.inc` now ends with
`decimals`, the digits a float prints after the point in LIVE, chosen from the
sensor resolution. Integer fields carry 0. LIVE floats used to print with one
decimal everywhere. Now CoreS3 prints `t` with two decimals (SHT20 steps 0.01
degC, still always null there) and `imu_t` and `rh` with one. Waveshare keeps
one decimal for `t` and `rh` (PMS5003T steps 0.1). Columns outside LIVE carry
decimals too, for example CoreS3 accelerometer `g` with three and gyro `deg/s`
with two, and MAX17048 state of charge on Waveshare with two. The value is
rounded, so `1.00` and `1.0` both mean one. LIVE keys, key order, the null
rule, the all-null overflow and every other key are unchanged.

The new row argument moves the `info.dict` digest on both boards, and the
dictionary string moves with it, to `cores3-telemetry-v6` and
`waveshare-sim7670g-telemetry-v6`. The schema strings stay at `-v5` because the
columns are unchanged.

- CoreS3 `4f80c26cde8d7ea78c2160225d98386009a8651d9a049b4bf68a75da96015e94`,
  firmware `idf-cores3-parquet-v6.14`.
- Waveshare `6f567b38fecc165f544626168931b3dc3d674482da87ed78cb0bec5bf3dc6ceb`,
  firmware `idf-waveshare-parquet-v2.8`.

The widest real LIVE object is 333 bytes on CoreS3 and 270 bytes on Waveshare,
and the all-null object is 265 and 211 bytes, all under 480.

**Why.** The STAC contract (bridge decision 7) needs each field's precision in
the dictionary, so the digest says how a value prints. One decimal hid the
resolution of the finer sensors.

**What the app must do.** Map the two new digests to the CoreS3 and Waveshare
LIVE profiles. Parse LIVE values as numbers, never by text width, and keep the
app's own display rounding. Drop the previous digests `e5060fb7…` and
`67688d0f…` with the reflash. A board that reports an unknown or retired digest
still syncs its files but shows no LIVE readings, there is no key fallback
(opensensor-space-mobile #184).

## LIVE sends every declared key, null for no reading (fix/91-live-overflow, issue #91)

**Needs app update.** Bench boards need a matched reflash with the app build
that reads this rule.

**What changed.** Every LIVE key a board declares in its dictionary is now in
every LIVE object, over BLE and LAN. A key with no usable reading (invalid,
unavailable, NaN or Inf, out of range for the wire unit, or text of 32
characters or more) is sent as JSON `null` instead of being left out. An
absent key now means only that the board has no such field. A row too large
for 480 bytes no longer leaves the previous snapshot cached. The board sends
the object with every declared key `null` for that sample, as both the LIVE
notification and the cached value, and logs
`PARQUET LIVE overflow bytes=<n> max=480` at most once an hour. The widest
real object is 332 bytes on CoreS3 and 270 bytes on Waveshare, so overflow is
not expected on these boards. LIVE keys, key order, value formats, the
`info.dict` digests and every other key are unchanged. Per field LIVE
precision follows in a separate #91 change with new digests.

**Why.** The STAC contract (bridge decision 5) needs the declared key set to
be visible in every sample, so a phone can tell a missing reading from a
field the board does not have. Before, an overflowing row was skipped, so
BLE and LAN kept serving the older sample as if it were current.

**What the app must do.** Treat `null` as no reading, never as zero. Treat a
declared key that is missing as not on this board. Parse by key name and
ignore keys you do not know. An object where every key is `null` is a sample
with no readings, for example after an overflow, so clear the live values
instead of keeping the last ones.

## BLE name prefix OS- and board neutral footer values (fix/90-board-neutral-config, issue #90)

**What changed.** CoreS3 and Waveshare now advertise `OS-xxxx` (OpenSensor)
instead of `AQ-xxxx`, and the mDNS host is `os-xxxx.local` instead of
`aq-xxxx.local`. The prefix is a board constant passed through
`ble::Identity`, so a future board may use another one. The service UUIDs,
`_aqsync._tcp`, `AQS1`, opcodes and every `info`, status and live key are
unchanged. The footer keys `sample_interval_ms`, `row_group_rows_max`,
`deployment_id` and `calibration_id` keep their names, units and decimal text
format, and their default values (`10000`, `90`, `unknown`). They now come
from the logger config, and `sample_interval_ms` is the live sampling period
of the board that wrote the file.

**Why.** The shared logger must not carry one product name, so a new board
can ship with its own cadence, ids and prefix.

**What the app must do.** Stop filtering the scan with `AqGatt.NAME_PREFIX =
"AQ-"`. Scan by the GATT service UUID, or accept `OS-` (and later prefixes).
A board with an unknown prefix is otherwise invisible. Read
`sample_interval_ms` from each file footer as the truth (mobile #186 and #190)
rather than assuming 10 s. Existing bench boards must be reflashed together
with a matching app build and then re-paired, since the bonded name changes.

## Board neutral property ids (fix/84-telemetry-semantics, issue #84)

**What changed.** The `property=` value of each `PARQUET FIELD` line from the
`parquet schema` console command, and the `property` of each field in the
host dictionary JSON, is now a board neutral id from the board's
`telemetry_semantics.inc`. It was `urn:walkthru-earth:<board>:property:<column>`.
It is now a NERC P07 term, a NERC CF standard_name URI, or
`urn:walkthru-earth:property:<quantity>`, and a column both boards write has
the same id on both. The dict digest, the Parquet files, LIVE and every BLE
reply are unchanged.

**What the app must do.** Nothing today, since the app does not read these
ids. Any later code that joins on a property id should use the new ids, which
match the stac-opensensor template.

## PARQUET BEGIN first in each boot (fix-35-begin-order, issue #35)

**What changed.** The storage worker now waits until the logger has printed
`PARQUET BEGIN`, so in `LOG_TAIL` each boot's `PARQUET BEGIN` comes before its
worker lines, such as `PARQUET RECOVERY`, `PARQUET QUARANTINE`, `PARQUET SCAN`
and the mount error. Before, a fast card could print those first. The text of
every existing line is unchanged. One new line, `PARQUET ERROR
operation=worker-start-wait waited_ms=5000 order=unordered`, appears only if
the worker waited 5 s without the signal and started anyway. It raises the
error count, and worker lines of that boot may then come before BEGIN.

**Why.** Tools that split a log into boots at each `PARQUET BEGIN` could file a
new boot's recovery lines under the boot before it.

**What the app must do.** Nothing. An app that groups `LOG_TAIL` lines by boot
may now start a boot at its `PARQUET BEGIN`, while `begin()` lines such as
`PARQUET CODEC` and the watchdog reset error still come just before it. Lines
from older firmware may still show the old order. It may show
`worker-start-wait` as a storage error.

## Quarantine walk error lines (fix/iterative-dir-walk, issue #37)

**What changed.** The startup partial quarantine can print three new lines in
`LOG_TAIL`. `PARQUET ERROR operation=quarantine-depth dir=<relative path>
max_depth=6` names a directory too deep to enter. `PARQUET ERROR
operation=quarantine-entry name=<relative path> errno=<n>` names one entry
that could not be inspected or opened, which the walk skips before going on.
`PARQUET ERROR operation=quarantine-walk errno=<n>` reports a directory read
error that ended the walk early. All three raise the existing error count.
Before, those cases were skipped with no line, and one bad entry stopped the
rest of the walk.

**Why.** The walk is now iterative so its stack is fixed, and a skipped tree
must be visible.

**What the app must do.** Nothing. It may show these as storage errors.

## LIVE key stability rule (docs only, opensensor-space-mobile #153)

**What changed.** [ble-sync-protocol.md](ble-sync-protocol.md#live-key-stability)
now states that a LIVE key never changes meaning once released, and that a new
meaning gets a new key. Firmware releases that change the LIVE layout say
**needs app update** in their release notes and in their entry here. No
firmware, key, digest or identity string changes.

**Why.** A digest that moves only because of a comment or whitespace edit used
to stop live readings on every app that did not know it yet.

**What the app must do.** Keep mapping known digests to their reviewed
profiles. `imu_t` stays board temperature and `t` stays ambient air.

**History.** This entry first asked the app to read the LIVE table keys by
name for an unknown digest. That fallback never shipped. Since #91 an unknown
or retired digest syncs files but shows no LIVE (opensensor-space-mobile #184).

## Longer DIAG tasks and DIAG heap lines (fix-37-stack-budgets, issue #37)

**What changed.** The hourly `DIAG tasks` line in `LOG_TAIL` gains
`esp_timer=<bytes>` and `sys_evt=<bytes>` after `uptime_s`, and `DIAG heap`
gains `psram_largest=<bytes>` after `psram_min`. The board also prints both
lines when the owner sends `parquet mem` on the USB console. Existing fields
keep their names, order and meaning.

**Why.** Bench runs size task stacks and check heap fragmentation from these
lines, next to the static budgets in `tools/stack_budget.json`.

**What the app must do.** Nothing. The app does not parse these lines. A
reader that splits `key=value` pairs should ignore keys it does not know.

## Incremental LIST_SINCE with a saved cursor (fix-38-list-since, issue #38)

**What changed.** A new control opcode `LIST_SINCE` (`0x10`) lists only the
files of this station that are new since a 32-byte cursor. It answers `FILE`
frames, then a 48-byte `LIST_SINCE_END` (`0x4E`) whose first 15 bytes match
`LIST_END`, plus a `flags` byte and the next cursor. STATUS JSON gains
`"ls":<u32>`, the FAT volume serial of the mounted card, 0 when unknown. To
keep STATUS under 480 bytes, `utc_ms` is clamped to 13 digits and `clk_age_s`
and `miss` to the u32 range, which no valid clock reaches. Plain `LIST`,
`LIST_END` and every other frame are unchanged. The layouts, goldens and
errors are in
[ble-sync-protocol.md](ble-sync-protocol.md#list_since).

**Why.** Plain `LIST` reads every directory entry on the card each sync, which
grows with the archive. On a 5161-file test tree the incremental walk read 107
entries against 6688 for the full walk.

**What the app must do.**

- Store the cursor per station, keyed by station id plus the cursor's
  `mount_epoch`, as the 32 opaque bytes from `LIST_SINCE_END`. Never build or
  edit one. Send the all-zero cursor when none is stored, or when STATUS `ls`
  differs from the stored epoch.
- Save the new cursor only after a valid `LIST_SINCE_END`. An `ERROR`, a lost
  link or `ABORT` keeps the previous cursor, and the files already received
  are still worth downloading.
- On `ERROR` 11 with op `0x10`, fall back to plain `LIST` for that board and
  stop sending `LIST_SINCE` until the firmware version changes.
- Merge results into the local archive and dedupe by relative name plus CRC
  from `OPENED`. A `full` or `unsynced_full` listing repeats files the phone
  already holds, which is expected.
- Run a periodic audit, a plain `LIST` or `LIST_SINCE` with the all-zero
  cursor, for example once a day or every tenth sync. It catches a file
  written below the floor after a clock moved back across a reboot, and the
  unsynced files of a boot whose NVS ring write and `ringless=` marker
  folder both failed. A boot with only a failed ring write leaves the marker,
  and every later listing repeats its files in full until a later append in
  that boot removes it or the archive is erased, so dedupe
  them as above. Other stations,
  `legacy-parquet/` and `benchmarks/` also appear only in a full listing.
- Read `ls` as optional, absent on older firmware.

## One BLE HCI fail line per refused interval run (fix/52-followup-nits, after #52)

**What changed.** The board retries a connection interval request that is
refused while the central runs a procedure of its own. The link setup and the
idle timer retry every second, and a refused request from a `control` write
is retried by the next write. Each retry used to add `BLE HCI fail cmd=conn op=0x2013 rc=15 timeout=0` to serial and
`LOG_TAIL`. Now only the first refusal of a run logs it. A different `rc`, a
success, a new connection or a host reset starts a new run. The
`BLE CONN request=` line in `LOG_TAIL` still records every attempt with its
`rc`.

**Why.** Serial showed the same failure every second for as long as the
central's procedure ran, which buried the lines around it (PR #52 review).

**What the app must do.** Nothing. The app does not parse these lines.

## LZ4_RAW by default and a saved codec choice (feat/25-persist-codec, issue #25)

**What changed.** `parquet codec none` and `parquet codec lz4` now save the
choice in NVS (u8 key `codec` in the existing `parquet` namespace), so it
survives a reboot. A board with nothing saved, which is every board updating
from an earlier image, now writes LZ4_RAW files instead of UNCOMPRESSED.
What the phone can see.

- New files carry LZ4_RAW column chunks and footer `compression=LZ4_RAW`
  unless the owner chose `codec none`. Columns, field ids, types, the schema
  string, the dictionary digest and file names are unchanged.
- STATUS JSON `codec` reads `"LZ4_RAW"` right after boot instead of
  `"UNCOMPRESSED"`. The key and its two values are unchanged.
- LOG_TAIL gains a boot line `PARQUET CODEC codec=<name> source=nvs`, or
  `source=default reason=missing|open|read|corrupt` when nothing usable is
  saved. `PARQUET BEGIN codec=` now names the boot codec instead of always
  `UNCOMPRESSED`. The codec command reply is
  `PARQUET CONFIG codec=<name> persistent=true`, or `persistent=false` after
  `PARQUET ERROR operation=codec-store reason=open|write|commit`.
- No firmware identity string moves in this change, the next release image
  carries it.

**Why.** LZ4_RAW halved complete files on the CoreS3 bench (28,537 to
14,080 B) and finalized faster, and the host survey shows about 59 % fewer
data bytes on a 90 row file. Before this change every reboot fell back to
UNCOMPRESSED, so the saving was lost after the first reset.

**What the app must do.** Nothing required. `:core:parquet` already decodes
LZ4_RAW on Android and iOS, and files already stored keep their own codec. The
app does not parse the LOG_TAIL lines. An app that shows the STATUS `codec`
value should expect `LZ4_RAW` on most boards.

## COREDUMP line in the LOG ring (fix/49-coredump-report, part of issue #49)

**What changed.** The first boot after a new core dump is saved to flash
writes one additive line to the LOG ring, which `LOG_TAIL` returns.

```
COREDUMP present=1 valid=1 bytes=24992 sha=0708090a0b0c0d0e task=parquet-sd pc=0x4037a1b2 exc_cause=1 exc_vaddr=0x00000000 elf=3f2a1b0c prior=none saved=1
```

`valid` is `1` when the stored checksum matches, `0` when the dump is
corrupt and `unknown` when the flash could not be read. `bytes` is the image
size, `sha` the first 8 bytes of its stored SHA-256 in hex, `task` the
crashed task, `pc`, `exc_cause` and `exc_vaddr` the exception registers, and
`elf` a prefix of the crashed image's ELF SHA-256. Each of `task`, `pc`,
`exc_cause`, `exc_vaddr` and `elf` is `-` when the summary is not available.
`prior` is `none`, `other` (an older dump was reported before), `corrupt` or
`unknown` (the saved record could not be read). `saved` is `1` once the
device has recorded the dump as reported. When the dump cannot be identified
the line is `COREDUMP present=unknown valid=0 error=read-failed` or
`COREDUMP present=1 valid=0 error=invalid-size`. Nothing is saved for such a
dump, so that line repeats on every boot until the partition changes. Later
boots stay quiet for an identified dump unless the record could not be read or
saved. The dump is never
erased. No frame layout, opcode, error code, LIVE key or column changed.

**Why.** ESP-IDF printed the saved dump on the console only, so a crash in the
field left no trace in what the app collects.

**What the app must do.** Nothing. The line is plain LOG text. An app that
shows device logs may flag a `COREDUMP` line, and parse it as space separated
`key=value` pairs that may grow new keys. The values hold no secrets.

## Bonded reconnect serves the first LIST (fix/51-ble-auth-state)

**What changed.** On some bonded reconnects the board never saw the encryption
event, so its cached "authenticated" flag stayed false while the link was in
fact encrypted. The first `LIST` after such a reconnect was refused with
`ERROR` 7 and that `ERROR` was dropped too, so the app saw nothing. The board
now reads NimBLE's live security state, so that `LIST` is served. Code 7 is
never sent for an authentication reason any more. An unpaired phone still
sees what it saw before. NimBLE refuses its unencrypted Control write with an
ATT Insufficient Encryption, Encryption Key Size or Authentication error, which
starts pairing. It can still subscribe to `response`, because the CCCD has
no security flag, but receives nothing there except a possible `ERROR` 14.
`ERROR` 14 with `detail="auth"` over BLE is only a guarded fallback, for a
Control write that passes ATT but fails the firmware check. In this
configuration both apply the same rule, so an app should not expect to see it.
Serial and `LOG_TAIL` gain a line `BLE BONDED authenticated=true bonds=N
via=access`, `via=connect` or `via=subscribe` when the board learns the link
is secure without the encryption event. A later encryption event on that
link logs no second `BLE BONDED` line. A bonded central that encrypts
before the board processes the connection (macOS does) now keeps the
`response` subscription NimBLE restores from the bond. Before, that
subscription was lost, so every frame of the first `LIST` was refused and
its closing `ERROR` 7 never arrived. The board logs such a restore as
`BLE SUBSCRIBE early=N response=1`. A response frame refused because
`response` is not subscribed logs `BLE REFUSE reason=unsubscribed`, and one
refused because the link is not secure logs `BLE REFUSE reason=insecure`,
each once per session. No frame layout changed.
The board also stopped rebooting on some bonded reconnects. It used to
request the LE data length while handling the connection, and when that
request got no answer while the phone started encryption, the BLE host reset
and the board crashed. The data length request now goes once the link is
secure, before the 2M PHY request, and is skipped when the phone already set
251 octets. Serial and `LOG_TAIL` gain `BLE HCI fail cmd= op= rc= timeout=`
when a link request fails (`timeout=1` means the BLE host resets), and
`BLE LINK wait phy after=mtu`, `after=conn` or `after=phy`,
`BLE LINK dle=N by central` and `BLE LINK phy=2m by central` while the link
sequence runs. The app does not parse any of these lines.

**Why.** Issue #51, a reconnect looked like a hung sync.

**What the app must do.** Keep treating an ATT Insufficient Authentication,
Encryption or Encryption Key Size error on a Control write as "pair again".
That is the normal unpaired case. Should `ERROR` 14 ever arrive on BLE, treat it the same way,
like a bad LAN token. Never retry either as busy. Handle 7 as
before, by its `detail`. A plain busy 7 can be retried later, while
`detail="mtu"` needs a larger MTU and `detail="count"` will not succeed by
repeating the same request. Nothing for the new link lines. An app that shows
device logs may flag `BLE HCI fail`.

## ABORT stops a LIST within one step (fix/33-abort-list-walk)

**What changed.** The device walks the card for `LIST` in steps of at most 32
directory entries and checks for ABORT before each step and each `FILE`. An
ABORT now stops a `LIST` within one step, even on a large card. Before, the
walk only stopped at the next `FILE`, and the whole walk ran first. The reply
is unchanged, `FILE` frames already sent, then `ERROR` 16, then `ABORTED`
naming `LIST`. Other links and LAN peers are served between steps. A file
finalized during the walk may be missing from that listing, and `new_files`
then stays set in the advert. `LIST_END.partials` is approximate when a
`.partial` file is finalized during the walk. Only one `LIST` runs at a time,
and a `LIST` from another link or LAN peer now gets `ERROR` 7 `detail="list"`
at once instead of waiting for the running one. A full card no longer
remounts during a `LIST`, so a long walk is not cut off every 60 s. A remount
that still ends a `LIST`, for example after `FLUSH` or a config change, now
answers `ERROR` 7 `detail="remount"` instead of `ERROR` 8, because the card
comes back and the app should retry. An erase or a directory read failure
still answers `ERROR` 8. When the device needs its storage worker for
something more urgent, such as a critical battery close, the walk ends early
with `ERROR` 7 `detail="preempted"` instead of after the whole walk, and a
`LIST` sent while that close is due gets the same reply at once. No frame
layout, opcode or error code changed.

**Why.** On a large card the abort drain could outrun the app's bound of 4096
frames, 4 MiB or 30 s and close the link with `DrainExceeded`. A long walk
also held the storage worker away from samples and the watchdog heartbeat.

**What the app must do.** Nothing. `LinkSession` already accepts any number of
`FILE` frames, then `ERROR` 16 and `ABORTED` in either order, and only checks
that the `FILE` count matches `LIST_END.count`. The drain now ends sooner.
A preempted `LIST` is `ERROR` 7, which `DeviceSession` already maps to
`DeviceBusyException`, and `CollectionController` retries it after its
backoff like any busy reply. The same holds for the `detail="list"` busy
reply, which an app syncing over BLE and LAN at once can see on its second
link, and for `detail="remount"`. Before, a `LIST` cut by a remount ended the
collection as a device failure with no retry. The `DeviceBusyException` KDoc
should list the LIST details `preempted`, `list` and `remount`. On a critical
battery the device makes up to 8 close attempts with about 91 s of backoff
between them, and each retry can preempt a `LIST` again, so the app can spend its 5 attempt
retry budget and end with link busy. That is accepted on a dying battery and
needs no app change.

## CoreS3 LIVE keys covered by the dictionary digest (CoreS3 v6.13, issue #31)

- CoreS3 LIVE keys now live in `telemetry_fields.inc` as the last `FIELD`
  argument, the same as Waveshare, so the dictionary SHA-256 covers them.
- CoreS3 writes dictionary `cores3-telemetry-v5`, firmware
  `idf-cores3-parquet-v6.13`. Schema stays `cores3-telemetry-v5` (row value 5)
  with the same 81 columns, order, types and field ids. Configuration stays
  `cores3-acquisition-v3`.
- The new digest is
  `e5060fb7fedbcabf665b1c8a159a77f5fe9283ac34bd2d89f1bc98b0f027d38b`. Its LIVE
  keys, in order, are `seq`, `mono`, `utc`, `pms`, `c1`, `c25`, `c10`, `pm1`,
  `pm25`, `pm10`, `n03`, `n05`, `n1`, `n25`, `n5`, `n10`, `imu_t`, `als`,
  `vbus`, `bat`, `pct`, `chg`, `t`, `rh`. These are the same keys as the
  previous build. `t` and `rh` are mapped but always null on CoreS3.
- The legacy digest
  `22291d3aab63365404394f30c1549fb18bde0699df9b2de863de70bb3f4edf65` covers
  two released LIVE key sets that both report `idf-cores3-parquet-v6.12`. The
  build at e166978 sends the IMU die temperature as `t`. The build at d2a840c
  sends it as `imu_t`. Nothing in `info` tells them apart.
- The app must map `e5060fb7…` to the existing `LiveProfiles.CORES3` profile
  from opensensor-space-mobile #87, unchanged. That profile leaves out `t` and
  `rh` on purpose because they are always null on CoreS3, so do not copy the
  key list above into it. It reads `imu_t` as board temperature, never as air
  temperature. Tracked in opensensor-space-mobile #90.
- Until the app knows `e5060fb7…`, `LiveProfiles.resolve` returns null for it
  and the app shows "Live readings need newer firmware". Synced files still
  work.
- Release order. Ship the app release that maps `e5060fb7…` first, then flash
  v6.13 to field boards. Bench boards may run v6.13 earlier.
- Suggested mobile follow up for `22291d3a…` only. Read `imu_t`, and when it is
  missing read `t` as board temperature. Both carry the IMU die temperature on
  CoreS3, because ambient temperature is never valid there.
- Recorded key sets for every digest since CoreS3 `f35d7398…` (v6.9 to v6.11)
  and Waveshare `0a024b85…` (v2.6) are in `tools/fixtures/live_keys/`,
  including the first Waveshare v2.7 build `d0d01294…`. `f35d7398…` sends the
  IMU die temperature as `t`, like the e166978 build, so it matches
  `LiveProfiles.CORES3_LEGACY` in #87. The contract tests fail when a board's LIVE keys
  change without a new digest, or when a new digest has no fixture.
- The digest is the SHA-256 of the raw `telemetry_fields.inc` bytes, so a
  comment, whitespace or line ending edit also moves it and needs an app
  release. History, the unknown digest fallback planned in
  opensensor-space-mobile #153 never shipped, an unknown digest shows no LIVE
  (#184).
- Phone side code may break freely. Firmware keeps every released wire contract
  readable, and any new LIVE key set gets a new dictionary digest.

## Battery health, cell voltage without SOC and the emergency close (Waveshare v2.7, PR #24, issues #28, #29 and #30)

This one entry describes the final v2.7 contract. CoreS3 is unchanged.

- Schema and dictionary. Waveshare writes `waveshare-sim7670g-telemetry-v5`
  (row value 5), firmware `idf-waveshare-parquet-v2.7`, configuration
  `waveshare-sim7670g-acquisition-v3`, 62 columns. The v5 dictionary digest is
  `67688d0fd2e86053c1c66b961a1446ad3c225ee71823e0fadb771b645c7183ff`.
- Six columns are appended, field ids 57 to 62.
  `battery_soc_raw_percent` (FLOAT, uncapped gauge SOC),
  `battery_charge_rate_percent_per_h` (FLOAT, MAX17048 CRATE, negative while
  discharging), `gauge_status_flags` (INT32, bit0 RI, bit1 VH, bit2 VL, bit3 VR,
  bit4 HD, bit5 SC, bit6 EnVr), `gauge_hibernating` (INT32, 0 or 1),
  `battery_health_state` (INT32 code) and `battery_minutes_to_empty` (INT32,
  null unless the SOC is trusted and discharging within 7 days).
- `battery_health_state` and the LIVE key `bstate` share the codes 0 unknown,
  1 external power likely, 2 ok, 3 low, 4 critical, 5 settling after a gauge
  reset. External power is inferred from cell voltage only, and the
  thresholds are uncalibrated. `bstate` is absent when no battery is
  configured. At boot a cell resting on the critical threshold still leaves
  unknown after three reads, as critical when at least half of them read
  critical, otherwise as low.
- Cell voltage without SOC. A failed or implausible SOC no longer hides a good
  cell voltage. Rows can have `battery_mv` set while `battery_percent`,
  `battery_soc_raw_percent` and `battery_minutes_to_empty` are null, with
  `gauge_status=1`, and the reverse is possible. LIVE follows the row, so
  `bat` can be present without `pct` and the reverse. `bstate` can reach 4
  critical from voltage alone. The `gauge_status` footer metadata text now
  reads `...2=valid; gauge_status stays 1 when only VCELL is valid,
  battery_mv is still written`. The codes 0, 1 and 2 keep their meaning, and
  2 still needs both words. This text is file metadata, not part of the
  digest.
- LIVE keys live in `telemetry_fields.inc` as the last `FIELD` argument, so
  the digest covers them. The keys and their order are `seq`, `mono`, `utc`,
  `pms`, `c1`, `c25`, `c10`, `pm1`, `pm25`, `pm10`, `n03`, `n05`, `n1`, `n25`,
  `t`, `rh`, `bat`, `pct`, `bstate`. Any change to a board's
  `telemetry_fields.inc`, including a live key, changes that digest, so it
  needs a matching app release before boards are reflashed.
- LOG_TAIL power lines. `POWER STATE state=<name> mv=<n|null>` on each state
  change, with ` action=finalize` once per critical entry. Boot adds `AQ GAUGE
  status=...`, after a gauge reset `AQ GAUGE ri_clear=<result>`, and `AQ GAUGE
  read` carries `vcell_ok`, `soc_ok`, `vcell_plausible` and `soc_plausible`.
- LOG_TAIL emergency close lines. The close runs on the storage worker with
  retries. `files=<f>` counts telemetry files finalized during the attempt,
  including one a storage probe closed before the close itself wrote.
  - `PARQUET FLUSH reason=power-critical result=closed attempt=<n> files=<f>`
  - `PARQUET FLUSH reason=power-critical result=<busy-retry|failed>
    storage=<state> attempt=<n> files=<f> retry_ms=<ms>`
  - `PARQUET FLUSH reason=power-critical result=nothing-open attempt=<n>
    files=<f>`, only after a retry. A first attempt with nothing open prints
    no line.
  - `PARQUET ERROR operation=power-close reason=<outcome> attempts=<n>
    files=<f> closed=0` when every retry failed.
- Transfers during a close. A BLE or LAN `LIST` or `READ` running when a close
  is due ends early with the existing busy error (`ERROR busy` for LIST,
  `READ_END` with the busy status for READ), also while it waits for a slow
  peer. A serial `parquet get` ends with `PARQUET ERROR operation=get
  reason=power-critical offset=<n>`, where `offset` is the next byte not sent.
  The app retries as it already does for busy. A close in storage Retry can
  remount the card, so an open READ handle may then answer bad handle, as in
  the #41 entry below.
- One discharge closes once. `bstate` can go 4 critical, 3 low and back to 4
  critical without a second close. Only 2 ok or 1 external power re-arms it,
  and not while 5 settling.
- No STATUS, GET_DIAG, GET_CONFIG, frame layout or advertising change.
- The app must accept schema 5 and dictionary v5 for Waveshare files, keep
  reading v4 files already stored, must not assume `battery_percent` or `pct`
  is present whenever `battery_mv` or `bat` is, and may show `bstate` as a
  battery badge.

## READ after a storage remount can answer bad handle (fix/34-remount-archive-handles)

**What changed.** When the device remounts the SD card while a phone holds an
open handle, the next `READ` on that handle runs the finalized check again. The
same size and CRC-32 keep the handle. A deleted, edited or swapped file now
answers `ERROR` 5 (bad handle) for that `READ` and every later `READ` or
`CLOSE` on the handle. A card that has not mounted again yet, or an I/O error
during the check, answers `READ_END` status 4 and keeps the handle, so a later
`READ` can still succeed. Before this change the device reopened the path and
served the new bytes under the old handle. No frame layout or opcode changed.

**Why.** A card can be pulled, edited on a PC and put back, or swapped, while
the phone keeps its handle. The old reopen mixed bytes from two files under
one size and CRC, so the phone only caught it at its own CRC check.

**What the app must do.** Nothing. `SyncEngine` already turns a READ
`ERROR` 5, and any non-zero `READ_END` status, into `FileOutcome.DeviceError`
for that file without reopening or looping, logs a refused `CLOSE` and moves
on to the next file. The next run
lists again and resumes the partial only if `OPENED` size and CRC still match.

## Smaller resident writer workspace (feat/multi-chip-portability-and-watchdog)

- `PARQUET BEGIN psram_workspace_bytes=` drops by about 51 KB because the
  codec-test benchmark file is no longer resident. Waveshare V2 at schema v4
  measured 162520 bytes on 2026-10-16. Value change only.
- LOG_TAIL `PARQUET ERROR operation=codec-test reason=no-psram` is replaced by
  `PARQUET ERROR operation=allocate mem=psram bytes=N purpose=codec-test`.
- A failed workspace allocation at boot now logs
  `PARQUET ERROR operation=allocate mem=psram bytes=N purpose=writer-state
  logging=false`. Other boot allocation failures keep the old line.
- The app does not parse these lines, so no app change is required.

## Storage worker watchdog (feat/multi-chip-portability-and-watchdog)

- LOG_TAIL `PARQUET ERROR operation=worker-stall` gains a trailing
  `watchdog=armed|warn|off` field. Additive.
- New LOG_TAIL lines `PARQUET WATCHDOG mode=... timeout_s=... consecutive=...`
  at boot and `PARQUET ERROR operation=worker-watchdog-reset consecutive=N`
  after a stall reset. Additive.
- A stalled storage worker now resets the device after about 60 s instead of
  staying wedged. The app sees a normal BLE/LAN disconnect and reconnect.
- New LOG_TAIL line `PARQUET WATCHDOG mode=armed consecutive=N
  reason=recovered` when a stalled worker moves again before the reset. The
  device keeps running and a later stall can trip again. Additive.
- `PARQUET WATCHDOG ... supervised=0` now comes with `mode=warn`, since a
  worker without its supervisor timer is never left armed.
- A serial `parquet get` and its CRC pass count as worker progress, so a
  large USB export no longer logs `worker-stall` or trips the watchdog.
- No STATUS, LIVE, GET_DIAG, GET_CONFIG or advertising field changes. The app
  does not parse these log lines today, so no app change is required.

## CoreS3 acquisition configuration v3 (refactor/board-neutral-logger-and-sensors)

- The CoreS3 file metadata `configuration_id` changes from
  `cores3-acquisition-v2` to `cores3-acquisition-v3`, and the `configuration`
  JSON now records `"m5unified":"0.2.26"`, the version the firmware is built
  with. It said 0.2.25 since the dependency moved in #19.
- Schema, dictionary, columns and firmware identity are unchanged.
- The app does not need to change unless it pins `configuration_id`. If it
  does, accept `cores3-acquisition-v3`.

## LIVE keys come from each board's field table

**What changed.** The `live` notification and the LAN `LIVE` push no longer
use one hardcoded list of 22 keys. Each board declares a `live_key` next to the
fields it wants on LIVE, and the shared logger emits exactly those keys, in
the board's field-table order, for values that are valid in the queued row.

- `t` now always means ambient air temperature. CoreS3 has no resolved ambient sensor,
  so `t` stays absent there.
- CoreS3 sends its IMU die temperature as the new key `imu_t`. Before this
  change it was sent as `t` whenever ambient temperature was null.
- Key order follows the board dictionary. For example `c1`, `c25`, `c10` now
  come before `pm1`, `pm25`, `pm10` on both boards.
- Non-finite float values are omitted like any other null.

**Why.** The shared logger carried board knowledge (which fields exist and the
`t` fallback rule) that belongs in the board. A key with two meanings also
made the LIVE temperature tile depend on the board type.

**What the app must do.**

- Treat `t` as ambient air temperature only. Show `imu_t` as board or die
  temperature, never as air temperature.
- Parse LIVE as an unordered JSON object and look keys up by name.
- Ignore keys it does not know, and treat a missing key as null.
- Use `info.schema` and the dictionary to decide which tiles a board can
  ever show, instead of a fixed key list.

## UTC columns in microseconds and Parquet field ids (CoreS3 v6.12, Waveshare v2.6)

**What changed.**

- `event_time_utc_ns` is now `event_time_utc_us` and `clock_anchor_utc_ns` is
  now `clock_anchor_utc_us`. Values are INT64 microseconds since the Unix
  epoch, annotated `TIMESTAMP(MICROS, isAdjustedToUTC=true)`. The dictionary
  unit is `us_since_unix_epoch` (was `ns_since_unix_epoch`).
- Every leaf column now carries a Parquet `field_id`. The id is the column's
  1-based position in the board's `telemetry_fields.inc`, and dictionaries are
  append only, so an id never moves to another column.
- CoreS3 writes schema `cores3-telemetry-v5` (row value 5), dictionary
  `cores3-telemetry-v4`, firmware `idf-cores3-parquet-v6.12`. Waveshare writes
  schema and dictionary `waveshare-sim7670g-telemetry-v4` (row value 4),
  firmware `idf-waveshare-parquet-v2.6`. Both dictionary SHA-256 values change.
- Unchanged. The `utc` key in the LIVE document is still nanoseconds. The
  footer key `reconciliation_anchor_utc_ns` is still nanoseconds. Column count,
  column order and all other names and types are unchanged.

**Why.** The phone or host registers device files in Apache Iceberg v3 tables.
`TIMESTAMP(MICROS, UTC)` is Iceberg `timestamptz` in every format version, so
the files go into a v3 table (or an older v2 table) without rewriting. The
device clock is microsecond, so NANOS would add no precision, would end in
2262, and would map only to the v3 type `timestamptz_ns`, which Spark, Athena
and Redshift cannot read. Iceberg identifies columns by field id, not by name,
so every leaf now carries one.

**What the app must do.**

- Read the UTC instant from `event_time_utc_us` when present and fall back to
  `event_time_utc_ns` for older files. Convert by unit, never by name alone.
  Check the Parquet logical type (`MICROS` or `NANOS`).
- Accept schema versions 5 (CoreS3) and 4 (Waveshare) and the new dictionary
  digests. Do not reject a file only because its schema string is newer.
- Create Iceberg tables as format v3. When building a manifest or schema, use
  each leaf's `field_id` as the Iceberg field id. Leave row lineage fields to
  the committing library, the device does not write them.
- Older files have no ids and store UTC as plain INT64 or NANOS. A name mapping
  cannot change a column's type, so keep them out of the Iceberg table or
  rewrite them on a host.
- Commit with a library that supports v3 `add_files` style registration, for
  example iceberg-go 0.7.0 or later, or iceberg-rust 0.9.0 or later with data
  file entries built from the footer metrics. PyIceberg 0.12 cannot write v3
  tables yet.
- When reconciling unsynchronized files from footer anchors, compute
  microseconds as `reconciliation_anchor_utc_ns / 1000 + (monotonic_us -
  reconciliation_anchor_mono_us)`.
- Keep treating LIVE `utc` as nanoseconds.
