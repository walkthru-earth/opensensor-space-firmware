"""Fail when firmware code can run inside the allocations of other tasks (#297).

ESP-IDF can call our code after every allocation, or after every failed one.
That code then runs on the stack of whoever allocates, also on the small
stack of the ipc tasks. A heap walk in such a hook overflowed it, 1,280 bytes
then, and crashed the ePaper-3.97 on 2026-12-22. A diagnostic belongs in a task
of ours.

Scans the source, sdkconfig, Kconfig and board files of firmware/ and the shared
sdkconfig defaults in tools/. The build check in check_idf_target.py also
refuses the hook setting and the three symbols in every image.

Exit 0 when clean, 1 with one path:line per finding, 2 when nothing can be read.
tools/lint.sh fails on anything but 0.

Usage:
  python tools/check_allocation_hooks.py [ROOT]
"""

from __future__ import annotations

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
# The two hooks, and the function that registers a callback for a failed
# allocation. The linker keeps the last one only when something calls it, so in
# an image each of these names means a hook.
HOOK_SYMBOLS = frozenset({"esp_heap_trace_alloc_hook", "esp_heap_trace_free_hook",
                          "heap_caps_register_failed_alloc_callback"})
HOOK_SETTING = "CONFIG_HEAP_USE_HOOKS=y"
SOURCES = {".c", ".cc", ".cpp", ".h", ".hpp", ".inc", ".S", ".s"}
HOOK_RE = re.compile(r"\b(?:" + "|".join(sorted(HOOK_SYMBOLS)) +
                     r"|HEAP_USE_HOOKS|CONFIG_HEAP_USE_HOOKS)\b")


def generated(path: Path) -> bool:
    """In a build folder of any name, such as build-clean, or in SDK components."""
    return any(part.startswith("build") or part == "managed_components" for part in path.parent.parts)


def reads(path: Path) -> bool:
    return (path.suffix in SOURCES or path.name.startswith("Kconfig") or path.name == "board.json"
            or "sdkconfig" in path.name or path.name == "CMakeLists.txt" or path.suffix == ".cmake")


def scan(root: Path) -> tuple[list[str], int]:
    """The findings and the number of files read."""
    files = [path for path in (root / "firmware").rglob("*")
             if not generated(path.relative_to(root)) and reads(path) and path.is_file()]
    files += (root / "tools").glob("*sdkconfig*")
    findings = []
    for path in sorted(files):
        text = path.read_text(encoding="utf-8", errors="replace")
        findings += [f"{path.relative_to(root)}:{number}" for number, line in enumerate(text.splitlines(), 1)
                     if HOOK_RE.search(line)]
    return findings, len(files)


def main(argv: list[str]) -> int:
    findings, files = scan(Path(argv[0]).resolve() if argv else ROOT)
    if not files:
        print("!!! allocation hook check found no firmware file", file=sys.stderr)
        return 2
    for finding in findings:
        print(f"!!! allocation hook at {finding}, code must not run inside the allocations of other tasks")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
