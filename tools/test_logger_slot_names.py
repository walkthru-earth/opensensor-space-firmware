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
    ("no record, a used slot looks free", "    if (!used(slot))\n      return 0;", "    if (true)\n      return 0;"),
    ("the number of a slot is not counted", "    if (taken > 1)\n      add_count(slot, taken);\n", ""),
    ("the floor is ignored", "if (floor_number_ == 0 || slot > floor_)", "if (true)"),
    ("a dropped number leaves no floor", "    floor_ = std::max(floor_, drop->slot);\n", ""),
    ("the dropped number is forgotten", "std::max(floor_number_, drop->number)", "std::uint8_t{1}"),
    ("the largest number is dropped", "a.number < b.number :", "a.number > b.number :"),
    ("99 is not the last number", "first_free(*known + 1U, data_name::kMaxNumber, state, proven)",
     "first_free(*known + 1U, 100, state, proven)"),
    ("the last two runs are joined", "      if (gap(i) < gap(nearest))\n", "      if (true)\n"),
    ("a join drops the second run", "    runs_[i].last = runs_[i + 1].last;\n", ""),
    ("a missing record is a new Thing", "    damaged_ = true;\n    return Found::Damaged;", "    return Found::Damaged;"),
    ("a new Thing saves nothing", "      (void)save(store, record_);\n", ""),
    ("a restored record forgets the past", "next_ = Record::used_up_to(top);", "next_ = Record{};"),
    ("a restored record knows its numbers", "    out.floor_number_ = kUnknown;\n", ""),
    ("the record of another Thing is taken", "crc32_finish(crc32_update(crc32_update(kCrc32Init, body), thing))",
     "crc32_finish(crc32_update(kCrc32Init, body)) + 0U * thing[0]"),
    ("a wrong CRC is taken", "        get_u32(blob.data() + kCrcAt) != seal(thing, blob.first<kCrcAt>()))", "        false)"),
    ("a slot loses its high byte", " |\n           static_cast<Slot>(blob[at + 2]) << 16;", ";"),
    ("a failed save keeps the number", "    if (!choice.random) {\n", "    if (false) {\n"),
    ("a failed save is not remembered", "      choice = *other;\n    }\n    record_.add(slot, choice.number);\n",
     "      choice = *other;\n    }\n"),
    ("a name given while damaged is forgotten", "      record_.add(slot, choice.number);\n", ""),
    ("a restore drops the names of this boot", "      next_.add(count.slot, count.number);\n", "      (void)count;\n"),
    ("a restore keeps a floor below a dropped slot", "      top = std::max(top, record_.floor());\n", "      top = std::max(top, Slot{0});\n"),
    ("a damaged record gives a plain name", "    if (damaged_ || !known)\n", "    if (!known)\n"),
    ("an unproven name is given", "        proven = false;\n", ""),
    ("the other root stops the file", "return other == Unknown ? Unproven : other;", "return other;"),
    ("the other root is not asked", "return other == Unknown ? Unproven : other;", "return other == Taken ? Free : Unproven;"),
    ("a good save is not remembered", "      record_ = next_;\n", ""),
    ("the save is skipped", "    if (save(store, next_)) {\n", "    if (true) {\n"),
    ("a lost record starts at the first number", "    if (damaged_ || !known)\n", "    if (damaged_)\n"),
    ("the random number is always 10", "first + random % (data_name::kRandomLast - first + 1U)",
     "first + 0 * random"),
    ("a random number can be below the used one", "std::max<unsigned>(data_name::kRandomFirst, used + 1U)",
     "std::max<unsigned>(data_name::kRandomFirst, used * 0U)"),
    ("the numbers before the random start are not tried", "        number = first_free(first, start - 1, state, proven);\n", "        {}\n"),
    ("90 to 99 are never used", "first_free(std::max<unsigned>(data_name::kRandomLast + 1U, first),",
     "first_free(100U,"),
    ("the card is not asked", "      case NameState::Taken:\n        break;",
     "      case NameState::Taken:\n        return static_cast<std::uint8_t>(number);"),
    ("a card that cannot answer proves the name",
     "      case NameState::Unknown:\n        return std::unexpected(NameError::Storage);",
     "      case NameState::Unknown:\n        return static_cast<std::uint8_t>(number);"),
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
