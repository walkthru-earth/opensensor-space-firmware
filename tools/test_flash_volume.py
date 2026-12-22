"""Build and run the internal flash volume format-once policy tests and the
shared fat_capacity helper tests on the host."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import subprocess
import tempfile
from host_cxx import CXX_STD


# Each rule of the 512 byte flash read (#297) is load bearing, the test fails
# without it.
READ_MUTATIONS = (
    ("an error does not stop the read", "error != 0)\n      return error;", "error != 0 && false)\n      return error;"),
    ("the address never moves", "    address += piece.size();\n", ""),
    ("the address moves one byte too far", "address += piece.size();", "address += piece.size() + 1;"),
    ("the last piece reads a whole buffer", "buffer.first(std::min(buffer.size(), out.size()))",
     "buffer.first(buffer.size())"),
    ("nothing is copied", "    std::memcpy(out.data(), piece.data(), piece.size());\n", ""),
)


def read_mutations(root: Path, directory: Path) -> None:
    header = (root / "firmware/common/src/flash_read.h").read_text(encoding="utf-8")

    def prove(index: int) -> None:
        name, old, new = READ_MUTATIONS[index]
        if header.count(old) != 1:
            raise SystemExit(f"flash read mutation '{name}' text is not in flash_read.h once")
        # test_flash_volume.cpp includes "../firmware/common/src/...".
        mutant = directory / f"read-{index}"
        source = mutant / "firmware/common/src"
        shutil.copytree(root / "firmware/common/src", source)
        (mutant / "tools").mkdir()
        shutil.copy(root / "tools/test_flash_volume.cpp", mutant / "tools")
        (source / "flash_read.h").write_text(header.replace(old, new), encoding="utf-8")
        subprocess.run(["clang++", CXX_STD, "-Wall", "-Wextra", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", str(mutant / "tools/test_flash_volume.cpp"),
                        str(source / "flash_volume_policy.cpp"), "-o", str(mutant / "test")], check=True)
        if subprocess.run([str(mutant / "test")], capture_output=True).returncode == 0:
            raise SystemExit(f"flash read mutation '{name}' was not caught")

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(prove, range(len(READ_MUTATIONS))))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    with tempfile.TemporaryDirectory(prefix="os-flash-volume-") as directory:
        executable = Path(directory) / "flash-volume-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   str(root / "tools/test_flash_volume.cpp"),
                   str(root / "firmware/common/src/flash_volume_policy.cpp"),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
        read_mutations(root, Path(directory))
        # The real fat_capacity.h against stub ESP-IDF headers. It is the
        # query the flash volume space() and the card storage hooks share.
        capacity = Path(directory) / "fat-capacity-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(root / "tools/host_fakes/fat_capacity"),
                   str(root / "tools/test_fat_capacity.cpp"),
                   "-o", str(capacity)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        subprocess.run([str(capacity)], check=True)
    print("flash volume mount without format, transient failure retried, "
          "one format then flag, flag set or "
          "unreadable refuses format, unformattable errors, failed format, "
          "flag save failure, unknown space and line width passed. "
          "fat_capacity query failure, free above total, empty volume, "
          "normal volume and mount path passed. "
          f"{len(READ_MUTATIONS)} flash read mutations caught")


if __name__ == "__main__":
    main()
