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
| Upload from the board to the owner's bucket | Built on all four boards, off until the owner sets a target. Bench evidence exists for CoreS3 and source.coop only ([#297](https://github.com/walkthru-earth/opensensor-space-firmware/issues/297)) |
| STAC File Item beside a Parquet file | Built. A file with no valid location cell, among other [cases](telemetry-pipeline.md#parquet-file-lifecycle-and-optional-recovery-spool), gets no Item and still uploads |
| Thing Collection, `README.md` and `AGENTS.md` | Built. They need the owner fields in [step 5](#join-with-a-supported-board) |
| Year, month and root Catalogs | The job that writes them is built in stac-opensensor ([guide](https://github.com/walkthru-earth/stac-opensensor/blob/732983f0f65a3cb23614c0c589c1886455d420cb/docs/catalog-host.md)). The bucket owner runs it, so a bucket without it has none |
| File names you can work out from the time | Accepted by the owner, **not built** ([record 0007](decisions/0007-predictable-names-and-day-index.md), [how it will work](#find-a-file-from-the-time)). File names still hold a boot id, so today list the folder `day=DD/` or the prefix `day=DD/data_HHMM_` |
| The same column names on every board | Accepted, **not built** ([record 0008](decisions/0008-lean-columns.md), [how it will work](#coming-names)). Today use the names below |
| A public network catalog that lists every Thing | Planned, same issue. Today you need the bucket address from the owner |
| Published firmware images | Planned ([#45](https://github.com/walkthru-earth/opensensor-space-firmware/issues/45)). No release is published, so today you build from source |
| First flash of a factory board | Built, not bench proven on any board. The release build makes one file per board, see [First flash](first-flash.md) |
| Python client for the local network | Built in this repo, read only and tried on one CoreS3, see [the guide](client.md). Not a published package |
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

This query runs as it is in DuckDB 2.0 on a public CoreS3 sample file.

```sql
SET TimeZone = 'UTC';
SELECT date_trunc('hour', event_time_utc_us) AS hour,
       count(*) AS samples,
       avg(pm25_atmospheric_ug_m3) FILTER (WHERE pms_status = 4) AS pm25_ug_m3
FROM read_parquet('https://raw.githubusercontent.com/walkthru-earth/stac-opensensor/dbcc4a41050c13460b0f7c129f6e66f6e74c52be/fixtures/golden/m5stack-cores3/data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-0.parquet')
GROUP BY hour ORDER BY hour;
```

A real bucket needs two changes. First tell DuckDB where the store is. AWS S3
needs only its region. Any other store needs its own endpoint, and this is the
one for source.coop. A private bucket also needs a read key.

```sql
CREATE SECRET (TYPE s3, ENDPOINT 'data.source.coop', URL_STYLE 'path', REGION 'us-west-2');
```

Then read all files with a glob. The two particle sensor families use
different column names, so this form covers all four boards. It needs files
from both families under the glob. For one Thing, keep only the line of its
board.

```sql
SELECT thing, date_trunc('hour', event_time_utc_us) AS hour,
       avg(CASE WHEN pms_status = 4 THEN pm25_atmospheric_ug_m3   -- CoreS3, Waveshare V2
                WHEN sen6x_status = 4 THEN pm25_mass_ug_m3        -- CrowPanel, ePaper-3.97
           END) AS pm25_ug_m3
FROM read_parquet('s3://<bucket>/<prefix>/thing=*/year=*/month=*/day=*/*.parquet',
                  hive_partitioning = true, union_by_name = true,
                  hive_types = {'year': 'INTEGER', 'month': 'INTEGER', 'day': 'INTEGER'})
GROUP BY ALL ORDER BY ALL;
```

### Coming names

**Not built yet.** No board writes these names today.

PM2.5 will be `pm25_ug_m3` on every board, and one `boot_id` replaces the two
halves. A second sensor on one board keeps its own names, such as
`sen6x_pm25_ug_m3`. The query above becomes this.

```sql
WITH samples AS (
  SELECT DISTINCT ON (thing, boot_id, sequence) *
  FROM read_parquet('s3://<bucket>/<prefix>/thing=*/year=*/month=*/day=*/*.parquet',
                    hive_partitioning = true, union_by_name = true,
                    hive_types = {'year': 'INTEGER', 'month': 'INTEGER', 'day': 'INTEGER'}))
SELECT thing, date_trunc('hour', event_time_utc_us) AS hour, avg(pm25_ug_m3) AS pm25_ug_m3
FROM samples WHERE sensor_status = 4
GROUP BY ALL ORDER BY ALL;
```

Old files are not converted, so a query over both needs both forms. The
[rules for readers](decisions/0008-lean-columns.md#rules-for-readers) tell how to
find the sensor model and how to mix sensors.

### Find a file from the time

**Not built yet.** No board writes these names today.

A slot is 15 minutes on every board, so `HHMM` ends in 00, 15, 30 or 45.

1. GET `thing=<uuid>/collection.json`. `updated` is the end of the newest
   uploaded file **that has an Item**. A slot that starts after it is normally
   not uploaded yet. A file with no Item, such as one with no location, does not
   move `updated`. List the folder `day=DD/` to find such files.
2. GET `thing=<uuid>/year=YYYY/month=MM/day=DD/data_HHMM.parquet`, where `HHMM`
   is the UTC slot start. Ask for the `.parquet` and not for the `.json`.
3. GET the further files `data_HHMM_02.parquet`, `data_HHMM_03.parquet` and so
   on. Stop after two misses in a row. When the first two are missing, the slot
   is empty for now. **This is a quick look and not a complete one.** A board can
   skip numbers, after power cuts for example, or use one such as
   `data_HHMM_47`. A file behind two misses is not found. Only a listing or the
   glob finds every file.

Files can come weeks late, when a Thing was offline or an old card comes back.
Look at today and yesterday each hour, at this and last month each day, and at
the whole Thing each month. Use a listing for the wide looks when the store
allows it, and never continue it from the last key.

### Compare Things

Know these seven things before you compare Things. Points 1, 2 and 6 change with
the [coming names](#coming-names).

1. **Column names differ between boards.** PM2.5 is `pm25_atmospheric_ug_m3`
   on CoreS3 and Waveshare V2, and `pm25_mass_ug_m3` on the two e-paper
   boards. Match columns by `opensensor:property`, which is the same URI on
   both. It is in the Collection and in the
   [board template](templates/README.md).
   A Waveshare V2 with an SEN63C or SPS30 beside its PMS5003T has several
   columns of one property. `opensensor:procedure` tells the sensors apart.
   There the query above uses the SEN63C in rows where the PMS5003T is not
   valid, so drop that line to keep one sensor.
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
6. **A row is known by its Thing, boot id and `sequence`.** The boot id is in
   `boot_id_hi` and `boot_id_lo`. When you hold a file twice, drop repeats by
   these and never by time. After a clock correction two real rows can have the
   same time.
7. **Licence.** A board publishes its Collection as CC BY 4.0. Credit the
   provider the Collection names. With no Collection in the bucket, ask the
   owner. These are low cost sensors with no reference calibration on record.

Aggregate before you feed another network. OpenAQ accepts data every 10
minutes to 24 hours, from stationary ground level sensors
([criteria](https://docs.openaq.org/about/faq)), and rows here are 10 seconds
apart. A moving Thing does not fit it.

## Join with a supported board

You need a board from the [status table](../../README.md#status), a data USB
cable, 2.4 GHz Wi-Fi for upload, an Android 12 or later phone and a computer
that can build ESP-IDF. A microSD card is needed for upload, because the
upload ledger lives on it.

1. Wire the sensor from the board page in the [router](../README.md#boards).
2. Build from source with the [quick start](../../README.md#quick-start).
3. Check [which board can start today](#which-board-can-start-today). Then run
   the [flash checklist](../../AGENTS.md#before-any-physical-flash-write), which
   ends with a full backup, and the
   [flash command](development.md#host-and-toolchain) of your board with that
   backup. A board with its factory firmware uses
   [First flash](first-flash.md) instead.
4. Install the app from
   [opensensor-space-mobile](https://github.com/walkthru-earth/opensensor-space-mobile#readme)
   and let its setup wizard find the board. The board stores nothing
   until the wizard is finished and it has a real UTC time. You can stop here
   and keep all data local.
5. To publish, make a bucket and a key with the least access your provider
   offers, see [Upload providers](upload-providers.md). Some providers have no
   write only key. In the app fill Organisation and Link in the Site card, set
   the target in the Cloud upload screen, run the test and start uploading.
   Without Organisation, or without Link when you host the bucket yourself,
   Parquet and Items upload but the Collection does not, and each Item then
   points to a Collection that is not there.
6. Check the result. The app card "What the sensor will publish" must not say
   that the sensor will not publish a summary. From a paired laptop,
   `pixi run ble-sync config --page 11` must show `collection` as `ok`
   ([all values](ble-sync-protocol.md#upload-status-page-11)). Then `thing=<uuid>/collection.json` must open from the bucket. Public read is a setting at your provider. A key that lets
   the board write does not make the files public. On source.coop the guide
   uses a private intake product, and copying to a public one is your own job
   today.

### Which board can start today

A board with its factory firmware has its own path, [First flash](first-flash.md).
It is one file and one command per board, after a full backup, and it replaces
the factory firmware. The path is built and host tested. No board has a dated
bench record for it yet, and no release holds the files yet, so today you make
the file from your own build.

The normal flash tasks are for updates. They refuse a board whose backup has
another NVS partition than OpenSensor uses, 0x5000 bytes at 0x9000. That
protects saved settings.

| Board | First flash path | Normal flash task on its original image |
| --- | --- | --- |
| Waveshare ESP32-S3-SIM7670G-4G V2 | Built, not bench proven | Works by the record. The one unit we have carried a matching partition when it arrived and was flashed with `waveshare-flash` |
| M5Stack CoreS3 | Built, not bench proven | Refused. The UIFlow image it shipped with has a 0x6000 byte NVS |
| Waveshare ESP32-S3-ePaper-3.97 | Built, not bench proven | Refused, its factory image has a 0x6000 byte NVS |
| ELECROW CrowPanel 4.2" | Built, not bench proven | Not known. We have no confirmed factory image. Check your own backup as shown below |

Any of the four that already runs OpenSensor passes the normal flash task. The
first flash command reads the board itself and refuses one that holds our
settings or firmware. Both checks run before anything is written. To look earlier, run
`pixi run backup-partitions backup/<file>.bin` and read the `nvs` row. The
erase and backup waivers on the two e-paper board pages were given by the
project owner for the project's own units. They are not instructions for yours.

The join page and the station form on opensensor.space are for the older
Raspberry Pi Enviro+ stations. They do not register an ESP32 Thing.

## Add a sensor or a board

| Goal | Read | Prove it on a computer |
| --- | --- | --- |
| Driver for a new part | [embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs#readme), which may have it already | Its own host tests |
| Sensor module, columns, units | [Sensor plugins](plugins/README.md) | `pixi run plugin-contract` |
| New board app | [Board porting](board-porting.md), and [Add your own board or sensor](https://github.com/walkthru-earth/opensensor-space-mobile/blob/main/docs/your-first-board.md) for what the app shows | `pixi run plugin-new-board`, then `pixi run gate` |
| New measured property | stac-opensensor [CONTRIBUTING](https://github.com/walkthru-earth/stac-opensensor/blob/main/CONTRIBUTING.md) | Its `npm ci`, then `npm run validate -- <file>`. After the merge there, [bring it here](../../tools/AGENTS.md#update-the-stac-opensensor-copies) |

Start with the working example in
[`plugins/examples/`](plugins/examples/), a weather board with a BME280.

- Copy `weather.board.json` to
  `firmware/esp-idf-example-weather-s3/app/board.json`, and
  `bme280.module.json` to
  `firmware/common/sensors/modules/bme280/module.json`. Then run
  `pixi run plugin-new-board firmware/esp-idf-example-weather-s3/app/board.json`.
  It takes a board file only at `firmware/esp-idf-*/*/board.json`, and it stops
  with `unknown module bme280` when the module is not in place.
- After that command two checks fail, which is expected.
  `pixi run plugin-contract` needs the steps in
  [Contract and publish](board-porting.md#contract-and-publish).
  `pixi run boards-test` needs the LIVE fixture from there and the
  registration files in step 3 of the
  [porting sequence](board-porting.md#porting-sequence). Each message names the
  missing piece.
- A shipped column never changes. A new sensor on a shipped board appends a
  segment, see [the append only baseline](plugins/README.md#the-append-only-baseline-shippedlock).
- Only ESP32-S3 is verified. The repo has no board simulator, so pins, buses
  and power need the real board.

## Build another client

| Path | Use it for | Contract |
| --- | --- | --- |
| Object storage | Dashboards, research, anything that can wait for a file | [Use the data](#use-the-data) |
| LAN | A gateway or home server on the same network | [Python client](client.md), [LAN transport](ble-sync-protocol.md#lan-transport-v3) |
| BLE | A phone app, first setup and the LAN token | [Sync protocol](ble-sync-protocol.md) |

For Python on the same network start with
[Read a board from Python](client.md). It is a small read only client with an
example that prints PM2.5 from any board. It is not a published package yet.
The reference for everything else is [`tools/ble_sync.py`](../../tools/ble_sync.py), which speaks BLE and LAN.
`pixi run ble-sync --help` lists its commands. Its host tests need no board,
`pixi run ble-sync-test`.

A gateway takes this path.

1. Pair once over BLE and save the LAN token with
   `pixi run ble-sync token --save <file>`. The token is a secret, and only an
   authenticated BLE link gives it out.
2. Put the Thing on Wi-Fi, in the app or with `ble-sync set`. Wi-Fi is off by
   default. LAN sync (`lan.on`) is on by default and runs only while Wi-Fi is
   connected.
3. Find the Thing with mDNS, service `_ossync._tcp`. The record shows a short
   hash, not the Thing id.
4. Open the LAN session with the token. Read `LIVE` for current values, or
   list and fetch finalized files and check each one. A LIVE key means the
   same thing on every board, and the board template maps it to a column and
   unit.
5. Keep the files unchanged. The Thing id, boot id and sequence number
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
