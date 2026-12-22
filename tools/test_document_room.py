"""Room left in the documents of every board, so a maker sees it on the host.

The board writes four documents whose size grows with its sensors, the
Collection, its README.md and AGENTS.md, the File Item and the `opensensor`
footer. Over the limit the device refuses the document. This test builds the
largest one of each kind with the firmware code of each registered board, the
column limit of that board and the longest texts an owner can set, and fails
when one is within 10 percent of its limit.

It writes the largest Parquet footer of a column limit and reads it into the
buffer the CrowPanel history restore has. It checks the limits the host tools
copy from the firmware.

It also takes a synthetic board with 128 columns, the most the writer accepts,
through every document, and requires the build to refuse 129.

Host builds only. Run with `pixi run document-room-test`.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

import boards as registry
import compact_archive
from h3_library import compile_library
from host_cxx import CXX_STD
import parquet_device
import test_stac_collection as collection
import test_stac_item as item
import test_stac_markdown as markdown
import wide_board

ROOT = Path(__file__).resolve().parent.parent
# Where a maker raises each limit.
WHERE = {
    "Collection": "collection_limit() in firmware/common/stac/src/os_stac_collection.h",
    "README.md": "kMaxMarkdownBytes in firmware/common/stac/src/os_stac_markdown.h",
    "AGENTS.md": "kMaxMarkdownBytes in firmware/common/stac/src/os_stac_markdown.h",
    "Item": "kMaxItemBytes in firmware/common/stac/src/os_stac_item.h",
    "footer": "kMaxMetadataValue in firmware/common/src/parquet_writer.h",
}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"document-room-test: {message}")


def documents(name: str, template: str, room: dict, directory: Path, builder: Path,
              renderer: Path) -> tuple[dict[str, tuple[int, int]], dict]:
    """The size and the limit of each document."""
    sizes = {"footer": (room["footer"], room["footer_limit"]), "Item": (room["item"], room["item_limit"])}
    largest: dict = {}
    # A quote doubles in JSON, a star in Markdown.
    for fill in ('"', "*"):
        text = collection.run(builder, directory, collection.input_text(collection.largest_case(fill), template))
        require(text.startswith("{"), f"{name}: the Collection does not build, {text[:200]}")
        document = json.loads(text)
        columns = document["item_assets"]["data"]["table:columns"]
        require(len(columns) == room["columns"], f"{name}: the Collection has {len(columns)} columns")
        found = {"Collection": (len(text.encode()), room["collection_limit"])}
        for file, kind in (("README.md", "readme"), ("AGENTS.md", "agents")):
            output = markdown.run(renderer, directory, kind, text)
            require(output.startswith(b"#"), f"{name}: {file} does not render, {output[:200]!r}")
            found[file] = (len(output), room["markdown_limit"])
        for file, size in found.items():
            sizes[file] = max(sizes.get(file, size), size)
        largest = document
    return sizes, largest


def too_full(sizes: dict[str, tuple[int, int]]) -> list[str]:
    """The documents within 10 percent of their limit."""
    return [f"{file} takes {used} of {limit} bytes, {limit - used} left, which is under 10 percent. "
            f"Raise {WHERE[file]}, see Room for more sensors in docs/shared/board-porting.md"
            for file, (used, limit) in sizes.items() if used * 10 > limit * 9]


def column_limit(app: Path, directory: Path) -> int:
    """What firmware/cmake/os_column_limit.cmake computes, from CMake itself."""
    script = directory / f"{app.parent.name}-{app.name}-limit.cmake"
    script.write_text(f'include("{ROOT}/firmware/cmake/os_column_limit.cmake")\n'
                      f'os_column_limit("{app}/telemetry_fields.inc" limit)\nmessage("limit=${{limit}}")\n')
    result = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
    require(result.returncode == 0, " ".join(result.stderr.split()))
    return int(result.stderr.strip().removeprefix("limit="))


def refuses_129(directory: Path) -> None:
    app = directory / "too-wide"
    wide_board.write(app, wide_board.COLUMNS + 1)
    try:
        column_limit(app, directory)
    except SystemExit as error:
        require("has 129 columns, the writer accepts 128" in str(error), f"CMake says {error}")
    else:
        require(False, "CMake accepts 129 columns")
    try:
        item.build("waveshare", directory, [], False, name="too-wide", app=app,
                   extra=["-DOS_MAX_COLUMNS=128", "-fsyntax-only"], capture=True)
    except subprocess.CalledProcessError as error:
        require("More columns than OS_MAX_COLUMNS" in error.stderr, f"the compiler says {error.stderr[:2000]}")
    else:
        require(False, "the board contract compiles with 129 columns")
    print("PASS 129 columns are refused by CMake and by the board contract")


def host_copies(item_limit: int) -> None:
    """The host tools that keep their own copy of a firmware limit."""
    sync = re.search(r"\bkMaxSidecarBytes = (\d+);", (ROOT / "firmware/common/src/sync_codec.h").read_text())
    for name, copy, firmware in (
            ("kMaxSidecarBytes in firmware/common/src/sync_codec.h", int(sync.group(1)), item_limit),
            ("DEVICE_MAX_FIELD_ID in tools/compact_archive.py", compact_archive.DEVICE_MAX_FIELD_ID,
             wide_board.COLUMNS),
            ("MAX_SIDECAR_BYTES in tools/parquet_device.py", parquet_device.MAX_SIDECAR_BYTES, item_limit)):
        require(copy == firmware, f"{name} is {copy}, the firmware has {firmware}")


def footer_capacity(directory: Path, columns: int) -> str:
    """Writes the largest Parquet footer of a column limit and reads it into
    the buffer the CrowPanel history restore has at that limit."""
    executable = directory / f"footer-{columns}"
    source = ROOT / "firmware/common/src"
    subprocess.run(["clang++", CXX_STD, "-O1", "-Wall", "-Wextra", "-Werror", f"-DOS_MAX_COLUMNS={columns}",
                    "-I", str(ROOT / "firmware/common/vendor/lz4"), str(ROOT / "tools/test_footer_capacity.cpp"),
                    str(source / "parquet_writer.cpp"), str(source / "parquet_reader.cpp"),
                    str(source / "lz4_codec.cpp"), "-o", str(executable)], check=True)
    result = subprocess.run([str(executable)], capture_output=True, text=True)
    require(result.returncode == 0, f"{columns} columns, the largest Parquet footer does not come back, "
                                    f"{result.stderr.strip()}. See footer_capacity() in parquet_reader.h")
    return result.stdout.strip()


def board_template(app: Path, directory: Path, name: str) -> str:
    missing = [file for file in ("telemetry_template.h", "telemetry_descriptor_digest.h")
               if not (app / file).exists()]
    require(not missing, f"{name} has no {' and no '.join(missing)} yet. Write the template first with the board "
                         "contract test and --write-template, step 4 of Contract and publish in "
                         "docs/shared/board-porting.md")
    return collection.image_template(app, directory, name)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    require(too_full({"footer": (901, 1000)}) != [] and too_full({"footer": (900, 1000)}) == [],
            "the 10 percent rule is wrong")
    with tempfile.TemporaryDirectory(prefix="os-document-room-") as temporary:
        directory = Path(temporary)
        wide = directory / "wide"
        # The template bytes of each image. The Arabic escapes in them make the
        # Collection up to 10 KB larger than the reference cases.
        apps = {board.alias: (ROOT / board.app, board_template(ROOT / board.app, directory, board.alias))
                for board in registry.boards()}
        apps["128 columns"] = (wide, json.dumps(wide_board.write(wide), separators=(",", ":")))
        h3_objects, _ = compile_library(ROOT, directory, args.sanitize)

        def build(name: str) -> Path:
            app, _ = apps[name]
            return item.build("waveshare", directory, h3_objects, args.sanitize, name=f"room-{app.parent.name}",
                              app=app, extra=[f"-DOS_MAX_COLUMNS={column_limit(app, directory)}"])

        with ThreadPoolExecutor(max_workers=min(4, os.cpu_count() or 1)) as pool:
            builder = pool.submit(collection.build, directory, h3_objects, args.sanitize)
            renderer = pool.submit(markdown.build, directory, args.sanitize)
            executables = dict(zip(apps, pool.map(build, apps), strict=True))
            refused = pool.submit(refuses_129, directory)
            refused.result()
            for line in pool.map(lambda columns: footer_capacity(directory, columns), (40, 88, wide_board.COLUMNS)):
                print(line)
        problems = []
        validators = item.schema_validators()
        for name, (_, template) in apps.items():
            result = subprocess.run([str(executables[name]), "room"], capture_output=True, text=True)
            if result.returncode != 0:
                problems.append(f"{name}: the largest Item or footer does not build, {result.stderr.strip()}")
                continue
            room = json.loads(result.stdout)
            sizes, document = documents(name, template, room, directory, builder.result(), renderer.result())
            errors = item.schema_problems(validators, document, name)
            require(not errors, f"{name}: the Collection is not valid, {errors[:3]}")
            print(f"{name}: {room['columns']} columns, {room['max_columns']} allowed on this board, "
                  f"{wide_board.COLUMNS} on any")
            for file, (used, limit) in sizes.items():
                print(f"  {file:<11}{used:>8} of {limit:>7} bytes, {100 * used / limit:4.1f} percent")
            host_copies(room["item_limit"])
            if name in {board.alias for board in registry.boards()}:
                problems += [f"{name}: {problem}" for problem in too_full(sizes)]
            else:
                require(room["columns"] == wide_board.COLUMNS, f"{name} has {room['columns']} columns")
                problems += [f"{name}: {file} takes {used} of {limit} bytes. Raise {WHERE[file]}"
                             for file, (used, limit) in sizes.items() if used > limit]
        require(not problems, "\n" + "\n".join(problems))
    print("document-room-test: passed")


if __name__ == "__main__":
    main()
