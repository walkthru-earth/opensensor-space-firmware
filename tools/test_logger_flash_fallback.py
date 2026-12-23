"""Check the flash fallback archive decisions of decision record 0004 on the host.

The archive target choice, the copy back step machine and the LIST merge of
the flash root are pure headers in firmware/common/logger/src. Each has a C++
test built with sanitizers. The target choice and the LIST merge only decide,
so a source check proves they never reach a file API that changes data.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD
from test_logger_codec_store import strip_comments

# Each test, the headers that must stay free of any data changing call, and
# the extra sources it links.
TESTS = {
    "archive-target": ("test_archive_target.cpp", ["os_logger_archive_target.h"], []),
    "flash-copy": ("test_flash_copy.cpp", [], ["src/sha256_stream.cpp"]),
    "list-merge": ("test_list_merge.cpp", ["os_logger_list_merge.h"], []),
    "roots": ("test_roots.cpp", ["os_logger_roots.h"], []),
    "copy-candidates": ("test_copy_candidates.cpp", ["os_logger_copy_candidates.h"], []),
    "thing-id": ("test_thing_id.cpp", [], []),
}

FORBIDDEN = re.compile(
    r"\b(remove|unlink|rename|rmdir|truncate|ftruncate|f_unlink|f_rename|fopen|open_write)\s*\(")


def check_read_only(header: Path) -> None:
    match = FORBIDDEN.search(header.read_text())
    assert match is None, f"{header.name} calls {match.group(0)}"


def check_wiring(source: str) -> None:
    """os_logger.cpp uses a file's own root and the decision headers.

    Each rule names live code, outside comments, that the worker integration
    of decision record 0004 depends on. A file keeps its root from create to
    sidecar, so a card file never finishes on flash or the other way round.
    """
    code = " ".join(strip_comments(source).split())
    code = code.replace("( ", "(").replace(" )", ")")
    rules = {
        "create picks the root once, from the chosen target":
            r"target\.root = benchmark \? kBenchDirectory : next_root \? next_root : kDirectory;",
        "create makes the folder below the file's root":
            r"\"%s/%s\", target\.root, partition\);",
        "create names the partial below the file's root":
            r"\"%s/%s\.partial\", target\.root,",
        # The name of a file (record 0007). os_logger_name_files.h decides and
        # has its own test with mutations, logger-slot-names-test. These lines
        # hand it the real card, flash, NVS and Thing id.
        "the names see the root of the file and both volumes (#145)":
            r"const bool on_card = target\.root != flash_root; "
            r"return \{port, writer_state->names, slot_names::kNvsStore, "
            r"slot_names::roots_for\(on_card, on_card \? target\.root : kDirectory, "
            r"card_listable\(\), flash_root, flash_ready\), writer_state->name_path\};",
        "a new file takes the name of open_name (#145)":
            r"name_files\(port, target\)\.open_name\(thing_text, partition, target\.slot\); "
            r"if \(name\) target\.name = \*name; "
            r"else if \(name\.error\(\) == slot_names::NameError::Storage\) return false; "
            r"named = slot_names::write_stem\(target\.stem, partition, target\.slot, target\.name\);",
        "publish finishes every file but a codec-test copy (#145)":
            r"const auto done = target\.benchmark "
            r"\? files\.rename_finished\(target\.partial, target\.stem, ready\) "
            r": files\.publish\(target\.partial, target\.stem, target\.slot, target\.name, ready\);",
        "a full slot is no write failure, a storage error is one (#145)":
            r"if \(!done && done\.error\(\) != Rename\) \{ const bool full = done\.error\(\) == UsedUp; "
            r"if \(sha\) sha->abort\(\); close_failed\([^;]*\); return full; \} ok = done\.has_value\(\);",
        "the boot reads the record with the origin of the Thing id (#145)":
            r"const auto names = writer_state->names\.begin\(slot_names::kNvsStore, thing_text, \*identity\);",
        "boot quarantine leaves a partial of another name in place (#145)":
            r"if \(!opensensor::logger::detail::find_own_partials\(io, root, move, foreign, too_deep, unreadable\)\)",
        "LIST emits only what entry_of calls a file (#145)":
            r"const auto entry = list_merge::entry_of\(name\); "
            r"if \(S_ISREG\(info\.st_mode\) && entry == list_merge::Entry::File\) \{",
        "the flash LIST too (#145)":
            r"if \(S_ISREG\(info\.st_mode\) && list_merge::entry_of\(name\) == list_merge::Entry::File\) \{",
        "OPEN knows slot names only (#145)":
            r"if \(!opensensor::sync::archive_parquet_name\(name\) && "
            r"!opensensor::sync::safe_sidecar_name\(name\)\) return false;",
        "the sidecar is written beside the file, below its root":
            r"const std::string_view root\{target\.root\};",
        "a failed file is quarantined below its own root":
            r"quarantine_one\(target\.root, target\.partial \+ std::strlen\(target\.root\) \+ 1, \"same-boot\"\)",
        "the card governor never sees a flash write":
            r"if \(commit_to_flash\(\)\) return flash_commit\(count, finalize, written\);",
        "a flash commit names the flash root for a new file":
            r"bool flash_commit\(std::size_t &count, bool finalize, bool \*written\) "
            r"\{ next_root = flash_root;",
        "an open file keeps its root":
            r"return open\.open\(\) \? on_flash\(open\) : choose_target\(\) == "
            r"archive_target::Target::Flash;",
        "LIST_SINCE falls back to the full listing while flash holds files":
            r"in\.force_full = list_merge::since_needs_full\(flash_holds_files\);",
        "a LIST_SINCE walk without the card hands out epoch 0":
            r"in\.card_listable = card_listable\(\);",
        "LIST and OPEN answer while either root is usable":
            r"archive_session\.handle\(request, archive_ready\(state\.storage_ready\)\)",
        "a probe asks probe_action whether to close the flash file and test the card (#219)":
            r"const auto plan = archive_target::probe_action\("
            r"\{\.space_ok = free_bytes >= governor\.limits\(\)\.reserve, "
            r"\.card_writable = storage::writable\(storage::probe_state\("
            r"previous, free_bytes, governor\.limits\(\)\)\), "
            r"\.rows_waiting = count != 0, "
            r"\.flash_open = on_flash\(writer_state->telemetry\), "
            r"\.flash_takes_rows = commit_to_flash\(\), "
            r"\.writes = card_writes, \.failed_age_s = now - card_failed_at\}\);",
        "only FinalizeWrite closes the open flash file at a probe":
            r"if \(plan == FinalizeWrite\) \{ std::size_t none = 0; "
            r"flash_commit\(none, true, nullptr\); \}",
        "the probe write test records what the card showed":
            r"if \(plan == Write \|\| plan == FinalizeWrite\) \{ next_root = kDirectory; "
            r"if \(commit\(count, false\)\) \{ card_writes = archive_target::CardWrites::Passed; "
            r"ok = measure_free\(free_bytes\); \} else \{ "
            r"card_writes = archive_target::CardWrites::Failed; card_failed_at = now; ok = false; \} "
            r"\} else if \(plan == Defer\) \{ ok = false; \}",
        "a card commit that wrote marks the card as passed":
            r"\*written = ok; if \(ok\) card_writes = archive_target::CardWrites::Passed;",
        "a refused copy write fails an untested card (#218)":
            r"void copy_failed\(flash_copy::Failure failure, int error, std::int64_t now\) \{ "
            r"if \(archive_target::copy_fails_card\(card_writes, "
            r"flash_copy::card_write_failure\(failure, error\)\)\) \{ "
            r"const auto previous = governor\.state\(\); "
            r"card_writes = archive_target::CardWrites::Failed; card_failed_at = now; "
            r"governor\.write_failed\(now\); publish_storage\(previous\); \} \}",
        "every failed copy reaches the card check with the copier error":
            r"worker::copy_failed\(failure, drain\.copier\.error\(\), now\);",
        "a mount shifts the volume serial by the stored copy count, with or "
        "without a flash root (#217)":
            r"std::uint32_t volume_epoch\(std::uint32_t serial\) \{ "
            r"const std::uint32_t epoch = copy_count\.epoch\(copy_count_store, serial\);",
        "every mount takes its epoch from the copy count":
            r"mount_epoch = volume_epoch\(serial\);",
        "the copy count is stored before a file moves":
            r"if \(!worker::reserve_copy_count\(\)\) \{ wait_a_pass\(drain, now\); "
            r"return false; \} const auto begun = drain\.copier\.begin\(",
        "a refused copy count store logs once and holds the file":
            r"bool reserve_copy_count\(\) \{ if \(copy_count\.reserve\(copy_count_store\)\) "
            r"return true; log_copy_count_error\(\); return false; \}",
        "the copy count lives in the osflash namespace":
            r"nvs_set_u32\(flags, opensensor::storage::kFlashCopiesKey, count\)",
        "a committed copy measures card free space before the next pass (#213)":
            r"measure_flash\(\); if \(copied\) \{ "
            r"const auto previous = governor\.state\(\); std::uint64_t free_bytes = 0; "
            r"if \(measure_free\(free_bytes\)\) governor\.observe_free\(free_bytes, now\); "
            r"else governor\.write_failed\(now\); publish_storage\(previous\); \}",
        "a copy back moves the mount epoch":
            r"copy_count\.copied\(\); mount_epoch = list_since::next_epoch\(mount_epoch\.load\(\)\);",
        "a finalized or failed flash file refreshes the copy candidates (#215)":
            r"if \(!ok \|\| !writer_state->telemetry\.open\(\)\) copy_back::flash_changed\(\);",
        "a cancelled copy drops the copy candidates (#215)":
            r"void cancel\(const char \*reason\) \{",
        "the copy candidates are filled from one walk and taken in order (#215)":
            r"drain\.candidates\.offer\(",
        "the copier hashes with its own stream":
            r"return sha\.begin\(\);",
        "the copy back state lives in PSRAM":
            r"heap_caps_calloc\(1, sizeof\(FlashDrain\), MALLOC_CAP_SPIRAM \| MALLOC_CAP_8BIT\)",
        "a sidecar waits for its Parquet":
            r"if \(\*kind == flash_copy::Kind::Sidecar && sidecar_waits\(name\)\) return true;",
        "the boot quarantine also covers the flash root":
            r"quarantine_directory\(flash_root, quarantined\);",
        "a copy conflict sets the flash file aside under its own name (#212)":
            r"const auto aside = drain\.copier\.set_aside\(drain\.io\); if \(aside\) \{ "
            r"oslog\.printf\(\"OS FLASH conflict name=%s moved=%s%s sidecar=%d\\n\", "
            r"relative, flash_copy::kConflictPrefix, relative, \*aside \? 1 : 0\); "
            r"remove_empty_flash_directories\(relative\); drain\.candidates\.clear\(\); "
            r"break; \}",
        "only a committed copy counts as a card write":
            r"const bool copied = outcome == flash_copy::Outcome::Copied;",
        "a moved file moves the epoch, then the governor measures":
            r"worker::file_moved\(copied\); remove_empty_flash_directories\(relative\); "
            r"worker::measure_after_move\(copied, now\);",
        "a set aside that may pass later is retried, any other is held":
            r"if \(flash_copy::aside_retries\(aside\.error\(\)\)\) \{ "
            r"if \(!drain\.failed\.add\(hash\)\) wait_a_pass\(drain, now\); "
            r"\} else if \(!drain\.held\.add\(hash\)\)",
        "a set aside sidecar waits for its Parquet under either name":
            r"if \(flash_copy::set_aside_name\(relative\)\) \{ "
            r"stem\.remove_prefix\(flash_copy::kConflictPrefixLength\); names = 2; \}",
        "the radio LIST walks list STAC sidecars (#143)":
            r"ArchiveList archive_list\{&archive_since, true\};",
        "the serial list and the startup scan stay Parquet only":
            r"bool list_all\(FileEmitter emit, void \*context, unsigned &partials, "
            r"std::uint32_t &ignored\) "
            r"\{ ArchiveList list;",
        "a sidecar follows its Parquet in LIST":
            r"return emit\(context, name, static_cast<std::uint32_t>\(info\.st_size\)\) "
            r"&& \(!sidecars \|\| emit_sidecar\(name\)\);",
        "a sidecar is looked up where OPEN finds it":
            r"list_merge::sidecar\(probe, card_listable\(\) \? kDirectory : nullptr, "
            r"flash_ready \? flash_root : nullptr, json, flash_phase\);",
        "the flash walk marks its Parquet files as on flash":
            r"\.sidecars = sidecars_, \.flash_phase = phase_ == Phase::Flash\};",
        "OPEN checks a sidecar name as a sidecar":
            r"return check_archive_file\(path, file, check\);",
        "a sidecar needs its Parquet on a root that pairs with it":
            r"!list_merge::sidecar_pairs\(sidecar_on_flash, parquet_on_flash\)\) return false;",
        "copy back leaves a file with another name in flash and counts it":
            r"if \(!kind\) \{ \+\+others; return true; \} \+\+files;",
        "copy back says how many files with other names stay":
            r"static_cast<unsigned long>\(drain\.moved\), "
            r"static_cast<unsigned long>\(others\)\);",
        "a crosslink suspect is logged and held once per file":
            r"PARQUET RECOVERY crosslink-suspect file=%s action=none\\n\", relative\); "
            r"if \(!drain\.held\.add\(hash\)\)",
    }
    for what, pattern in rules.items():
        assert len(re.findall(pattern, code)) == 1, f"storage worker wiring: {what}"
    # Only NameFiles renames a data file, so none is finished before its name is
    # saved.
    assert not re.search(r"\brename\(target\.partial", code), "the worker renames a data file itself"
    # The copier never borrows the STAC writer's hash state.
    stac_uses = re.findall(r"stac_state->sha\b", code)
    assert len(stac_uses) == 2, f"stac_state->sha uses {len(stac_uses)}"


# One broken variant per line that hands the names their parts. Each must fail
# check_wiring.
WIRING_MUTATIONS = (
    ("a lost record is a new Thing", "thing_text, *identity);", "thing_text, thing_id::Origin::Created);"),
    ("the rename goes around the record", "files.publish(target.partial, target.stem, target.slot,",
     "files.rename_finished(target.partial, target.stem,"),
    ("a second rename before publish", "    auto files = name_files(port, target);",
     "    auto files = name_files(port, target);\n    ::rename(target.partial, ready);"),
    ("the drawn name is dropped", "      target.name = *name;", "      (void)name;"),
    ("boot quarantine takes every partial", "find_own_partials(", "find_partials("),
    ("LIST shows old names", "entry == list_merge::Entry::File) {", "entry != list_merge::Entry::Partial) {"),
    ("a flash that is not ready is asked", "flash_root, flash_ready),", "flash_root, true),"),
    ("a card file counts as a flash file", "const bool on_card = target.root != flash_root;",
     "const bool on_card = target.root == flash_root;"),
    ("copy back does not count other names", "        ++others;\n", ""),
    ("copy back prints no other names", "static_cast<unsigned long>(others)", "0UL"),
)


def wiring_proofs(source: str) -> None:
    for what, old, new in WIRING_MUTATIONS:
        assert source.count(old) == 1, f"wiring mutation '{what}' text is there {source.count(old)} times"
        try:
            check_wiring(source.replace(old, new))
        except AssertionError:
            continue
        raise SystemExit(f"wiring mutation '{what}' was not caught")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    logger = common / "logger"
    # Copy back has its own translation unit since #215, the rules read both.
    worker = "\n".join((logger / "src" / name).read_text() for name in
                       ("os_logger.cpp", "os_logger_copy_back.cpp"))
    check_wiring(worker)
    wiring_proofs(worker)
    with tempfile.TemporaryDirectory(prefix="os-flash-fallback-") as directory:
        for name, (source, read_only, extra) in TESTS.items():
            for header in read_only:
                check_read_only(logger / "src" / header)
            executable = Path(directory) / f"{name}-test"
            command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                       "-I", str(logger / "src"), "-I", str(common / "src"),
                       str(logger / "tests" / source),
                       *[str(common / path) for path in extra],
                       "-o", str(executable)]
            if args.sanitize:
                command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-fno-omit-frame-pointer"]
            subprocess.run(command, check=True)
            subprocess.run([str(executable)], check=True)
    print("flash fallback checks passed: archive target for every input and the "
          "reserve boundary, verified copy back with resets, conflicts and "
          "refused renames, the LIST merge of the flash root, the fallback root "
          "overlap rules and the storage worker wiring")


if __name__ == "__main__":
    main()
