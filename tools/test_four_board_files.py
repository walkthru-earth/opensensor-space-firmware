"""Read one file of every board together, the way a user reads an archive.

Run with ``pixi run four-board-files-test``. Each board contract test writes
the file with the writer and the field table of its board. DuckDB and PyArrow
then read the four as one table (decision record 0008). A column has one type,
one field id and one meaning on every board, so a glob needs no cast and a
plain name such as `pm25_ug_m3` holds the main sensor of each board.
"""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import sys
import tempfile

import duckdb
import pyarrow as pa
import pyarrow.dataset as ds
import pyarrow.parquet as pq

import contract_columns

TOOLS = Path(__file__).resolve().parent
BOARDS = {"m5stack-cores3": "telemetry", "waveshare-esp32-s3-sim7670g": "waveshare",
          "elecrow-crowpanel-epaper-42": "crowpanel", "waveshare-esp32-s3-epaper-397": "epaper397"}


def require(condition: bool, description: str) -> None:
    if not condition:
        raise AssertionError(description)


def write(board: str, directory: Path) -> Path:
    path = directory / f"{board}.parquet"
    run = subprocess.run([sys.executable, str(TOOLS / f"test_{BOARDS[board]}_contract.py"), "--file-out", str(path)],
                         capture_output=True, text=True)
    require(run.returncode == 0, f"{board} contract test failed\n{run.stdout}{run.stderr}")
    return path


def field_ids(path: Path) -> dict[str, tuple[int, str]]:
    schema = pq.read_schema(path)
    return {field.name: (int(field.metadata[b"PARQUET:field_id"]), str(field.type)) for field in schema}


def check(paths: dict[str, Path]) -> None:
    listed = json.loads(contract_columns.REGISTRY.read_text())
    seen: dict[str, tuple[int, str]] = {}
    for board, path in paths.items():
        columns = field_ids(path)
        require(sorted(columns) == sorted(listed["boards"][board]), f"{board} columns")
        for name, value in columns.items():
            require(seen.setdefault(name, value) == value, f"{name} is {value} on {board}, {seen[name]} before")
    require(len({number for number, _ in seen.values()}) == len(seen), "one id, one name")

    files = [str(path) for path in paths.values()]
    glob = str(next(iter(paths.values())).parent / "*.parquet")
    with duckdb.connect() as connection:
        # Files of one glob whose types differ are cast or refused by
        # union_by_name, so the types of each file are compared too.
        kinds = connection.execute(
            "SELECT name, count(DISTINCT (type, converted_type, logical_type, field_id)) FROM parquet_schema(?) "
            "WHERE num_children IS NULL GROUP BY name", [glob]).fetchall()
        require(len(kinds) == len(seen) and all(count == 1 for _, count in kinds),
                f"more than one type for {[name for name, count in kinds if count != 1]}")
        relation = "read_parquet($glob, union_by_name=true, filename=true, hive_partitioning=false)"
        rows = connection.execute(
            f"SELECT count(*), count(DISTINCT boot_id), count(pm25_ug_m3), count(ambient_temperature_c), "
            f"count(DISTINCT (filename, boot_id, sequence)) "
            f"FROM {relation}", {"glob": glob}).fetchone()
        names = {row[0] for row in connection.execute(f"DESCRIBE SELECT * EXCLUDE filename FROM {relation}",
                                                      {"glob": glob}).fetchall()}
        shared = [name for name in seen if all(name in listed["boards"][board] for board in paths)]
        empty = connection.execute(
            "SELECT * FROM (SELECT " + ", ".join(f'min(filled."{name}") AS "{name}"' for name in shared) +
            " FROM (SELECT " + ", ".join(f'count("{name}") AS "{name}"' for name in shared) +
            f" FROM {relation} GROUP BY filename) filled)", {"glob": glob}).fetchone()
    require(names == set(seen), "the glob has every column of every board")
    require(rows[0] == rows[4] == 90 * len(paths), f"rows {rows}")
    without = [name for name, count in zip(shared, empty) if count == 0]
    require("pm25_ug_m3" in shared and not without, f"no value on one board in {without}")


    schema = pa.unify_schemas([pq.read_schema(path).remove_metadata() for path in paths.values()])
    table = ds.dataset(files, schema=schema).to_table()
    require(table.num_rows == rows[0] and table["pm25_ug_m3"].length() - table["pm25_ug_m3"].null_count == rows[2],
            "PyArrow reads the same rows")
    print(f"PASS {len(paths)} boards, {len(seen)} names, one type and one field id per name, both readers")


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="four-boards-") as temporary:
        directory = Path(temporary)
        with ThreadPoolExecutor() as pool:
            paths = dict(zip(BOARDS, pool.map(lambda board: write(board, directory), BOARDS)))
        check(paths)
        sizes = ", ".join(f"{board} {path.stat().st_size}" for board, path in paths.items())
        print(f"bytes of 90 rows, {sizes}")


if __name__ == "__main__":
    main()
