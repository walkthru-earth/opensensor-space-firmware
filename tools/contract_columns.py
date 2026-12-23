"""The compiled columns of a board against registry/columns.json of
stac-opensensor, pinned in tools/stac_opensensor (decision 0008).

pixi run plugin-contract holds the manifests and the .inc files to the list.
This holds what the firmware compiled, so a wrong id cannot come in through
the C++ table either.
"""

from __future__ import annotations

import copy
import json
from pathlib import Path

REGISTRY = Path(__file__).resolve().parent / "stac_opensensor/registry/columns.json"
PHYSICAL = {1: "int32", 2: "int64", 4: "float", 6: "bytes"}
LOGICAL = {"uint8_code": "uint8", "wkb_point_crs84": "geometry"}


def problems(board: str, fields: list[dict]) -> list[str]:
    """Every way the compiled fields differ from the shared list. The order is
    free, a reader finds a column by its name or its field id."""
    registry = json.loads(REGISTRY.read_text())
    names, listed = registry["boards"][board], registry["columns"]
    found = []
    have = [field["name"] for field in fields]
    if sorted(have) != sorted(names):
        found.append(f"columns differ from the list of {board}: only here {sorted(set(have) - set(names))}, "
                     f"missing {sorted(set(names) - set(have))}")
    ids: dict[int, str] = {}
    for field in fields:
        name, value = field["name"], field["field_id"]
        if value in ids:
            found.append(f"field_id {value} is used by {ids[value]} and {name}")
        ids[value] = name
        want = listed.get(name)
        if want is None:
            found.append(f"{name} is not in the shared list")
            continue
        if value != want["field_id"]:
            found.append(f"field_id of {name} is {value}, the shared list has {want['field_id']}")
        kind = LOGICAL.get(field["unit"], PHYSICAL[field["type"]])
        if kind != want["type"]:
            found.append(f"type of {name} is {kind}, the shared list has {want['type']}")
    return found


def check(board: str, fields: list[dict]) -> None:
    """Fail on a difference, and prove that each kind of difference fails."""
    found = problems(board, fields)
    if found:
        raise AssertionError("; ".join(found))

    def wrong_id(rows: list[dict]) -> None:
        rows[4]["field_id"] += 500

    def repeated_id(rows: list[dict]) -> None:
        rows[4]["field_id"] = rows[3]["field_id"]

    def no_id(rows: list[dict]) -> None:
        rows[4]["field_id"] = 0

    def renamed(rows: list[dict]) -> None:
        rows[4]["name"] += "_x"

    def other_type(rows: list[dict]) -> None:
        rows[4]["type"] = 4 if rows[4]["type"] != 4 else 1
        rows[4]["unit"] = "1"

    def missing(rows: list[dict]) -> None:
        del rows[4]

    for change in (wrong_id, repeated_id, no_id, renamed, other_type, missing):
        rows = copy.deepcopy(fields)
        change(rows)
        if not problems(board, rows):
            raise AssertionError(f"the column check misses {change.__name__}")
    print(f"PASS {len(fields)} compiled columns have the names, types and field ids of the shared list", flush=True)
