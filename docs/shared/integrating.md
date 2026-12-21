# Integrating with OpenSensor

[Router](../README.md) · Read this first if you are new. It is the entry
guide for four kinds of reader. It says what works today and links to the
contract that owns each rule. Checked against the code on 2026-12-22.

| You want to | Go to |
| --- | --- |
| Read the data a Thing publishes | [Use the data](#use-the-data) |
| Run a supported board and publish to your own bucket | [Join with a supported board](#join-with-a-supported-board) |
| Add a sensor or a board | [Add a sensor or a board](#add-a-sensor-or-a-board) |
| Write an app, a gateway or a home automation bridge | [Build another client](#build-another-client) |

A **Thing** is one deployed device with a permanent UUID. It samples every 10
seconds and writes immutable Parquet files. There is no central server and no
sign up. A Thing gives its files to a phone or laptop over BLE or the local
network, and can upload them to one bucket its owner picks.

## What works today

| Part | State |
| --- | --- |
| Local sync over BLE and LAN | Built on all four boards |
| Upload from the board to the owner's bucket | Built on all four boards, off until the owner sets a target. Bench evidence exists for CoreS3 and source.coop only (#297) |
| File Item beside each Parquet, Thing Collection, `README.md` and `AGENTS.md` | Built. The last three need the owner fields in [step 5](#join-with-a-supported-board) |
| Year, month and root Catalogs | Planned. They need a host job that does not exist yet ([stac-opensensor #14](https://github.com/walkthru-earth/stac-opensensor/issues/14)) |
| A public network catalog that lists every Thing | Planned, same issue. Today you need the bucket address from the owner |
| Published firmware images and a flashing tool | Planned (#45). Today you build from source |
| Home Assistant, MQTT, SensorThings service, OpenAQ or Sensor.Community export | None exists |

## Use the data

The layout and every field are defined by the stac-opensensor
[PROFILE](https://github.com/walkthru-earth/stac-opensensor/blob/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/PROFILE.md).
Under the owner's prefix a Thing writes the tree below.

```text
thing=<uuid>/collection.json                       columns, units, licence, owner
thing=<uuid>/year=YYYY/month=MM/day=DD/<file>.parquet
thing=<uuid>/year=YYYY/month=MM/day=DD/<file>.json   STAC Item of that file
```

This query runs as it is in DuckDB 2.0 on a public sample file. For a real
Thing, replace the URL with the bucket glob, for example
`s3://<bucket>/<prefix>/thing=*/year=*/month=*/day=*/*.parquet`, and add
`hive_partitioning = true, union_by_name = true`.

```sql
SET TimeZone = 'UTC';
SELECT date_trunc('hour', event_time_utc_us) AS hour,
       count(*) AS samples,
       avg(pm25_atmospheric_ug_m3) FILTER (WHERE pms_status = 4) AS pm25_ug_m3
FROM read_parquet('https://raw.githubusercontent.com/walkthru-earth/stac-opensensor/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/fixtures/golden/m5stack-cores3/data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-0.parquet')
GROUP BY hour ORDER BY hour;
```

Know these six things before you compare Things.

1. **Column names differ between boards.** PM2.5 is `pm25_atmospheric_ug_m3`
   on CoreS3 and Waveshare V2, and `pm25_mass_ug_m3` on the two e-paper
   boards. Match columns by `opensensor:property`, which is the same URI on
   both. It is in the Collection and in the
   [board template](templates/README.md).
2. **Filter on the status column.** A measured column names its rule in
   `opensensor:valid_when`, such as `pms_status = 4`. A null means not
   measured, never zero.
3. **Units and sensor model** are in the Collection. Without a Collection,
   read the `opensensor` key of the Parquet footer. Its `template.href` is a
   permanent link to a JSON file with the unit, the sensor and the valid rule
   of every column.
4. **Location is an area, not a point.** Every published cell is H3
   resolution 8, about 0.74 km² on average, and the coordinates are its
   centre. See [Time and location](time-and-location.md#thing-location-from-the-phone).
5. **Time** is UTC in `event_time_utc_us`, in microseconds.
6. **Licence.** A board publishes its Collection as CC BY 4.0. Credit the
   provider the Collection names. With no Collection in the bucket, ask the
   owner. These are low cost sensors with no reference calibration on record.

To feed a network that takes averages, aggregate first. OpenAQ asks for
values averaged over 10 minutes to 24 hours from fixed ground stations
([criteria](https://docs.openaq.org/about/faq)), and rows here are 10 seconds
apart. A moving Thing does not fit it.

## Join with a supported board

You need a board from the [status table](../../README.md#status), a data USB
cable, 2.4 GHz Wi-Fi for upload, an Android 12 or later phone and a computer
that can build ESP-IDF. A microSD card is needed for upload, because the
upload ledger lives on it.

1. Wire the sensor from the board page in the [router](../README.md#boards).
2. Build from source with the [quick start](../../README.md#quick-start).
3. Flash with the [flash checklist](../../AGENTS.md#before-any-physical-flash-write).
   It backs up the board first. Do not skip it.
4. Install the app from
   [opensensor-space-mobile](https://github.com/walkthru-earth/opensensor-space-mobile#readme)
   and let its setup wizard find the board. The board stores nothing
   until the wizard is finished and it has a real UTC time. You can stop here and keep all data local.
5. To publish, make a bucket and a write only key with
   [Upload providers](upload-providers.md). In the app's Cloud upload screen
   set the target, the owner name and the owner web address, then run the test
   and turn upload on. Without the owner name, or without the web address when
   you host the bucket yourself, Parquet and Items upload but the Collection
   does not, and each Item then points to a Collection that is not there.
6. Check the result. [Page 11](ble-sync-protocol.md#upload-status-page-11)
   must say `collection` is `ok`, and `thing=<uuid>/collection.json` must open
   from the bucket. Public read is a setting at your provider. A key that lets
   the board write does not make the files public. On source.coop the guide
   uses a private intake product, and copying to a public one is your own job
   today.

The join page and the station form on opensensor.space are for the older
Raspberry Pi Enviro+ stations. They do not register an ESP32 Thing.

## Add a sensor or a board

| Goal | Read | Prove it on a computer |
| --- | --- | --- |
| Driver for a new part | [embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs#readme), which may have it already | Its own host tests |
| Sensor module, columns, units | [Sensor plugins](plugins/README.md) | `pixi run plugin-contract` |
| New board app | [Board porting](board-porting.md), and [Add your own board or sensor](https://github.com/walkthru-earth/opensensor-space-mobile/blob/main/docs/your-first-board.md) for what the app shows | `pixi run plugin-new-board`, then `pixi run gate` |
| New measured property | stac-opensensor [CONTRIBUTING](https://github.com/walkthru-earth/stac-opensensor/blob/main/CONTRIBUTING.md) | Its `npm ci`, then `npm run validate -- <file>` |

Start with the working example in
[`plugins/examples/`](plugins/examples/), a weather board with a BME280.

- Copy `bme280.module.json` to
  `firmware/common/sensors/modules/bme280/module.json` before you run
  `plugin-new-board` on the board file, or it stops with
  `unknown module bme280`.
- After that command `pixi run plugin-contract` and
  `pixi run boards-test` fail until the steps in
  [Contract and publish](board-porting.md#contract-and-publish) are done. That
  is expected, and each message names the missing piece.
- A shipped column never changes. A new sensor on a shipped board appends a
  segment, see [the append only baseline](plugins/README.md#the-append-only-baseline-shippedlock).
- Only ESP32-S3 is verified. The repo has no board simulator, so pins, buses
  and power need the real board.

## Build another client

| Path | Use it for | Contract |
| --- | --- | --- |
| Object storage | Dashboards, research, anything that can wait for a file | [Use the data](#use-the-data) |
| LAN | A gateway or home server on the same network | [LAN transport](ble-sync-protocol.md#lan-transport-v3) |
| BLE | A phone app, first setup and the LAN token | [Sync protocol](ble-sync-protocol.md) |

There is no client library yet. The reference client is
[`tools/ble_sync.py`](../../tools/ble_sync.py), which speaks BLE and LAN.
`pixi run ble-sync --help` lists its commands. Its host tests need no board,
`pixi run ble-sync-test`.

A gateway takes this path.

1. Pair once over BLE and save the LAN token with
   `pixi run ble-sync token --save <file>`. The token is a secret, and only an
   authenticated BLE link gives it out.
2. Find the Thing with mDNS, service `_ossync._tcp`. The record shows a short
   hash, not the Thing id.
3. Open the LAN session with the token. Read `LIVE` for current values, or
   list and fetch finalized files and check each one. A LIVE key means the
   same thing on every board, and the board template maps it to a column and
   unit.
4. Keep the files unchanged. The Thing id, boot id and sequence number
   identify a row, so a second copy is easy to drop.

LAN sync is plain TCP. The token proves who you are and hides nothing, so use
it only on a network you trust. The contract is proto 3 and has no backward
compatibility yet. Read [mobile migration notes](mobile-migration.md) before
each firmware update.

## Where to ask

Open an issue in the repo that owns the part. Firmware and sync belong here,
the data format in
[stac-opensensor](https://github.com/walkthru-earth/stac-opensensor/issues)
and the app in
[opensensor-space-mobile](https://github.com/walkthru-earth/opensensor-space-mobile/issues).
Never paste a PIN, token, Wi-Fi password or upload key.
