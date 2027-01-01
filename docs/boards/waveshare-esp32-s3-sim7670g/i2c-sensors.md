# SEN63C and SPS30 on the Waveshare V2 gauge bus

Two optional Sensirion sensors share the I2C bus of the MAX17048 gauge (#292),
beside the PMS5003T, so one Thing can compare three particle sensors in the
same air. **Nothing here has been wired or measured on the board yet.** The
firmware is host tested against fake sensors only.

Sources, read 2026-12-22.

- [Waveshare V2.0 schematic](https://files.waveshare.com/wiki/ESP32-S3-A-SIM7670X-4G-HAT/ESP32-S3-A-SIM7670X-4G-V2.pdf), SHA-256 `91877a6627b21acb8e20c08a7b3667ad4879a06d9883a878be1abfced57671ca`
- Sensirion SPS30 datasheet version 2.0, D1, June 2023
- Sensirion SEN6x datasheet, see the [CrowPanel wiring notes](../elecrow-crowpanel-epaper-42/README.md)

## Bus

| Part | Address | Role |
| --- | --- | --- |
| MAX17048 | 0x36 | On board gauge |
| OV5640 camera control (SCCB) | 0x3C | Same two wires. This firmware never talks to it |
| SEN63C | 0x6B | Optional sensor |
| SPS30 | 0x69 | Optional sensor. A SEN5x has the same address, wire one or the other |

SDA is GPIO15 and SCL is GPIO16, at 100 kHz, the most the SPS30 allows. Only
the board task uses the bus. The pull-ups on the board are 4.7 kOhm (R71 and
R73) and go to CV3V3, the camera rail. **DIP switch 1 (CAM) turns that rail
on.** With CAM off the pull-ups have no power, and only the weak internal
pull-ups of the ESP32 are left. Keep CAM on, or add external pull-ups of about
10 kOhm to 3V3.

## Header P3

Pin numbers are those of connector P3 in the schematic, 1 to 19. They are not
the "physical header pin" numbers in [pms5003t.md](pms5003t.md), which come
from the owner's image. Check the GPIO label on the board before wiring.

| P3 pin | Net | Use |
| --- | --- | --- |
| 1, 2 | VCC3V3 | SEN63C supply |
| 3, 19 | GND | Common return |
| 7 | GPIO46 | **Do not use.** A strapping pin that also goes to the camera connector |
| 8 | GPIO15 | SDA |
| 9 | GPIO16 | SCL |
| 18 | UVBUS | SPS30 and PMS5003T supply, 5 V from USB only |

## SEN63C wiring

| SEN63C pin | Signal | Board |
| --- | --- | --- |
| 1 or 6 | VDD | P3 pin 1, 3V3. **Never 5 V**, the range is 3.15 to 3.6 V |
| 2 or 5 | GND | P3 pin 3 |
| 3 | SDA | P3 pin 8, GPIO15 |
| 4 | SCL | P3 pin 9, GPIO16 |

It draws 75 to 100 mA with peaks up to 200 mA. The same regulator feeds the
ESP32, and the 3V3 sag under both loads has not been measured.

## SPS30 wiring

| SPS30 pin | Signal | Board |
| --- | --- | --- |
| 1 | VDD | P3 pin 18, UVBUS. The range is 4.5 to 5.5 V |
| 2 | SDA | P3 pin 8, GPIO15 |
| 3 | SCL | P3 pin 9, GPIO16 |
| 4 | SEL | GND. It must be low at power up, or the sensor starts in UART mode |
| 5 | GND | P3 pin 19 |

The data pins are open drain, so 3.3 V pull-ups are right. The plug is a JST
ZHR-5. Keep the I2C cable under 10 cm. The metal shield is joined to GND
inside the sensor, so leave it floating. It draws 45 to 65 mA while measuring
and up to 80 mA in the first 200 ms.

## Power on battery and solar

**There is no 5 V without USB.** P3 pin 18 is USB VBUS and nothing else. The
board has no boost converter from the battery to 5 V.

| Supply | SEN63C (3V3) | PMS5003T and SPS30 (5 V) |
| --- | --- | --- |
| USB | Powered | Powered |
| 18650 only | Powered, the 3V3 rail is on whenever VBAT is | **Not powered** |
| Solar only | Powered through VBAT | **Not powered** |

A field Thing with an SPS30 or a PMS5003T needs its own boost converter from
VBAT to 5 V. Firmware cannot fix this. A sensor that sends nothing shows in the
rows. `sensor_status` turns stale (or missing after a boot on battery),
`sps30_status` reads missing, and their values are null.

**Do not rely on the status to find rows from battery time.** On 2027-01-01 the
PMS5003T of our board kept sending on battery, with `sensor_status` 4 (valid) and
values that changed, see the
[bench record](bench-verified.md#release-code-of-v020-2027-01-01). That does not fit
the table above. Nobody has measured the 5 V pin on battery yet, so do not trust
these dust values.

An SPS30 with no supply still hangs on the shared bus. The datasheet does not
say what its data pins then do. If they pull the lines low, the gauge and the
SEN63C fail too. Bench step 5 checks this. Until then, unplug the SPS30 before
a run on battery.

## What the firmware does

- `sensor_bringup.h` probes each sensor once at boot and again while it is
  absent, after 1 s and then up to every 60 s.
- The SEN63C probe is the one the e-paper boards use, a stop and then Get
  Product Name (0xD014). Another product name is refused. It never calls the
  driver's `identify()`. A real SEN63C with firmware 5.2 answers Get Product
  Type (0xD002) with `00085700`
  ([bench result](https://github.com/walkthru-earth/opensensor-space-firmware/issues/292#issuecomment-7930943594),
  measured on the ePaper-3.97). The pinned codecs 1.3.0 take that text, 1.2.0
  did not. The probe stays as it is, because the name is what it checks and
  `identify()` leaves `product_name` empty once the type names the variant.
- The SPS30 probe reads the firmware version, then the product type. A
  readable type other than `00080000` is refused. An unreadable one is logged
  and accepted.
- After an ESP32 reset the SEN63C may still be measuring, so its first start
  waits 24 s, the CO2 conditioning window. It reads missing until then and
  valid about 55 s after boot.
- Both are polled every 500 ms and the device status every 5 s. Status 1
  warming lasts 30 s after a start, and a result older than 3 s is stale.
- A silent SEN63C is restarted after 10 s and a silent SPS30 after 15 s. The
  SPS30 cleans its fan for 10 s once a week and sends nothing new meanwhile,
  so those rows are stale.
- Five failed transactions in a row mark a sensor missing. The other parts on
  the bus carry on.
- Error bits are latched into the next row and then cleared in the sensor.
- A device status read that fails is tried again every 500 ms. When the last
  good read is more than 8 s old (the 5 s interval plus the 3 s stale limit),
  `sen6x_flags` or `sps30_flags` goes null. The log says
  `status_read=stale` once, and `status_read=ok` once it works again. The
  readings carry on. An error seen before that still nulls them in the next row.
- A probe, stop or start can hold the board task for about 1.5 s, so none
  begins in the 2 s before a sample. A plain read is short, but it can still
  delay a sample that falls due while it runs.
- `sps30_flags` is null on SPS30 firmware before 2.2, which has no
  status register.
- The firmware changes no sensor setting. Altitude, CO2 self calibration, the
  temperature offset and the fan cleaning interval stay as the sensor has them.

Columns and LIVE keys are in the
[migration notes](../../shared/mobile-migration.md). The PMS5003T is
the main sensor and has the plain names, such as `pm25_ug_m3`. The SEN63C has the
prefix `sen6x_` and the SPS30 `sps30_`. `co2_ppm` has no prefix.

## Bench steps

Do them in order. Write one dated entry in [bench-verified.md](bench-verified.md)
with the image hash from step 1 and the result of each step. Stop at the first
fail and post the log on #292.

**Before you start.** You need this board with phone setup finished and a TF
card in it, a multimeter, the PMS5003T, the SEN63C and the SPS30. Run
everything from the repository root in one terminal window. Replace `<port>`
with the port that `pixi run ports` shows for this board. Close the phone app
and every other serial program.

**The shared capture.** Steps 1, 3, 4, 7 and 8 use it. It restarts the board,
sets its clock from this computer, records 20 rows, closes the file and prints
the memory report. It takes about 4 minutes. Set `NAME` to the name in the step.

```sh
A=firmware/esp-idf-waveshare-sim7670g/artifacts
NAME=step1
pixi run capture --port <port> --reset --seconds 260 --out $A/$NAME.log \
  --send-on "OS READY" "parquet time $(date +%s)" \
  --send-on "PARQUET ROW sequence=20 " "parquet flush" \
  --send-on "PARQUET READY" "parquet mem"
grep -o 'PARQUET READY name=[^ ]*' $A/$NAME.log | tail -1
```

The last line is `PARQUET READY name=<file>`. Fetch that file, with its folders
in the name. If the fetch times out, run it once more.

```sh
pixi run parquet-device fetch --port <port> "<file>" --out $A/$NAME
F=$(find $A/$NAME -name '*.parquet' | head -1)
```

**The row table.** This prints one line per row with the columns to judge, then
the `health` part of the file footer and the largest delay of a sample.

```sh
pixi run python - "$F" "$A/$NAME.log" <<'PY'
import json, re, sys, duckdb
duckdb.read_parquet(sys.argv[1]).project("""
  sequence AS seq, battery_mv, battery_health_state AS health,
  sensor_status AS pms, sen6x_status AS sen, sps30_status AS sps,
  sen6x_flags AS sen_dev, sps30_flags AS sps_dev, pm25_ug_m3 AS pms_pm25,
  sen6x_pm25_ug_m3 AS sen_pm25, sps30_pm25_ug_m3 AS sps_pm25, co2_ppm,
  sen6x_temperature_c AS t, sen6x_humidity_percent AS rh
""").order("seq").show(max_rows=200, max_width=250)
footer = duckdb.sql("SELECT decode(value) FROM parquet_kv_metadata(?) "
                    "WHERE decode(key) = 'opensensor'", params=[sys.argv[1]]).fetchall()
print(json.loads(footer[0][0])["health"])
rows = re.findall(r"PARQUET ROW .*jitter_us=(-?\d+)", open(sys.argv[2], errors="replace").read())
print("late_ms", max(map(int, rows)) // 1000 if rows else "no PARQUET ROW line")
PY
```

In every step `rows_dropped` and `sample_deadlines_missed` must be 0, `seq` has no
gap and `late_ms` is below 200. A status of 4 means valid and 0 means missing.

1. **New image, no new sensor.** Leave the PMS5003T and the 18650 connected as
   they are. Do not connect the SEN63C or the SPS30. Build the image, run the
   five commands of
   [before any physical flash write](../../../AGENTS.md#before-any-physical-flash-write),
   then flash with the backup file they made.

   ```sh
   pixi run waveshare-build logger
   pixi run sha256sum firmware/esp-idf-waveshare-sim7670g/build/logger/opensensor_waveshare.bin
   pixi run waveshare-flash <port> backup/waveshare-sim7670g-v2-flash-<timestamp>.bin
   ```

   Run the shared capture with `NAME=step1`, then the row table.

   ```sh
   grep -E 'firmware=|OS GAUGE bus_ready|OS SEN6X|OS SPS30|PARQUET HOLD|DIAG heap' $A/step1.log
   ```

   - Expected lines. `firmware=idf-waveshare-parquet-v2.44`,
     `OS GAUGE bus_ready=1`, one `OS SEN6X absent`, one `OS SPS30 absent` and
     `PARQUET HOLD state=ready rows=8640 row_bytes=252`.
   - Pass when all lines are there, `health` and `battery_mv` look as before,
     `pms` is 4 in the last 10 rows, `sen` and `sps` are 0, the other SEN63C and
     SPS30 columns are empty, and `psram_min` in the last `DIAG heap` line is
     above 1000000. That limit is our margin, not a datasheet value. Write the
     measured number in the entry.
   - Fail when a line is missing, `rows` is below 8640 or a limit above is
     broken.
2. **Supply voltages.** Keep USB in. Check that the CAM DIP switch is on.
   Measure against P3 pin 19 (GND).
   - Pass when P3 pin 18 reads 4.5 to 5.5 V and P3 pin 1 reads 3.15 to 3.6 V.
   - Fail otherwise. Do not connect a sensor.
3. **SEN63C.** Unplug USB, switch the battery off and wire the SEN63C from the
   table above. Plug USB in, switch the battery on and run the shared capture
   with `NAME=step3`, then the row table. Measure 3V3 at the sensor when the
   fan starts, about 24 s into the capture.
   - Expected lines. `OS SEN6X present product=SEN63C` and `OS SEN6X started`.
   - Pass when `sen` is 4 in the last 10 rows, `co2_ppm`, `t` and `rh` fit the
     room, `sen_dev` is 0, `health` is as in step 1 and 3V3 stays above 3.15 V.
   - Fail when `OS SEN6X lost` appears or `sen` stays below 4.
4. **SPS30.** Power off as in step 3 and wire the SPS30 from the table above,
   with SEL to GND. Power on and run the shared capture with `NAME=step4`, then
   the row table.
   - Expected line. `OS SPS30 present product=00080000`. Note its `version`.
   - Pass when `sps` and `sen` are both 4 in the last 10 rows and `health` is as
     in step 1. `sps_dev` is 0, or empty when `version` is below 2.2.
   - Leave the board running in one room for an hour and compare the three
     PM2.5 columns. This has no pass limit, write the numbers down.
5. **Battery only.** Leave everything wired, unplug USB and read the board over
   BLE for ten minutes.

   ```sh
   pixi run ble-sync live --seconds 600
   ```

   - Pass when P3 pin 18 reads 0 V, `sen` stays 4, `co2` and `bat` stay numbers
     and `sps` goes to 0.
   - Fail when `sen` or `bat` stops too. The unpowered SPS30 then holds the bus.
     Unplug it, check that both come back, and write that down.
6. **USB back.** Plug USB in while the command of step 5 runs again.
   - Pass when `pms` and `sps` are both 4 again within two minutes.
7. **Loose data wires.** Run the shared capture with `NAME=step7`, but with
   `--seconds 560` and `sequence=50 `. After row 10 pull the SDA wire of the
   SPS30 and put it back after row 20. After row 25 pull the SDA wire of the
   SEN63C and put it back after row 35. Then print the row table.
   - Expected lines. `OS SPS30 lost`, `OS SPS30 present`, `OS SEN6X lost` and
     `OS SEN6X present`.
   - Pass when only the pulled sensor goes empty and both are at 4 at the end.
8. **Reset while measuring.** Leave both sensors measuring for a minute, then
   run the shared capture with `NAME=step8`. The capture itself resets the
   ESP32 while the sensors keep their power. Print the row table.
   - Pass when `sen` reaches 4 and `sen_dev` is 0 in every row that has it.
   - Fail when `sen_dev` holds any other number.
9. **All parts on one bus.** No separate build, no 0xD002 command and no bus
   scan are needed here. The product type was already read on another board, see
   the [result](https://github.com/walkthru-earth/opensensor-space-firmware/issues/292#issuecomment-7930943594).
   This step only reads the log of step 4.

   ```sh
   grep -cE 'OS (SEN6X|SPS30) present' $A/step4.log
   grep -E 'OS (SEN6X|SPS30) (lost|stale|status)|OS GAUGE' $A/step4.log
   ```

   - Pass when the first command prints 2, and the second prints
     `OS GAUGE bus_ready=1` and no `lost`, `stale` or `status_read=stale` line.
   - Fail when a sensor was lost with nobody touching the wires.
10. **One file over USB, BLE and LAN.** Use the file of step 4, which came over
    USB. `<file>` is its name from step 4. The board must be on your Wi-Fi.
    `<ip>` is the `ip` that the first command prints. Accept the pairing request
    and type the device PIN if the computer asks.

    ```sh
    pixi run ble-sync config
    pixi run ble-sync fetch "<file>" --out $A/step10-ble
    pixi run ble-sync token --save $A/lan-token.txt
    pixi run ble-sync --lan <ip> --token-file $A/lan-token.txt fetch "<file>" --out $A/step10-lan
    find $A/step4 $A/step10-ble $A/step10-lan -name '*.parquet' -exec pixi run sha256sum {} +
    F=$(find $A/step4 -name '*.parquet' | head -1)
    pixi run python tools/inspect_parquet.py "$F"
    for digest in af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c 19eaf306ba90f8e204f666c1180ca25585d4a8872b965dbc2b894de5cf8af40f; do
      grep -a -q $digest "$F" && echo "$digest found" || echo "$digest MISSING"
    done
    rm $A/lan-token.txt
    ```

    - Pass when `sha256sum` prints three equal hashes, the inspect output says
      `50 columns` and ends with `PASS`, and both digests are found.
    - Fail otherwise. Never post the token file.
