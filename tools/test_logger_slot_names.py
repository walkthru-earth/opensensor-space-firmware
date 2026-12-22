"""Check the slot name rule and the record of used names (decision record 0007).

The C++ test runs os_logger_slot_names.h itself, with cuts, failed saves, card
swaps and clock jumps. MUTATIONS then breaks each rule and requires the test to
fail, so every rule is load bearing.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from host_cxx import CXX_STD

HEADER = "os_logger_slot_names.h"
MUTATIONS = (
    ("no record, a used slot looks free", "    if (!used(slot))\n      return 1;", "    if (true)\n      return 1;"),
    ("the number of a slot is not counted", "    if (number > 1)\n      add_count(slot, number);\n", ""),
    ("the floor is ignored", "if (floor_ && slot <= *floor_)", "if (false)"),
    ("a dropped number leaves no floor", "    floor_ = std::max(floor_.value_or(0), drop->slot);\n", ""),
    ("the largest number is dropped", "a.number < b.number :", "a.number > b.number :"),
    ("99 is not the last number", "count.number >= data_name::kMaxNumber", "count.number > data_name::kMaxNumber"),
    ("the last two runs are joined", "      if (gap(i) < gap(nearest))\n", "      if (true)\n"),
    ("a join drops the second run", "    runs_[i].last = runs_[i + 1].last;\n", ""),
    ("a missing record is a new Thing", "    damaged_ = true;\n    return Found::Damaged;", "    return Found::Damaged;"),
    ("a new Thing saves nothing", "      (void)save(store, record_);\n", ""),
    ("a restored record forgets the past", "record_ = Record::used_up_to(top);", "record_ = Record{};"),
    ("a restored record has no floor", "    out.floor_ = top;\n", ""),
    ("the record of another Thing is taken",
     "        !std::ranges::equal(thing, blob.subspan(4, kThingBytes)))", "        false)"),
    ("a wrong CRC is taken", "opensensor::crc::crc32({blob.data(), kCrcAt}) ||", "get_u32(blob.data() + kCrcAt) ||"),
    ("a failed save still gives the name", "    if (!save(store, next_))\n      return false;\n",
     "    (void)save(store, next_);\n"),
    ("a failed save changes the RAM record", "    next_ = record_;\n    next_.add(slot, number);\n",
     "    record_.add(slot, number);\n    next_ = record_;\n"),
    ("the save is skipped", "    save_failed = !take(store, slot, *number);\n", ""),
    ("the card is not asked", "      case NameState::Taken:\n        break;", "      case NameState::Taken:\n        return static_cast<std::uint8_t>(number);"),
    ("a card that cannot answer proves the name", "      case NameState::Unknown:\n        return std::nullopt;",
     "      case NameState::Unknown:\n        return static_cast<std::uint8_t>(number);"),
    ("a finished file of that name is overwritten", "if (!number || exists())", "if (!number)"),
    ("a suspect does not hold its name", '".parquet", ".partial", ".json", ".json.partial"',
     '".parquet", ".parquet", ".json", ".json.partial"'),
    ("a folder that cannot be read is empty", "        error_ = errno ? errno : EIO;\n      return;", "        return;\n      return;"),
    ("an empty newest folder ends the search", "      if (error_ != 0 || found)\n", "      if (true)\n"),
)


def compile_test(root: Path, headers: Path, executable: Path, *flags: str) -> None:
    common = root / "firmware/common"
    subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-O1", *flags,
                    "-I", str(headers), "-I", str(common / "src"), "-I", str(common / "logger/src"),
                    str(common / "logger/tests/test_slot_names.cpp"), "-o", str(executable)], check=True)


def prove(root: Path, directory: Path, index: int, name: str, old: str, new: str) -> None:
    mutant = directory / f"mutant-{index}"
    (mutant / "files").mkdir(parents=True)
    text = (root / "firmware/common/logger/src" / HEADER).read_text(encoding="utf-8")
    if text.count(old) != 1:
        raise SystemExit(f"mutation '{name}' text is not in {HEADER} once")
    (mutant / HEADER).write_text(text.replace(old, new), encoding="utf-8")
    executable = mutant / "slot-names-test"
    compile_test(root, mutant, executable, "-Wno-unused", "-Wno-unused-parameter")
    done = subprocess.run([str(executable), str(mutant / "files")], capture_output=True, text=True, check=False)
    if done.returncode == 0:
        raise SystemExit(f"mutation '{name}' was not caught")
    lines = done.stderr.strip().splitlines()
    print(f"slot name mutation caught: {name} ({lines[-1][-90:] if lines else 'abort'})")
    shutil.rmtree(mutant)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    flags = ("-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all")
    with tempfile.TemporaryDirectory(prefix="os-slot-names-") as temporary:
        directory = Path(temporary)
        executable = directory / "slot-names-test"
        compile_test(root, directory, executable, *(flags if args.sanitize else ()))
        (directory / "files").mkdir()
        subprocess.run([str(executable), str(directory / "files")], check=True)
        with ThreadPoolExecutor(max_workers=max(1, (os.cpu_count() or 2) // 2)) as pool:
            for future in [pool.submit(prove, root, directory, index, *mutation)
                           for index, mutation in enumerate(MUTATIONS)]:
                future.result()
    print(f"slot names, record, cuts, card swaps and clock jumps passed, {len(MUTATIONS)} mutations caught")


if __name__ == "__main__":
    main()
