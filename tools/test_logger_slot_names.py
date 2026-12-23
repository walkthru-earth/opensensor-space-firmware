"""Check the slot name rule and the record of used names (decision record 0007).

The C++ test runs os_logger_slot_names.h itself, with cuts, failed saves, card
swaps and clock jumps. A second one runs os_logger_name_files.h and
os_logger_name_store.h, the way from the slot to the renamed file, on real
folders and a fake nvs.h with a failing card, flash and NVS. The two mutation
lists then break each rule and require the test to fail, so every rule is load
bearing.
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
    ("a used slot looks free", "    if (!used(slot))\n      return before;", "    if (true)\n      return before;"),
    ("the number of a slot is not counted",
     "    if (taken > before_first(slot) + 1 || counted(slot))\n      add_count(slot, taken);\n", ""),
    ("a count below the base stands still", " + 1 || counted(slot))", " + 1)"),
    ("99 is not the last number", "first_free(known + 1U, data_name::kMaxNumber, state, proven)",
     "first_free(known + 1U, 100, state, proven)"),
    ("a missing record is a new Thing", "    pending_ = true;\n    first_ =", "    first_ ="),
    ("a new Thing saves nothing", "      (void)save(store, record_);\n", ""),
    ("a lost record is a first boot", "const bool first = first_ && !newest;", "const bool first = first_ || !newest;"),
    ("no mark is needed to call it a loss", "const bool first = first_ && !newest;", "const bool first = false;"),
    ("a file with a slot name is no proof of a loss", "const bool first = first_ && !newest;", "const bool first = first_;"),
    ("an unread record is a missing one", "first_ = stored == Load::Missing && mark == Load::Missing;",
     "first_ = stored != Load::Found && mark == Load::Missing;"),
    ("an unread mark is a missing one", "first_ = stored == Load::Missing && mark == Load::Missing;",
     "first_ = stored == Load::Missing && mark != Load::Found;"),
    ("the mark is never written", "      marked_ = store.mark(store.context);\n", "      marked_ = true;\n"),
    ("a record without its mark is safe", "    return marked_;\n", "    return true;\n"),
    ("old slots start at 1 after a loss", "return slot <= lost_ ? lost_number_ : 0;", "return slot < 0 * lost_ ? lost_number_ : 0;"),
    ("every slot starts at the base after a loss", "return slot <= lost_ ? lost_number_ : 0;",
     "return lost_ != 0 ? lost_number_ : 0;"),
    ("the loss is not stored", "    blob[kFloorAt + 3] = lost_number_;\n", ""),
    ("the lost slot is not stored", "    put_slot(blob, kLostAt, lost_);\n", ""),
    ("the newest file is ignored after a loss", "std::max(now, newest.value_or(0))", "std::max(now, 0 * newest.value_or(0))"),
    ("the base number is always 10", "          random % (kBaseLast - data_name::kRandomFirst + 1U));", "          random * 0U);"),
    ("a restore drops the names of this boot", "      record_.lose(std::max(", "      record_ = Record{};\n      record_.lose(std::max("),
    ("a pending record gives a plain name", "    if (pending_)\n      return choose_random(known, random, state);\n", ""),
    ("the floor is ignored", "if (floor_number_ == 0 || slot > floor_)", "if (true)"),
    ("a dropped number leaves no floor", "    floor_ = std::max(floor_, drop->slot);\n", ""),
    ("the dropped number is forgotten", "std::max(floor_number_, drop->number)", "std::uint8_t{1}"),
    ("the largest number is dropped", "a.number < b.number :", "a.number > b.number :"),
    ("the last two runs are joined", "      if (gap(i) < gap(nearest))\n", "      if (true)\n"),
    ("a join drops the second run", "    runs_[i].last = runs_[i + 1].last;\n", ""),
    ("the record of another Thing is taken", "crc32_finish(crc32_update(crc32_update(kCrc32Init, body), thing))",
     "crc32_finish(crc32_update(kCrc32Init, body)) + 0U * thing[0]"),
    ("a wrong CRC is taken", "        get_u32(blob.data() + kCrcAt) != seal(thing, blob.first<kCrcAt>()))", "        false)"),
    ("a slot loses its high byte", " |\n           static_cast<Slot>(blob[at + 2]) << 16;", ";"),
    ("a failed save keeps the number", "    if (!choice.random) {\n", "    if (false) {\n"),
    ("a failed save is not remembered", "      choice = *other;\n    }\n    record_.add(slot, choice.number);\n",
     "      choice = *other;\n    }\n"),
    ("a name given while damaged is forgotten", "      record_.add(slot, choice.number);\n", ""),
    ("an unproven name is given", "        proven = false;\n", ""),
    ("the other root stops the file", "return other == Unknown ? Unproven : other;", "return other;"),
    ("the other root is not asked", "return other == Unknown ? Unproven : other;", "return other == Taken ? Free : Unproven;"),
    ("a good save is not remembered", "      record_ = next_;\n", ""),
    ("the save is skipped", "    if (save(store, next_)) {\n", "    if (true) {\n"),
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


# os_logger_name_files.h and os_logger_name_store.h, in test_name_files.cpp.
FILE_MUTATIONS = (
    ("a failed set or commit is a save", "os_logger_name_store.h",
     "const bool ok = set(settings) == ESP_OK && nvs_commit(settings) == ESP_OK;",
     "const bool ok = (set(settings), nvs_commit(settings), true);"),
    ("the save is not committed", "os_logger_name_store.h", " && nvs_commit(settings) == ESP_OK;", ";"),
    ("a read error is a missing key", "os_logger_name_store.h",
     "return error == ESP_ERR_NVS_NOT_FOUND ? Load::Missing : Load::Failed;", "return Load::Missing;"),
    ("the rename goes before the save", "os_logger_name_files.h", "    bool save_failed = false;\n",
     "    if (const auto early = rename_finished(partial, stem.data(), ready); !early)\n      return early;\n"
     "    bool save_failed = false;\n"),
    ("the name is not saved", "os_logger_name_files.h", "    const auto kept = keeper_.finish(",
     "    const auto kept = std::expected<Choice, NameError>{*name};\n    (void)keeper_.finish("),
    ("the random name after a failed save is not used", "os_logger_name_files.h", "    name = *kept;\n", ""),
    ("the stem keeps the first name", "os_logger_name_files.h",
     "    if (!write_stem(stem, partition, slot, name))\n      return std::unexpected(Error::Storage);\n", ""),
    ("a finished file is replaced", "os_logger_name_files.h", "port_.exists(ready.data()) || ", ""),
    ("the newest file is ignored after a loss", "os_logger_name_files.h",
     "      newest = std::max(newest, *found); // no value is the smallest\n", ""),
    ("only the card is searched after a loss", "os_logger_name_files.h", "for (const bool target : {true, false})",
     "for (const bool target : {true})"),
    ("a root that cannot be read is empty", "os_logger_name_files.h",
     "                    root_name(target == roots_.on_card), found.error());\n        return;\n",
     "                    root_name(target == roots_.on_card), found.error());\n        continue;\n"),
    ("a bad flash stops the card", "os_logger_name_files.h", "    return both_roots(target, other);",
     "    return other;"),
    ("a bad flash prints nothing", "os_logger_name_files.h", "    if (other == NameState::Unknown) {", "    if (false) {"),
    ("a bad target is not reported", "os_logger_name_files.h",
     "    } else if (!name && name.error() == NameError::Storage) {", "    } else if (false) {"),
    ("the card is not asked for a flash file", "os_logger_name_files.h", ".other = card_listable ? card : nullptr,",
     ".other = card_listable ? nullptr : nullptr,"),
    ("a card that is not listable is asked", "os_logger_name_files.h", ".other = card_listable ? card : nullptr,",
     ".other = card_listable ? card : card,"),
    ("a flash that is not ready is asked", "os_logger_name_files.h", ".other = flash_ready ? flash : nullptr}",
     ".other = flash_ready ? flash : flash}"),
    ("a full slot looks like a data file", "os_logger_name_files.h",
     'name ? "" : opensensor::logger::detail::kFullSuffix', 'name ? "" : ""'),
)


def compile_test(root: Path, headers: Path, executable: Path, *flags: str, test: str = "test_slot_names.cpp") -> None:
    common = root / "firmware/common"
    subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-O1", *flags,
                    "-I", str(headers), "-I", str(common / "src"), "-I", str(common / "logger/src"),
                    "-I", str(root / "tools/logger_codec_host_fakes"),
                    str(common / "logger/tests" / test), "-o", str(executable)], check=True)


def prove(root: Path, directory: Path, test: str, index: int, name: str, header: str, old: str, new: str) -> None:
    mutant = directory / f"{Path(test).stem}-{index}"
    (mutant / "files").mkdir(parents=True)
    text = (root / "firmware/common/logger/src" / header).read_text(encoding="utf-8")
    if text.count(old) != 1:
        raise SystemExit(f"mutation '{name}' text is not in {header} once")
    (mutant / header).write_text(text.replace(old, new), encoding="utf-8")
    executable = mutant / "slot-names-test"
    compile_test(root, mutant, executable, "-Wno-unused", "-Wno-unused-parameter", test=test)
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
        (directory / "files").mkdir()
        for test in ("test_slot_names.cpp", "test_name_files.cpp"):
            compile_test(root, directory, executable, *(flags if args.sanitize else ()), test=test)
            subprocess.run([str(executable), str(directory / "files")], check=True)
        mutants = [("test_slot_names.cpp", index, name, HEADER, old, new)
                   for index, (name, old, new) in enumerate(MUTATIONS)]
        mutants += [("test_name_files.cpp", index, *mutation) for index, mutation in enumerate(FILE_MUTATIONS)]
        with ThreadPoolExecutor(max_workers=max(1, (os.cpu_count() or 2) // 2)) as pool:
            for future in [pool.submit(prove, root, directory, *mutant) for mutant in mutants]:
                future.result()
    print(f"slot names, record, cuts, card swaps and clock jumps passed, {len(mutants)} mutations caught")


if __name__ == "__main__":
    main()
