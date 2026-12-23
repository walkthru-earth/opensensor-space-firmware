"""Run the real logger with the real config and hooks of each board and read the
Parquet files it leaves (decision 0008).

`os_logger.cpp` and the file of each board that holds `kSelfTestField`, the
config and the collect hook are compiled unchanged against the ESP-IDF doubles
in tools/logger_run_fakes. One boot then writes rows from before the first UTC
time, a clock correction, a worker that stalls, a loop that comes late and a
new typed serial. The columns the logger fills itself, the footer `clock`,
`sensors` and `health` and the boot self test are compared with what happened.

Then each line that could break one of these with no other test noticing is
broken in a copy, and a check here must fail.

This proves the wiring, not the timing, the radios, a card or a real sensor.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import pyarrow.parquet as pq

import contract_columns
import footer_contract
import h3_library
from host_cxx import CXX_STD
import sensor_codecs_library

ROOT = Path(__file__).resolve().parents[1]
COMMON = ROOT / "firmware/common"
RESTORE_SOURCE = "firmware/esp-idf-crowpanel-epaper/logger/history_restore.cpp"
LOGGER = "firmware/common/logger/src/os_logger.cpp"
INCLUDES = ("src", "logger/src", "runtime/src", "connectivity/src", "location/src", "power/src", "gnss/src",
            "gnss_reader/src", "sensors/modules", "stac/src", "upload/src", "text/src", "epaper_ui/include")
# Real sources next to os_logger.cpp. What is not here is a double in
# logger_run_radio.cpp or in the fake headers.
SOURCES = ("logger/src/os_logger_live.cpp", "logger/src/os_logger_status.cpp", "logger/src/os_logger_copy_back.cpp",
           "runtime/src/device_config.cpp", "runtime/src/debug_log.cpp", "connectivity/src/archive_sync.cpp",
           "connectivity/src/disconnect.cpp", "stac/src/os_stac_item.cpp", "gnss/src/os_gnss.cpp",
           "power/src/os_battery_health.cpp", "src/boot_self_test.cpp", "src/sha256_stream.cpp",
           "src/parquet_writer.cpp", "src/parquet_columns.cpp", "src/parquet_reader.cpp", "src/lz4_codec.cpp",
           "epaper_ui/src/history.cpp")
PLANTOWER = {"sensor_checksum_errors": 5, "sensor_length_errors": 6, "sensor_error": 0}
SEN63C = {"model": "SEN63C", "prefix": "", "firmware": "4.0"}


class Board:
    def __init__(self, slug: str, name: str, source: str, sensors: list[dict], health: dict, *includes: str,
                 serials: tuple[str, str] | None = None):
        self.slug, self.name, self.source, self.sensors, self.health = slug, name, source, sensors, health
        self.serials = serials
        self.unit = f"tools/logger_run_{name}.cpp"
        self.includes = [ROOT / path for path in includes]


BOARDS = (
    Board("m5stack-cores3", "cores3", "firmware/esp-idf-cores3/bringup/telemetry_logger.cpp",
          [{"model": "PMSA003", "prefix": "", "firmware": "151"}], PLANTOWER,
          "firmware/esp-idf-cores3/bringup", "tools/host_fakes/cores3_m5"),
    Board("waveshare-esp32-s3-sim7670g", "waveshare", "firmware/esp-idf-waveshare-sim7670g/logger/main.cpp",
          [{"model": "PMS5003T", "prefix": "", "firmware": "145"},
           {"model": "SEN63C", "prefix": "sen6x_", "firmware": "4.0"},
           {"model": "SPS30", "prefix": "sps30_", "firmware": "2.3"}], PLANTOWER,
          "firmware/esp-idf-waveshare-sim7670g/logger", "firmware/esp-idf-waveshare-sim7670g",
          serials=("PMS5003T-202608011", "PMS5003T-202608012")),
    Board("elecrow-crowpanel-epaper-42", "crowpanel", "firmware/esp-idf-crowpanel-epaper/logger/main.cpp",
          [SEN63C], {}, "firmware/esp-idf-crowpanel-epaper/logger", "firmware/esp-idf-crowpanel-epaper/display",
          "firmware/esp-idf-crowpanel-epaper"),
    Board("waveshare-esp32-s3-epaper-397", "epaper397", "firmware/esp-idf-waveshare-epaper-397/logger/main.cpp",
          [SEN63C], {}, "firmware/esp-idf-waveshare-epaper-397/logger", "firmware/esp-idf-waveshare-epaper-397/display",
          "firmware/esp-idf-waveshare-epaper-397"),
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def microseconds(value) -> int:
    return value.value // 1000 if hasattr(value, "value") else value


def check_run(board: Board, output: str, archive: Path) -> str:
    """The two files of one boot against the ROW and ANCHOR lines."""
    report, log = output.split("LOG\n", 1)
    found = re.findall(r"^ROW sequence=(\d+) mono_us=(\d+) worker=([01]) selftest=(\w+)$", report, re.M)
    rows = [(int(sequence), int(mono), verdict) for sequence, mono, _, verdict in found]
    anchors = [(int(a), int(b)) for a, b in re.findall(r"^ANCHOR mono_us=(\d+) utc_us=(\d+)$", report, re.M)]
    require(len(anchors) == 2, "two anchors")
    # The self test waits for the sensor, then marks the image valid.
    require([verdict for _, _, verdict in rows[:3]] == ["pending", "pending", "healthy"],
            f"boot self test {[verdict for _, _, verdict in rows[:3]]}\n" + "\n".join(re.findall("SELFTEST.*", log)))
    files = sorted(archive.rglob("*.parquet"))
    require(len(files) == 2 and not list(archive.rglob("*.partial")), f"two finished files, not {files}\n{log}")
    tables = [pq.read_table(path, partitioning=None) for path in files]
    # The queue took 8 of the 10 rows of the stall.
    lost = {int(sequence) for sequence, _, worker, _ in [row for row in found if row[2] == "0"][8:]}
    kept = [(sequence, mono) for sequence, mono, _ in rows if sequence not in lost]
    listed = json.loads(contract_columns.REGISTRY.read_text())
    index = 0
    for number, (path, table) in enumerate(zip(files, tables, strict=True)):
        schema = pq.read_schema(path)
        ids = {field.name: int(field.metadata[b"PARQUET:field_id"]) for field in schema}
        require(ids == {name: listed["columns"][name]["field_id"] for name in listed["boards"][board.slug]},
                f"{path.name} field ids {ids}")
        dict_sha, desc = footer_contract.board_digests(ROOT / Path(board.source).parent)
        chunk = pq.ParquetFile(path).metadata.row_group(0).column(schema.names.index("geometry"))
        stats = chunk.geo_statistics
        footer = footer_contract.check_file(path, dict_sha=dict_sha, desc=desc,
                                            bbox=[stats.xmin, stats.ymin, stats.xmax, stats.ymax])
        clock = footer["clock"]
        require(clock == {"anchor_utc_us": anchors[1][1], "anchor_mono_us": anchors[1][0]},
                f"{path.name} clock {clock} is the anchor of the last row")
        boot = int.from_bytes(bytes.fromhex(footer["firmware"]["boot_id"][:16]), "big", signed=True)
        columns = table.select(["event_time_utc_us", "boot_id", "sequence", "time_source", "h3_cell_id",
                                "location_source"]).to_pylist()
        for row in columns:
            sequence, mono = kept[index]
            index += 1
            require(row["sequence"] == sequence, f"sequence {row['sequence']} of row {sequence}")
            require(row["boot_id"] == boot, f"boot_id {row['boot_id']} of row {sequence}")
            require(row["time_source"] == 3, f"time_source {row['time_source']} of row {sequence}")
            require((row["h3_cell_id"], row["location_source"]) == (0x8828308281FFFFF, 1), f"place of row {sequence}")
            anchor_mono, anchor_utc = anchors[0] if mono < anchors[1][0] else anchors[1]
            time = microseconds(table["event_time_utc_us"].cast("int64")[columns.index(row)].as_py())
            require(time == mono - anchor_mono + anchor_utc, f"UTC time {time} of row {sequence}")
            since_boot = time - clock["anchor_utc_us"] + clock["anchor_mono_us"]
            # Exact after the last correction. Before it, off by the 1.5 s.
            require(since_boot - mono == (0 if mono > anchors[1][0] else 1500000),
                    f"time since boot of row {sequence} is off by {since_boot - mono}")
        # The typed serial is the one of the main sensor only.
        wanted = [dict(sensor) for sensor in board.sensors]
        if board.serials:
            wanted[0]["serial"] = board.serials[number]
        require(footer["thing"]["deployment_id"] == ("first", "second")[number], f"{path.name} deployment")
        require(footer["sensors"] == wanted, f"{path.name} sensors {footer['sensors']}")
        health = {"heap_min_free_bytes": 41000, "psram_free_bytes": 5200000, "rows_dropped": 2,
                  "sample_deadlines_missed": 3, "storage_errors": 0, "queue_high_water": 8, **board.health}
        require(footer["health"] == health, f"{path.name} health {footer['health']}")
    require(index == len(kept) and tables[1].num_rows == 5, f"{index} rows stored, {len(kept)} taken")
    return f"{board.slug} {index} rows in 2 files"


def check_restore(output: str, run: str) -> str:
    """The 2 hour chart after a restart, from the files of the run. PM2.5 of a
    row is its time since boot in tens of seconds, so a point names its row."""
    corrected = int(re.findall(r"^ANCHOR mono_us=(\d+)", run, re.M)[1])
    times = [int(mono) for mono in re.findall(r"^ROW .*mono_us=(\d+)", run, re.M)]
    stalled = [int(mono) for mono in re.findall(r"^ROW .*mono_us=(\d+) worker=0", run, re.M)]
    # No sensor in the first two rows, and the last two of the stall were lost.
    stored = [mono for mono in times[2:] if mono not in stalled[8:]]
    # The clock went 1.5 s back once. The row before that lands in the slot of
    # the row after it, which replaces it. One correction costs one point.
    gone = max(mono for mono in stored if mono < corrected)
    expected = [str(mono // 10000000) for mono in stored if mono != gone]
    chart = re.search(r"^CHART(.*)$", output, re.M).group(1).split()
    require(chart == expected, f"chart {chart}\nnot  {expected}\n{output}")
    return f"chart restored with {len(chart)} of {len(stored)} points, one lost to one correction"


class Build:
    """Objects shared by all runs, and the ones a mutation replaces."""

    def __init__(self, directory: Path, sanitize: bool):
        self.directory = directory
        flags = [CXX_STD, "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "tools/logger_run_fakes"),
                 "-I", str(ROOT / "tools"), *sensor_codecs_library.include_flags(ROOT)]
        for include in INCLUDES:
            flags += ["-I", str(COMMON / include)]
        self.link = []
        if sanitize:
            self.link = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        for flag in h3_library.library_flags(ROOT, directory, sanitize):
            (self.link if flag.endswith((".o", ".a")) else flags).append(flag)
        self.flags = [*flags, *(flag for flag in self.link if flag.startswith("-f"))]

    def compile(self, source: Path, name: str, *includes: Path, warnings: bool = True) -> Path:
        out = self.directory / f"{name}.o"
        extra = [part for include in includes for part in ("-I", str(include))]
        run = subprocess.run(["clang++", *extra, *self.flags, *([] if warnings else ["-w"]),
                              "-c", str(source), "-o", str(out)], capture_output=True, text=True)
        if run.returncode:
            raise SystemExit(f"{source} does not compile\n{run.stderr}")
        return out

    def program(self, name: str, objects: list[Path]) -> Path:
        out = self.directory / name
        run = subprocess.run(["clang++", *map(str, objects), *self.link, "-lpthread", "-o", str(out)],
                             capture_output=True, text=True)
        if run.returncode:
            raise SystemExit(f"{name} does not link\n{run.stderr}")
        return out


def execute(program: Path, *arguments: str) -> str:
    run = subprocess.run([str(program), *arguments], capture_output=True, text=True, timeout=120)
    require(run.returncode == 0, f"{program.name} {arguments[0]} exit {run.returncode}\n{run.stdout}{run.stderr}")
    return run.stdout


# Each entry breaks one line. The first list needs one board, the CoreS3, since
# its columns do not have the ids 1 to n in table order. The others go through
# all boards that have the line.
LOGGER_MUTATIONS = (
    ("sequence is not written",
     ("row.integer(columns.sequence, static_cast<std::int32_t>(sample_sequence++));", "++sample_sequence;")),
    ("sequence skips no missed deadline", ("    sample_sequence += step.skipped;\n", "")),
    ("boot_id is not written", ("  row.counter(columns.boot_id, boot_id.column());\n", "")),
    ("time_source is not written",
     ("  row.integer(columns.time_source, generation ? source : kClockNone);\n", "")),
    ("the time since boot is not set", ("  row.clock.mono_us = now;\n", "")),
    ("a held row stays undated", ("    if (row.clock.epoch == 0)\n", "    if (false)\n")),
    ("the clock of the footer is never taken", ("  target.clock = writer_state->rows[count - 1].clock;\n", "")),
    ("the clock of the footer is the one of the first row",
     ("target.clock = writer_state->rows[count - 1].clock;", "target.clock = writer_state->rows[0].clock;")),
    ("field ids go by position", ("                                      field.field_id};",
                                  "                                      static_cast<std::int32_t>(i) + 1};")),
    ("a column that is not found is ignored", ("  if (!resolved) {\n", "  if (false) {\n"),
     ("columns = *resolved;", "columns = resolved.value_or(RuntimeColumns{});")),
    ("one id for two columns is accepted", ("if (!field_ids_valid(table)) {", "if (false) {")),
    ("rows_dropped is the error counter", (".rows_dropped = dropped.load(),", ".rows_dropped = errors.load(),")),
    ("missed deadlines are not counted", ("    missed_deadlines += step.skipped;\n", "")),
    ("the sensors are not in the footer", ("       .sensors = sensors.list.entries(),\n", "       .sensors = {},\n")),
    ("the sensor report is not kept", ("  reported_sensors.list = list;\n", "")),
    ("the self test never sees the sensor", ("    sensor_check = selftest::Check::Pass;\n  // The GNSS cell",
                                             "    sensor_check = selftest::Check::Pending;\n  // The GNSS cell")),
)
SELF_TEST = (
    ("the self test names another column", (".self_test_field = kSelfTestField,", '.self_test_field = "pm2_5",')),
    ("the self test names no column", (".self_test_field = kSelfTestField,", ".self_test_field = nullptr,")),
)
REPORT = ("no sensor is reported", ("oslogger::report_sensor(sensor);", "static_cast<void>(sensor);"))
BOARD_MUTATIONS = {
    "cores3": (*SELF_TEST, ("no sensor is reported", ("  report_battery(now);\n  report_sensor();\n",
                                                      "  report_battery(now);\n")),
               ("the frame counters are swapped", (".checksum = latest.checksum_errors,",
                                                   ".checksum = latest.length_errors,"))),
    "waveshare": (*SELF_TEST, REPORT, ("the reports are not called", ("  report_sensors();\n}", "}")),
                  ("the frame counters are swapped", (".checksum = latest.checksum_errors,",
                                                      ".checksum = latest.length_errors,"))),
    "crowpanel": (*SELF_TEST, REPORT),
    "epaper397": (*SELF_TEST, REPORT),
}
RESTORE = "firmware/esp-idf-crowpanel-epaper/logger/restore_order.h"
RESTORE_MUTATIONS = (
    ("the sign of the anchor is wrong", ("event_utc_us - clock.anchor_utc_us + clock.anchor_mono_us",
                                         "event_utc_us - clock.anchor_utc_us - clock.anchor_mono_us")),
    ("the anchor has another key", ('"\\"anchor_mono_us\\":"', '"\\"anchor_monotonic_us\\":"')),
    ("the clock has another key", ('"\\"clock\\":{\\"anchor_utc_us\\":"', '"\\"time\\":{\\"anchor_utc_us\\":"')),
)


def broken(source: str, name: str, changes: tuple[tuple[str, str], ...]) -> str:
    text = (ROOT / source).read_text()
    for old, new in changes:
        if text.count(old) != 1:
            raise SystemExit(f"mutation '{name}', its text is not in {source} once")
        text = text.replace(old, new)
    return text


class Test:
    def __init__(self, build: Build, pool: ThreadPoolExecutor):
        self.build = build
        shared = [pool.submit(build.compile, COMMON / source, Path(source).stem) for source in SOURCES]
        shared += [pool.submit(build.compile, Path(source), Path(source).stem)
                   for source in sensor_codecs_library.sources(ROOT)]
        shared.append(pool.submit(build.compile, ROOT / "tools/logger_run_radio.cpp", "radio"))
        self.logger = pool.submit(build.compile, ROOT / "tools/test_logger_run.cpp", "logger")
        self.units = {board.name: pool.submit(build.compile, ROOT / board.unit, board.name, *board.includes)
                      for board in BOARDS}
        self.history = pool.submit(build.compile, ROOT / RESTORE_SOURCE, "history_restore",
                                   ROOT / Path(RESTORE_SOURCE).parent)
        self.shared = [future.result() for future in shared]

    def check(self, board: Board, name: str, **replaced: Path) -> str:
        """One program with every check of the board."""
        objects = [*self.shared, replaced.get("logger") or self.logger.result(),
                   replaced.get("unit") or self.units[board.name].result()]
        if board.name == "crowpanel":
            objects.append(replaced.get("history") or self.history.result())
        program = self.build.program(name, objects)
        archive = self.build.directory / f"{name}-files"
        archive.mkdir()
        execute(program, "refuse")
        output = execute(program, "run", str(archive))
        line = check_run(board, output, archive)
        if board.name == "crowpanel":
            thing = next(archive.glob("thing=*")).name.removeprefix("thing=")
            line += ", " + check_restore(execute(program, "restore", str(archive), thing), output)
        return line

    def mutate(self, board: Board, number: int, source: str, name: str, changes: tuple[tuple[str, str], ...],
               unit: str, replaces: str) -> str:
        """Compiles `unit` from a tree with one file broken. A check must fail."""
        label = f"{board.name}-{replaces}-{number}"
        tree = self.build.directory / label
        for path in (unit, source):
            (tree / path).parent.mkdir(parents=True, exist_ok=True)
        # The unit finds the broken file next to it, all others through -I.
        shutil.copy(ROOT / unit, tree / unit)
        (tree / source).write_text(broken(source, name, changes))
        # A line that is gone may leave a function without a call.
        made = self.build.compile(tree / unit, label, *board.includes, warnings=False)
        try:
            self.check(board, f"{label}-run", **{replaces: made})
        except AssertionError as error:
            return f"{board.name}, {name}, caught by {str(error).splitlines()[0][:110]}"
        raise SystemExit(f"{board.name} mutant survived, {name}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--verbose", action="store_true", help="say which check caught each mutant")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="logger-run-") as temporary, \
            ThreadPoolExecutor() as compilers, ThreadPoolExecutor() as pool:
        test = Test(Build(Path(temporary), args.sanitize), compilers)
        for line in pool.map(lambda board: test.check(board, f"{board.name}-run"), BOARDS):
            print(f"PASS {line}", flush=True)
        jobs = [(BOARDS[0], number, LOGGER, name, changes, "tools/test_logger_run.cpp", "logger")
                for number, (name, *changes) in enumerate(LOGGER_MUTATIONS)]
        for board in BOARDS:
            jobs += [(board, number, board.source, name, changes, board.unit, "unit")
                     for number, (name, *changes) in enumerate(BOARD_MUTATIONS[board.name])]
        crowpanel = next(board for board in BOARDS if board.name == "crowpanel")
        jobs += [(crowpanel, number, RESTORE, name, changes, RESTORE_SOURCE, "history")
                 for number, (name, *changes) in enumerate(RESTORE_MUTATIONS)]
        caught = list(pool.map(lambda job: test.mutate(*job), jobs))
    if args.verbose:
        print("\n".join(caught))
    print(f"PASS each of {len(caught)} broken lines fails a check")


if __name__ == "__main__":
    main()
