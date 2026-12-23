"""Check the LIST_SINCE plan and incremental walk on a real directory tree."""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD
from test_logger_codec_store import strip_comments


def check_wiring(source: str) -> None:
    """os_logger.cpp feeds the Tracker at the right points.

    The helpers run in the C++ test below. Here the live code must call them,
    outside comments, where a missed file would otherwise slip through.
    """
    code = " ".join(strip_comments(source).split())
    # clang-format may break a line after "(" or before ")".
    code = code.replace("( ", "(").replace(" )", ")")
    rules = {
        "a file lowers the floor before its folder is made":
            r"since_state\.dated\([^;]*\); \} char directory\[192\];.*?"
            r"if \(!make_directories\(directory\)\)",
        "LIST_SINCE plans from the tracker when its walk starts":
            r"if \(start\) \{ cancel\(\); if \(!since_\) \{ errno = ENOTSUP; return fail\(\); \} "
            r"auto in = since_state\.inputs\(cursor, "
            r"mount_epoch\.load\(\), utc_yesterday\(\)\); "
            r"in\.card_listable = card_listable\(\); in\.force_full = [^;]*; "
            r"const auto plan = list_since::plan\(in\); result = plan\.result;",
        "a remount forgets the mount epoch":
            r"archive_session\.remounted\(\);.*?mount_epoch = 0;",
        "only the radio list owns the incremental walk":
            r"ArchiveList archive_list\{&archive_since, true\};",
        "list_all keeps the incremental walk off the worker stack":
            r"bool list_all\(FileEmitter emit, void \*context, unsigned &partials, std::uint32_t &ignored\) \{ ArchiveList list;",
        "STATUS reports the mount epoch":
            r"view\.mount_epoch = mount_epoch\.load\(\);",
    }
    for what, pattern in rules.items():
        assert len(re.findall(pattern, code)) == 1, f"os_logger.cpp wiring: {what}"
    calls = re.findall(r"since_state\.(\w+)\(", code)
    assert sorted(calls) == ["dated", "inputs"], f"since_state calls {calls}"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    common = root / "firmware/common"
    check_wiring((common / "logger/src/os_logger.cpp").read_text())
    with tempfile.TemporaryDirectory(prefix="aq-logger-list-since-") as directory:
        executable = Path(directory) / "list-since-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror"]
        for library in ["src", "runtime/src", "connectivity/src", "logger/src"]:
            command += ["-I", str(common / library)]
        command += [str(common / "logger/tests/test_list_since.cpp"), "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable), directory], check=True)
    print("LIST_SINCE checks passed: dates, folders, cursor wire, plan, copy count, bounded incremental walk on a 5000+ file tree, new files after a clock move, logger wiring")


if __name__ == "__main__":
    main()
