"""Synthetic storage/transport tests for shared BLE/LAN immutable-file sync.

This does not establish real radio, SD or power-loss behavior.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD


def check_no_slot_guards(header: Path) -> None:
    """Every read or write of a per slot array must test kNoSlot first.

    An unguarded read of sequences[kNoSlot] is one past the array. Its value
    is arbitrary, so a behaviour test cannot catch a dropped guard (#258).
    """
    text = header.read_text()
    starts = [m.start() for m in re.finditer(r"^(?:\[\[nodiscard\]\] )?inline ", text, re.M)]
    checked = 0
    for start in starts:
        open_brace = text.index("{", start)
        depth, end = 0, open_brace
        for end in range(open_brace, len(text)):
            depth += {"{": 1, "}": -1}.get(text[end], 0)
            if depth == 0:
                break
        body = text[open_brace:end]
        use = re.search(r"\b(?:sequences|stopped)\[index\]", body)
        if not use:
            continue
        guard = re.search(r"index (?:==|!=) kNoSlot", body)
        assert guard and guard.start() < use.start(), text[start:end + 1]
        checked += 1
    assert checked == 5, f"expected 5 indexed functions, found {checked}"
    pending = re.search(r"bool pending\(const Tag &request\) \{(.*?)\n\}", text, re.S)
    assert pending and "return index == kNoSlot ||" in pending.group(1), \
        "pending must report a no slot request as aborted"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    check_no_slot_guards(root / "firmware/common/connectivity/src/abort_signal.h")
    with tempfile.TemporaryDirectory(prefix="aq-archive-test-") as directory:
        executable = Path(directory) / "archive-test"
        command = [
            "clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
            "-I", str(root / "firmware/common/src"), "-I", str(root / "firmware/common/runtime/src"),
            "-I", str(root / "firmware/common/connectivity/src"),
            "-I", str(root / "firmware/common/logger/src"),
            str(root / "tools/test_archive_sync.cpp"),
            str(root / "firmware/common/connectivity/src/archive_sync.cpp"),
            "-o", str(executable),
        ]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable), directory], check=True)
    print("Shared BLE/LAN archive framing, bounds, generations, ABORT of LIST and READ, no ABORT slot for a LAN peer outside the pool with every slot index guarded, stale markers, 70000-entry u32 LIST_END, LIST_SINCE framing, cursor checks and fallback, STAC sidecar LIST, OPEN and READ with refused names and sizes, bounded resumable LIST steps, LIST preemption, LIST worker glue with the deferred Full remount, the close ending a LIST before its remount and the parked request, busy remount, persistent read descriptors, lazy reopen, remount recheck, battery close preempt of LIST and READ with the Retry remount, EMFILE and read-only tests passed")


if __name__ == "__main__":
    main()
