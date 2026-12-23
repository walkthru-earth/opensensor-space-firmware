"""Check the Waveshare PMS5003T, SEN63C and SPS30 dictionary and synthetic files with two readers.

Host fixtures establish field mapping and file contracts, not SD endurance,
power-loss durability, environmental accuracy or device sampling timing.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from h3_library import library_flags
import sensor_codecs_library

import duckdb
import board_template
import contract_columns
import footer_contract
import live_key_fixture
import pyarrow as pa
import pyarrow.parquet as pq
from host_cxx import CXX_STD

FIRMWARE = Path(__file__).resolve().parents[1] / "firmware/esp-idf-waveshare-sim7670g/logger"

TEMPLATES = "waveshare-esp32-s3-sim7670g"
SENSORS = [{"model": "PMS5003T", "prefix": "", "firmware": "145"},
           {"model": "SPS30", "prefix": "sps30_", "firmware": "2.3"},
           {"model": "SEN63C", "prefix": "sen6x_", "firmware": "4.0"}]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def close(value: float | None, expected: float) -> bool:
    return value is not None and abs(value - expected) < 1e-4


def flags(value: int | None) -> int | None:
    """The uint32 register behind an INT32 flags column."""
    return None if value is None else value & 0xFFFFFFFF


def check_i2c_sensors(row: dict, i: int) -> None:
    """The SEN63C and SPS30 columns (#292). Rows 0 to 3 hold statuses 0 to 3."""
    valid = i > 3
    require(row["sen6x_status"] == row["sps30_status"] == min(i, 4), "SEN63C and SPS30 status")
    require(flags(row["sen6x_flags"]) == {0: None, 3: 1 << 11, 7: 0x80000001}.get(i, 0), "SEN63C flags, bit 31 too")
    require(flags(row["sps30_flags"]) == (None if i in (0, 5) else 1 << 4 if i == 3 else 0), "SPS30 flags")
    for name, expected in (("sen6x_pm1_ug_m3", 1.1), ("sen6x_pm25_ug_m3", 2.2), ("sen6x_pm4_ug_m3", 3.3),
                           ("sen6x_pm10_ug_m3", 4.4), ("co2_ppm", 612), ("sps30_pm1_ug_m3", 1.5),
                           ("sps30_pm25_ug_m3", 2.5), ("sps30_pm4_ug_m3", 3.5),
                           ("sps30_pm10_ug_m3", 4.5), ("sps30_nc05_per_cm3", 10.5),
                           ("sps30_nc1_per_cm3", 11.5), ("sps30_nc25_per_cm3", 12.5),
                           ("sps30_nc4_per_cm3", 13.5), ("sps30_nc10_per_cm3", 14.5),
                           ("sps30_typical_particle_size_um", 0.5)):
        require(close(row[name], expected) if valid else row[name] is None, f"valid gate: {name}")
    for name, expected in (("sen6x_nc05_per_cm3", 10.1), ("sen6x_nc1_per_cm3", 10.2), ("sen6x_nc25_per_cm3", 10.3),
                           ("sen6x_nc4_per_cm3", 10.4), ("sen6x_nc10_per_cm3", 10.5)):
        require(close(row[name], expected) if valid and i != 5 else row[name] is None, f"number gate: {name}")
    # The climate needs a fresh result only, not the PM warm-up.
    for name, expected in (("sen6x_temperature_c", -1.0), ("sen6x_humidity_percent", 45.67)):
        require(row[name] is None if i in (0, 2) else close(row[name], expected), f"climate gate: {name}")


def check_file(path: Path, dictionary: dict, corrected: bool, compressed: bool, located: bool) -> None:
    parquet = pq.ParquetFile(path)
    table = parquet.read()
    fields = dictionary["fields"]
    require(table.num_rows == 90, "row count")
    require(table.column_names == [field["name"] for field in fields], "dictionary order")
    utc_fields = {field["name"] for field in fields if field["unit"] == "us_since_unix_epoch"}
    require(utc_fields == {"event_time_utc_us"}, "UTC annotation scope")
    types = {1: pa.int32(), 2: pa.int64(), 4: pa.float32(), 6: pa.binary()}
    for field, definition in zip(parquet.schema_arrow, fields, strict=True):
        expected = (pa.timestamp("us", tz="UTC") if field.name in utc_fields else
                    pa.uint8() if definition["unit"] == "uint8_code" else types[definition["type"]])
        require(field.type == expected and field.nullable, f"schema: {field.name}")
        require(field.metadata[b"PARQUET:field_id"] == str(definition["field_id"]).encode(),
                f"Iceberg field_id: {field.name}")
    # The `opensensor` key, valid against the pinned footer.json (#88), and
    # the `geo` key with the bbox of the rows (#83).
    bbox = footer_contract.check_location(path, located)
    dict_sha, desc = footer_contract.board_digests(FIRMWARE)
    footer = footer_contract.check_file(path, dict_sha=dict_sha, desc=desc, bbox=bbox)
    footer_contract.check_document(footer, dictionary, TEMPLATES, compressed=compressed, row_groups=1,
                                   sensors=SENSORS, plantower=True)
    footer_contract.check_logger_columns(table, footer, corrected)
    require(dictionary["schema"] == "waveshare-sim7670g-telemetry-v8" and dictionary["schema_version"] == 8, "schema identity")
    require(dictionary["dictionary"] == "waveshare-sim7670g-telemetry-v11", "dictionary identity")
    require(parquet.metadata.created_by ==
            f"opensensor-space-firmware version 0.3 (build {dictionary['firmware']})", "Waveshare writer identity")
    config = json.loads(footer["acquisition"]["config"])
    require(config["sample_interval_ms"] == 10000 and config["pms_stale_after_ms"] == 5000 and
            config["pms_warmup_us"] == 30000000 and config["pms_model"] == "PMS5003T", "configuration")
    require(config["battery_percent"] == "gauge-soc-uncapped" and config["sensor_serial"] == "owner-provisioned-nvs" and
            not any("batch" in key for key in config), "0008 configuration text")
    require((config["pms_uart_rx"], config["pms_uart_tx"], config["pms_baud"]) == (1, 2, 9600),
            "board UART mapping")
    require(config["battery_health"] == {
        "source": "max17048-vcell", "external_power_mv": 4240, "external_power_hysteresis_mv": 20,
        "low_enter_mv": 3500, "critical_enter_mv": 3350, "hysteresis_mv": 75,
        "debounce_samples": 3, "settling_minutes": 60, "calibration": "uncalibrated-defaults",
        "critical_action": "finalize-and-pause-until-recovery"}, "battery health thresholds")
    require((config["i2c_sda"], config["i2c_scl"], config["i2c_hz"]) == (15, 16, 100000), "gauge bus mapping")
    require(config["sen6x"] == {
        "model": "SEN63C", "address": 0x6B, "pm_warmup_us": 30000000, "stale_after_us": 3000000,
        "temperature_range_c": [-40, 80], "humidity_range_percent": [0, 100],
        "settings": "power-on-defaults"}, "SEN63C configuration")
    require(config["sps30"] == {
        "address": 0x69, "format": "float32", "warmup_us": 30000000, "stale_after_us": 3000000,
        "max_value": 65535}, "SPS30 configuration")
    group = parquet.metadata.row_group(0)
    require(parquet.metadata.num_row_groups == 1 and group.num_rows == 90, "row groups")
    by_name = {field["name"]: i for i, field in enumerate(fields)}
    require([(column.column_index, column.descending) for column in group.sorting_columns] ==
            [(by_name["sequence"], False)], "sequence ordering declaration")
    sequence = group.column(by_name["sequence"]).statistics
    require((sequence.min, sequence.max, sequence.null_count) == (0, 89, 0), "sequence bounds")
    ambient = group.column(by_name["ambient_temperature_c"]).statistics
    require(ambient.null_count == 5 and abs(ambient.min + 3.7) < 1e-6 and
            abs(ambient.max + 3.7) < 1e-6, "signed temperature bounds")
    utc = group.column(by_name["event_time_utc_us"]).statistics
    require(utc.null_count == 0 and utc.has_min_max, "UTC bounds")
    for name, expected, nulls in (("battery_mv", 4000, 2), ("battery_percent", 75.5, 3)):
        stats = group.column(by_name[name]).statistics
        require(stats.null_count == nulls and stats.min == stats.max == expected,
                f"battery null and valid statistics: {name}")
    for i in range(len(fields)):
        require(group.column(i).compression == ("LZ4" if compressed else "UNCOMPRESSED"), "codec")
    table = pa.table({name: column.cast(pa.int64()) if name in utc_fields else column
                      for name, column in zip(table.column_names, table.columns, strict=True)})
    for i, row in enumerate(table.to_pylist()):
        require(row["sensor_status"] == ([0, 1, 2, 3, 5][i] if i < 5 else 4), "PMS gates")
        for offset, name in enumerate(("pm1_cf1_ug_m3", "pm25_cf1_ug_m3", "pm10_cf1_ug_m3",
                                       "pm1_ug_m3", "pm25_ug_m3", "pm10_ug_m3",
                                       "particles_gt03_per_01l",
                                       "particles_gt05_per_01l", "particles_gt10_per_01l",
                                       "particles_gt25_per_01l")):
            require(row[name] == (offset + 1 if i >= 5 else None), f"PMS word mapping: {name}")
        require(row["ambient_temperature_c"] is None if i < 5 else
                abs(row["ambient_temperature_c"] + 3.7) < 1e-6, "temperature validity")
        require(row["relative_humidity_percent"] is None if i < 5 or i == 6 else
                abs(row["relative_humidity_percent"] - 63.4) < 1e-5, "RH validity and range")
        require(row["battery_mv"] == (None if i < 2 else 4000) and row["battery_percent"] == (None if i < 3 else 75.5),
                "absent, read error, voltage only and uncapped gauge values")
        crate = row["battery_charge_rate_percent_per_h"]
        require((crate is None) if i < 2 else abs(crate + 2.08) < 1e-5, "signed CRATE")
        require(row["battery_health_state"] == (None if i == 0 else 0 if i < 4 else 2),
                "battery health null, unknown until debounced, then ok")
        check_i2c_sensors(row, i)
    with duckdb.connect() as connection:
        other = connection.sql(
            "SELECT * REPLACE (epoch_us(event_time_utc_us) AS event_time_utc_us) "
            "FROM read_parquet(?, hive_partitioning=false)",
            params=[str(path)]).to_arrow_table()
    # check_location compares geometry, which DuckDB presents as GEOMETRY.
    table = table.drop_columns([footer_contract.GEOMETRY])
    other = other.drop_columns([footer_contract.GEOMETRY])
    require(table.equals(other, check_metadata=False), "PyArrow/DuckDB values and nulls")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--dictionary-out", type=Path)
    parser.add_argument("--file-out", type=Path, help="keep one written file, for test_four_board_files.py")
    parser.add_argument("--write-template", action="store_true",
                        help="regenerate telemetry_template.h and telemetry_descriptor_digest.h")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    firmware = root / "firmware/esp-idf-waveshare-sim7670g/logger"
    common = root / "firmware/common"
    with tempfile.TemporaryDirectory(prefix="waveshare-contract-") as temporary:
        directory = Path(temporary)
        executable = directory / "fixture"
        # A pure header compiles alone, so it never leans on include order.
        codecs = sensor_codecs_library.include_flags(root)
        for header in ("embedded_sensor_codecs/pms_status.h",):
            alone = directory / f"{Path(header).stem}_alone.cpp"
            alone.write_text(f"#include <{header}>\n")
            subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-fsyntax-only", *codecs,
                            str(alone)], check=True)
        print("PASS pms_status.h compiles on its own", flush=True)
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", *codecs]
        for include in ("src", "sensors/modules", "logger/src", "connectivity/src", "runtime/src",
                        "gnss/src", "power/src"):
            command += ["-I", str(common / include)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        command += ["-I", str(common / "power/src"),
                    *library_flags(root, directory, args.sanitize),
                    str(root / "tools/test_waveshare_contract.cpp"),
                    str(common / "logger/src/os_logger_live.cpp"),
                    str(common / "gnss/src/os_gnss.cpp"),
                    str(common / "power/src/os_battery_health.cpp"),
                    str(common / "src/parquet_writer.cpp"), str(common / "src/lz4_codec.cpp"),
                    *sensor_codecs_library.sources(root), "-o", str(executable)]
        subprocess.run(command, check=True)
        dictionary = json.loads(subprocess.check_output([str(executable), "dictionary"], text=True))
        require(dictionary["sha256"] == hashlib.sha256((firmware / "telemetry_fields.inc").read_bytes()).hexdigest(),
                "stale compiled dictionary digest")
        if board_template.run(executable, firmware, dictionary, [firmware / "main.cpp"], args.write_template,
                              "pixi run python tools/test_waveshare_contract.py --write-template") is None:
            return
        fields = dictionary["fields"]
        names = {field["name"] for field in fields}
        contract_columns.check(TEMPLATES, fields)
        require(len(fields) == len(names) == 50, "unique versioned fields")
        require([f["live"] for f in fields if f["live"]] == [
            "utc", "seq", "st", "pm1", "pm25", "pm10", "t", "rh", "c1", "c25", "c10", "n03", "n05", "n1", "n25",
            "bat", "pct", "bstate", "sen", "m1", "m25", "m10", "m4", "co2", "sps", "s25"], "LIVE keys in field order")
        inc = (firmware / "telemetry_fields.inc").read_text()
        rows = re.findall(r'^FIELD\((\w+), .*, "([a-z0-9_]*)", ([0-9])\)$', inc, re.M)
        require(rows == [(f["name"], f["live"], str(f["decimals"])) for f in fields],
                "dictionary carries every LIVE key and decimals")
        require(all(f["decimals"] == 0 if f["type"] != 4 else 0 <= f["decimals"] <= live_key_fixture.MAX_LIVE_DECIMALS
                    for f in fields),
                f"decimals is 0 for integer fields and at most {live_key_fixture.MAX_LIVE_DECIMALS} for Float")
        # Two sensors may measure one property. One procedure never repeats it.
        require(len({(field["property"], field["procedure"]) for field in fields}) == len(fields),
                "one column per property and procedure")
        require(not names.intersection({"particles_gt50_per_01l", "particles_gt100_per_01l",
                                        "imu_temperature_c", "accel_x_g", "rtc_read_ok", "touch_points"}),
                "no invented PMS5003T bins or CoreS3 peripherals")
        require(dictionary["firmware"] == "idf-waveshare-parquet-v2.41", "firmware identity")
        footer_contract.check_board(executable, firmware, dictionary, TEMPLATES, sensors=SENSORS, plantower=True)
        live = subprocess.check_output([str(executable), "live"], text=True).strip()
        live_key_fixture.assert_rejects_drift("waveshare", dictionary["sha256"], dictionary["firmware"], live)
        live_key_fixture.check("waveshare", dictionary["sha256"], dictionary["firmware"], live)
        print("PASS Waveshare LIVE keys match the frozen fixture for digest " + dictionary["sha256"][:8], flush=True)
        live_key_fixture.check_key_meaning("waveshare", dictionary["sha256"], fields)
        print("PASS each LIVE key maps to one field across all digests and is in the protocol LIVE table", flush=True)
        for field in fields:
            require(re.fullmatch(r"[a-z][a-z0-9_]*", field["name"]) is not None, "safe field name")
            require(all(field[key] for key in ("procedure", "unit", "validity")), "complete metadata")
            require(re.fullmatch(r"http://vocab\.nerc\.ac\.uk/(collection/P07/current/[A-Z0-9]+|standard_name/[a-z][a-z0-9_]*)/"
                                 r"|urn:walkthru-earth:property:[a-z][a-z0-9_]*", field["property"]) is not None
                    and re.search(r"cores3|waveshare|sim76|simcom|m5|esp32|espressif|pms|plantower|bmi|bmm|bosch|ltr|lite_on|liteon|axp|x_powers|xpowers|bm8563|belling|ft6336|focaltech|max1704|maxim|sht|sensirion", field["property"]) is None,
                    "board neutral property")
        for corrected in (False, True):
            for compressed in (False, True):
                for located in (False, True):
                    path = directory / f"{corrected}-{compressed}-{located}.parquet"
                    subprocess.run([str(executable), str(path), "lz4" if compressed else "none",
                                    "corrected" if corrected else "anchored",
                                    "located" if located else "unset"], check=True)
                    check_file(path, dictionary, corrected, compressed, located)
                    print(f"PASS Waveshare 90 x 50: corrected={corrected} lz4={compressed} location={located}; both readers", flush=True)
        if args.file_out:
            shutil.copyfile(directory / "True-True-True.parquet", args.file_out)
        if args.dictionary_out:
            with args.dictionary_out.open("x") as output:
                json.dump(dictionary, output, indent=2)
                output.write("\n")
    print("PASS PMS5003T, SEN63C and SPS30 mapping, null gates, dictionary, clock epochs and provenance")


if __name__ == "__main__":
    main()
