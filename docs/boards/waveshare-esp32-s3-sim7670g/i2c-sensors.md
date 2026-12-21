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
VBAT to 5 V. Firmware cannot fix this. On battery the rows say so. `pms_status`
turns stale (or missing after a boot on battery), `sps30_status` reads
missing, and their values are null.

An SPS30 with no supply still hangs on the shared bus. The datasheet does not
say what its data pins then do. If they pull the lines low, the gauge and the
SEN63C fail too. Bench step 5 checks this. Until then, unplug the SPS30 before
a run on battery.

## What the firmware does

- `sensor_bringup.h` probes each sensor once at boot and again while it is
  absent, after 1 s and then up to every 60 s.
- The SEN63C probe is the one the e-paper boards use, a stop and then Get
  Product Name (0xD014). It never calls the driver's `identify()`, which needs
  Get Product Type (0xD002), and no real SEN63C has answered that yet. Another
  product name is refused.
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
- `sps30_device_status` is null on SPS30 firmware before 2.2, which has no
  status register.
- The firmware changes no sensor setting. Altitude, CO2 self calibration, the
  temperature offset and the fan cleaning interval stay as the sensor has them.

Columns and LIVE keys are in the
[migration notes](../../shared/mobile-migration.md). The SEN63C climate is
`sen6x_temperature_c` and `sen6x_humidity_percent` here, because the PMS5003T
already owns `ambient_temperature_c` and `relative_humidity_percent`.

## Bench steps

Each step needs a dated entry in [bench-verified.md](bench-verified.md) with
the image hash.

1. With no sensor wired, flash v2.34 after the full
   [backup sequence](../../../AGENTS.md#before-any-physical-flash-write). Check
   that `OS SEN6X absent` and `OS SPS30 absent` appear once each, that the
   gauge and PMS5003T rows are as before and that no row is late.
2. Power off. Check CAM (DIP 1) is on. With USB power on and nothing wired,
   measure P3 pin 18 at 4.5 to 5.5 V and P3 pin 1 at 3.15 to 3.6 V.
3. Wire the SEN63C alone. Check `OS SEN6X present product=SEN63C`, then status
   4 about 55 s after boot and plausible CO2, PM, temperature and humidity.
   Measure 3V3 at the sensor during the fan start.
4. Wire the SPS30 with SEL to GND. Check `OS SPS30 present product=00080000`,
   note its firmware version, and check status 4 within 35 s. Compare the three
   PM2.5 columns over at least one hour.
5. Unplug USB and run on the 18650. P3 pin 18 must read 0 V. Check that the
   gauge and SEN63C rows still arrive with the unpowered SPS30 attached. If
   they do not, the SPS30 holds the bus.
6. Plug USB back in. Both 5 V sensors must come back within about 60 s and warm
   up again.
7. Unplug and replug each sensor's data lines in turn. Only its own columns may
   go null.
8. Reset the ESP32 while all sensors run. The SEN63C must start without a CO2
   error bit in `sen6x_device_status`.
9. In a separate bench build, run the
   [0xD002 check and the bus scan](https://github.com/walkthru-earth/opensensor-space-firmware/issues/292#issuecomment-7929362798).
   Record the 0xD002 and 0xD014 replies idle and measuring, and scan once cold
   and once warm. Read the gauge before and after.
10. Read one finalized file back over USB, BLE and LAN and check 88 columns,
    the new dict and desc, and the values of steps 3 and 4.
