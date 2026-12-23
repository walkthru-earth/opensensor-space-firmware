"""A synthetic board with more columns than any real one, for host tests.

It is the Waveshare V2 app with its SEN63C and SPS30 columns copied under new
names and procedures until the table has the wanted size, by default the most
columns the writer accepts. Nothing here is a real sensor or a real board, so
the copies get their field ids here and not from the shared column list.
"""
from __future__ import annotations

import copy
import json
from pathlib import Path
import re
import shutil

import boards as registry

ROOT = Path(__file__).resolve().parent.parent
# Far above the ids of registry/columns.json and below 1000, where the ids of
# boards end, so a copy never meets a real column.
FIRST_COPY_ID = 901
COLUMNS = int(re.search(r"\bkColumnCeiling = (\d+);",
                        (ROOT / "firmware/common/src/parquet_writer.h").read_text()).group(1))
SETS = ("sen63c", "sps30")


def published_template(board: registry.Board) -> dict:
    """The published template of the board's current field table."""
    digest = re.search(r'"([0-9a-f]{64})"', (ROOT / board.app / "telemetry_dictionary_digest.h").read_text())
    return json.loads((ROOT / "docs/shared/templates" / board.slug / f"{digest.group(1)}.json").read_text())


def rename(text: str, names: dict[str, str]) -> str:
    return re.sub(r"\b[a-z][a-z0-9_]*\b", lambda m: names.get(m.group(0), m.group(0)), text)


def write(app: Path, columns: int = COLUMNS) -> dict:
    """Writes the board app into `app`, which must not exist. Returns its template."""
    source = registry.find("waveshare")
    shutil.copytree(ROOT / source.app, app)
    fields = (app / "telemetry_fields.inc").read_text()
    semantics = (app / "telemetry_semantics.inc").read_text()
    classes = (app / "telemetry_classes.inc").read_text()
    template = published_template(source)
    table = template["item_assets"]["data"]["table:columns"]
    rows = [(m.group(1), m.group(2), m.group(0)) for m in
            re.finditer(r"^FIELD\((\w+), \w+, (\w+), .*\)$", fields, re.M)]
    originals = {column["name"]: column for column in table}
    real = len(rows)
    copied = [row for row in rows if row[1] in SETS]
    masks, ids, added = [], {}, 0
    while real + added < columns:
        suffix = f"_c{added // len(copied) + 1}"
        batch = copied[:columns - real - added]
        names = {name: name + suffix for name, _, _ in copied} | {s: s + suffix for s in SETS} | \
                {gate: gate + suffix for gate in ("sen6x_present", "sen6x_valid", "sps30_present", "sps30_valid")}
        for name, _, line in batch:
            # No LIVE key, the 480 byte object has no room for them.
            fields += rename(re.sub(r', "[^"]*", (\d+)\)$', r', "", \1)', line), names) + "\n"
            found = re.search(rf"^SEM\({name},[^\n]*(?:\n[ ]+[^\n]*)*", semantics, re.M)
            semantics += rename(found.group(0), names) + "\n"
            rows_of = re.findall(rf"^CLASS\({name},.*(?:\n[ ]+.*)*", classes, re.M)
            for row in rows_of:
                classes += row.replace(f"CLASS({name},", f"CLASS({names[name]},", 1) + "\n"
            column = copy.deepcopy(originals[name])
            if "classification:bitfields" in column:
                masks.append(names[name])
            column.update(name=names[name], title=column["title"] + f" copy {suffix[2:]}")
            column["opensensor:procedure"] = names[column["opensensor:procedure"]]
            ids[names[name]] = column["opensensor:field_id"] = FIRST_COPY_ID + len(ids)
            gate = column.get("opensensor:valid_when", {})
            if gate.get("column") in names:
                gate["column"] = names[gate["column"]]
            table.append(column)
        template["instruments"] += sorted({names[row[1]] for row in batch})
        added += len(batch)
    (app / "telemetry_fields.inc").write_text(fields)
    (app / "telemetry_semantics.inc").write_text(semantics)
    (app / "telemetry_classes.inc").write_text(classes)
    contract = (app / "telemetry_contract.h").read_text()
    lookup = "opensensor::columns::field_id(#name)"
    # A header of its own, so the compactor fixture reads the same ids.
    (app / "wide_ids.h").write_text(
        "#pragma once\n#include <column_ids.h>\n"
        "// The id of a copied column, else the one of the shared column list.\n"
        "consteval std::int32_t wide_id(std::string_view name) {\n"
        + "".join(f'  if (name == "{name}")\n    return {field_id};\n' for name, field_id in ids.items())
        + "  return opensensor::columns::field_id(name);\n}\n")
    if contract.count(lookup) != 1:
        raise SystemExit("wide_board: the Waveshare contract looks up its field ids in another way")
    contract = contract.replace(lookup, "wide_id(#name)").replace(
        "#pragma once\n", '#pragma once\n#include "wide_ids.h"\n', 1)
    for old, new in ((f"field_count == {real},", f"field_count == {columns},"),
                     ('"sps30_flags"};', '"sps30_flags"' + "".join(f', "{m}"' for m in masks) + "};")):
        if contract.count(old) != 1:
            raise SystemExit(f"wide_board: {old} is not in the Waveshare contract once")
        contract = contract.replace(old, new)
    (app / "telemetry_contract.h").write_text(contract)
    return template
