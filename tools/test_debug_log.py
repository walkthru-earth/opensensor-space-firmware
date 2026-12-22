"""Verify ring-only radio diagnostics and complete serial forwarding."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import tempfile
from host_cxx import CXX_STD


# Each rule of the dma_low mark (#297) is load bearing, the test fails without it.
LOW_MARK_MUTATIONS = (
    ("a higher total counts as a low", "return !set_ || free < low_.free;", "return !set_ || free > low_.free;"),
    ("an equal total walks the heap again", "free < low_.free;", "free <= low_.free;"),
    ("the first reading is dropped", "return !set_ || free < low_.free;", "return free < low_.free;"),
    ("take() keeps the last reading", "    if (!lower(seen.free))\n      return;\n", ""),
    ("the largest block stays the first one", "    low_ = seen;\n",
     "    low_.free = seen.free;\n    if (!set_)\n      low_.largest = seen.largest;\n"),
)


def main() -> None:
    root = Path(__file__).resolve().parent.parent
    runtime = root / "firmware/common/runtime/src"
    with tempfile.TemporaryDirectory(prefix="aq-debug-log-test-") as directory:
        executable = Path(directory) / "debug-log-test"

        def command(low_mark: Path, output: Path) -> list[str]:
            return ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-pthread",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I", str(low_mark), "-I", str(root / "tools/host_fakes/config"), "-I", str(runtime),
            "-I", str(root / "firmware/common/src"),
            str(root / "tools/test_debug_log.cpp"), str(runtime / "debug_log.cpp"),
            str(root / "tools/host_fakes/config/os_console.cpp"),
            "-o", str(output)]

        subprocess.run(command(runtime, executable), check=True)
        subprocess.run([str(executable)], check=True)
        header = (runtime / "heap_low.h").read_text(encoding="utf-8")

        def prove(index: int) -> None:
            name, old, new = LOW_MARK_MUTATIONS[index]
            if header.count(old) != 1:
                raise SystemExit(f"dma_low mutation '{name}' text is not in heap_low.h once")
            mutant = Path(directory) / f"low-{index}"
            mutant.mkdir()
            (mutant / "heap_low.h").write_text(header.replace(old, new), encoding="utf-8")
            subprocess.run(command(mutant, mutant / "test"), check=True)
            if subprocess.run([str(mutant / "test")], capture_output=True).returncode == 0:
                raise SystemExit(f"dma_low mutation '{name}' was not caught")

        with ThreadPoolExecutor(max_workers=4) as pool:
            list(pool.map(prove, range(len(LOW_MARK_MUTATIONS))))
    print("Debug log: console isolation, 64 KiB persistent ring, sliced reads, warm reboot, cache writeback and corrupt header passed, "
          f"{len(LOW_MARK_MUTATIONS)} dma_low mutations caught")


if __name__ == "__main__":
    main()
