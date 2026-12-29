"""Static stack worst case per task and linker section sizes per image (issue #37).

Board builds compile every object with `-fstack-usage -fcallgraph-info=su`
(firmware/cmake/os_stack_usage.cmake), so GCC leaves a `.ci` call graph with
each function's frame size next to every object. This tool joins those graphs,
walks them from each tracked task's entry and prints the deepest path. Functions
with no `.ci` (prebuilt newlib, libgcc and the Wi-Fi and Bluetooth blobs) take
their frame from the `entry a1, N` instruction and their calls from the
disassembly of the linked ELF. Code the ELF marks as data, the Wi-Fi and PHY
libraries, is decoded from a copy without the marks (`decode_marked_data`).
The ROM frames come from the ROM ELF of the pinned SDK tools.
objdump decodes bytes after a jump from the first byte, so its calls are taken
only where the decode is in step with the code the function entry reaches,
and a stretch it decoded out of step is decoded again from the branch target
(`in_step`, #277). The arms of a `switch` are found through its table of
addresses in the ELF (`table_arms`, #336).

The ELF symbols say which function a call by name reaches (`link_symbols`).
GCC puts the file path in front of a weak function's node, so the name alone
found nothing, and the allocation hook that overflowed ipc0 counted as zero in
every task (#297). `--check` fails when a reachable function has no frame,
unless `no_frame` in the budget file gives a reason and the image does not
link it, and when two functions fit one weak name.

Calls through a function pointer resolve to the `indirect` rules in
tools/stack_budget.json. A rule names the callers it applies to and the
functions they may reach, so a pointer call reaches only reviewed targets. One
path takes at most `indirect_depth` pointer calls (2 unless the task says
otherwise, an event loop calling a library handler that calls our hook). A
pointer call past that is counted as unresolved and adds nothing. One no rule
covers fails `--check`, unless `no_target` gives the reason it adds nothing.
A rule marked `exact` lists every function its callers' pointer can hold,
such as a board's `static constexpr` sensor module table behind
`module.collect` and the `constinit` Sources reads behind it (#254). Its
calls do not count against `indirect_depth`.
`--check` fails when a pattern of any rule matches nothing, so a rename cannot
drop frames unnoticed. An image lists the parts it lacks in `unmatched`.
A rule with `under` replaces the others for the calls made below a function,
such as a print that reaches only the console. `impossible` drops a call the
source rules out, everywhere or below a function, with its reason. A pattern
`rom:name` loads a ROM function that only a ROM table names.
Recursion is cut where it closes and flagged, and so are frames GCC marks
dynamic (alloca or a variable length array). Both mean the figure is not a
bound, so a flagged function in our code needs a reviewed depth cap or an
iterative rewrite.

A task that runs what others hand it (ipc0 and ipc1, the event loop, esp_timer,
the links of the logger) has `dispatch` rules. Each names every linked caller of
the function that takes the callback and what it sends. A caller it does not
name fails, and so does a function address the code of a caller loads and no
rule mentions. A timer set through the OS table of the Wi-Fi library shows only
the wrapper, so those are listed by hand and a missing one stays silent. A `skip` rule leaves out calls with a reason. The report prints
it as NOT COVERED with the figure that includes them. The full list of what is
not covered is in docs/shared/development.md, Task stacks.

A failed check groups its findings and says what to do about each kind. For a
new board `--write-unmatched --image` lists the patterns it has no function for.

The worst case excludes what FreeRTOS keeps on every task stack. That is
`reserve_bytes` in the budget file, the sum of `reserve_parts`, each with its
source in the pinned SDK. `--check` compares the thread local part with the ELF. It is a static estimate, a bench high water mark (`parquet mem`) is the
measured counterpart.

`--check` also fails on a tracked task with no budget, and it scans repo
firmware (comments and string contents skipped) for every `xTaskCreate*` call in a file the image
links (any of its functions in the call graph). Each one must name a tracked
task (`task_name`, the task key by default) whose `stack_bytes` equals the
stack size in source, so a new task or a resized stack cannot pass unnoticed.
A call it cannot parse, such as a lambda entry or a name in a variable, fails,
and so does a second creation site for one tracked task name.

The scan does not evaluate the preprocessor. Every branch of every `#if`,
`#elif` and `#else` is scanned, `#if 0` included, so a call in any branch must
name a tracked task whose `stack_bytes` matches its stack. Two calls with one
task name pass the one site rule only when they sit in different branches of
the same `#if` group, since at most one of them is compiled. Calls in sibling
files, or in the same branch, still count as two sites.

A task may name a `scrub`, a function that zeroes its own frame to wipe
dead frames under its caller (the GNSS reader after each position parse,
#172). `--check` fails when that frame is smaller than the deepest subtree of
any `covers` pattern plus `margin_bytes`, or when a pattern matches nothing,
so a parse that grows past the scrub cannot pass unnoticed.

Usage:
  pixi run stack-budget                         # every image with a build
  pixi run stack-budget --image cores3/bringup --path
  pixi run stack-budget --check --image waveshare/logger   # CI, fails past budget
  pixi run stack-budget --write-budgets         # after a reviewed change
"""

from __future__ import annotations

import argparse
import ast
import bisect
import fnmatch
import json
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BUDGETS = ROOT / "tools" / "stack_budget.json"
INDIRECT = "__indirect_call"

NODE_RE = re.compile(r'^node: \{ title: "([^"]*)" label: "([^"]*)"')
EDGE_RE = re.compile(r'^edge: \{ sourcename: "([^"]*)" targetname: "([^"]*)"')
FRAME_RE = re.compile(r"(\d+) bytes \(([a-z,]+)\)")
FUNC_RE = re.compile(r"^([0-9a-f]{8}) <([^>]+)>:$")
# objdump prints a frame from 256 bytes up in hex. Read as decimal only, it
# counted as zero (#297).
ENTRY_RE = re.compile(r"\tentry\ta1, (0x[0-9a-f]+|\d+)$")
# A real call targets a function start. A target with an offset is a literal
# pool word decoded as an instruction, so it is ignored.
CALL_RE = re.compile(r"\tcall(0|4|8|12)\t[0-9a-f]+ <([^>+]+)>$")
CALLX_RE = re.compile(r"\tcallx(0|4|8|12)\t(a\d+)$")
LITERAL_RE = re.compile(r"\tl32r\t(a\d+), .*\((?!0 )[0-9a-f]+ <([^>+]+)>\)$")
# A weak function no image defines is null. objdump prints any symbol at 0.
VALUE_RE = re.compile(r"\tl32r\ta\d+, .*\(([0-9a-f]+)(?: <[^>]+>)?\)$")
NULL_RE = re.compile(r"\tl32r\t(a\d+), .*\(0 <[^>]+>\)$")
JUMP_RE = re.compile(r"\tjx\t(a\d+)$")
INSN_RE = re.compile(r"^([0-9a-f]{8}):\t(\S+)")
TARGET_RE = re.compile(r"[\t ]([0-9a-f]{8}) <([^>]+)>$")
REGISTER_RE = re.compile(r"\ba\d+\b")


class BudgetError(RuntimeError):
    pass


@dataclass
class Function:
    name: str  # demangled signature, or the symbol for disassembled code
    location: str = ""
    frame: int = 0
    qualifier: str = "static"  # static, dynamic or dynamic,bounded
    # ci, disassembly, assembler (prebuilt with no `entry`) or unknown
    source: str = "ci"
    calls: set[str] = field(default_factory=set)
    # The calls that need no `entry` at the target, a call0 or a jump.
    windowless: set[str] = field(default_factory=set)
    loads: set[str] = field(default_factory=set)  # the addresses prebuilt code loads
    indirect: bool = False


@dataclass
class Graph:
    functions: dict[str, Function] = field(default_factory=dict)
    # A name the calls use to the title that holds its frame, see link_symbols.
    aliases: dict[str, str] = field(default_factory=dict)

    # The known functions by file and by name, for pattern_matches.
    lookup: tuple[int, dict[str, list[str]], dict[str, set[str]]] | None = None
    # What each pattern matched among them. A rule is read once per task.
    matched: dict[str, list[str]] = field(default_factory=dict)
    # How many functions `lookup` has seen. Patterns are read once every frame
    # is in place, after that only names with no frame are added.
    counted: int = -1

    def index(self) -> tuple[dict[str, list[str]], dict[str, set[str]]]:
        if self.lookup is not None and self.counted == len(self.functions):
            return self.lookup[1:]
        self.counted = len(self.functions)
        known = sum(function.source != "unknown" for function in self.functions.values())
        if self.lookup is None or self.lookup[0] != known:
            by_file: dict[str, list[str]] = {}
            by_name: dict[str, set[str]] = {}
            for title, function in self.functions.items():
                if function.source != "unknown":
                    by_file.setdefault(function.location.split(":", 1)[0], []).append(title)
                    by_name.setdefault(function.name, set()).add(title)
                    by_name.setdefault(title, set()).add(title)
            self.lookup = (known, by_file, by_name)
            self.matched.clear()
        return self.lookup[1:]

    def resolve(self, title: str) -> str:
        title = self.aliases.get(title, title)
        return title if title in self.functions else self._unknown(title)

    def _unknown(self, title: str) -> str:
        self.functions[title] = Function(name=title, source="unknown")
        return title


def short_path(text: str) -> str:
    for prefix in (str(ROOT) + "/",):
        text = text.replace(prefix, "")
    return re.sub(r"^.*/esp-idf-v[0-9.]+/", "esp-idf/", text)


def merge(graph: Graph, title: str, function: Function) -> None:
    existing = graph.functions.get(title)
    if existing is None:
        graph.functions[title] = function
        return
    # A COMDAT or inline function compiled in several objects. Keep the
    # largest frame and every call any copy makes.
    if function.frame > existing.frame:
        existing.frame, existing.qualifier, existing.location = (
            function.frame, function.qualifier, function.location)
    existing.calls |= function.calls
    existing.windowless |= function.windowless
    existing.loads |= function.loads
    if existing.source != "ci" and "unknown" in (existing.source, function.source):
        existing.source = "unknown"
    existing.indirect |= function.indirect


def load_ci(paths: list[Path]) -> Graph:
    graph = Graph()
    for path in paths:
        defined: dict[str, Function] = {}
        frameless: dict[str, Function] = {}
        edges: list[tuple[str, str]] = []
        for line in path.read_text(errors="replace").splitlines():
            if match := NODE_RE.match(line):
                title, label = match.groups()
                parts = label.split("\\n")
                frame = FRAME_RE.search(parts[-1]) if len(parts) >= 3 else None
                if frame:
                    # GCC prints a variadic method's name as ")", so keep the symbol.
                    name = parts[0] if parts[0].strip(") ") else title.rsplit(":", 1)[-1]
                    defined[title] = Function(
                        name=name, location=short_path(parts[1]),
                        frame=int(frame.group(1)), qualifier=frame.group(2))
                elif len(parts) == 2:
                    # A frameless node with a location is a definition GCC
                    # emitted as an alias, such as the C1 and D1 complete-object
                    # constructor and destructor that call their C2 and D2 body.
                    frameless[title] = Function(name=parts[0], location=short_path(parts[1]))
            elif match := EDGE_RE.match(line):
                edges.append(match.groups())
        for source, target in edges:
            function = defined.get(source)
            if function is None and source in frameless:
                # Kept only as an edge source, so a plain declaration stays unknown.
                function = defined[source] = frameless.pop(source)
            if function is None:
                continue
            if target == INDIRECT:
                function.indirect = True
            else:
                function.calls.add(target)
        for title, function in defined.items():
            merge(graph, title, function)
    return graph


Line = tuple[int, str, str]
# Decodes `objdump -d` again from a start address up to a stop address, with
# the same tool and flags as the full listing.
Redecode = Callable[[int, int], str]
# The word the image holds at an address, None where it holds none.
Word = Callable[[int], int | None]


# No fall-through after these, the next bytes are reached only by a branch,
# so objdump can start decoding them at the wrong byte.
NO_FALL_THROUGH = frozenset({"j", "jx", "ret", "ret.n", "retw", "retw.n", "rfe", "rfde", "rfwo", "rfwu",
                             "rfi", "ill", "ill.n", ".byte"})


# A decode from the right byte meets the listing again within a few
# instructions, and a longer stretch is decoded again where it ends.
REDECODE_BYTES = 64


def instructions(listing: str) -> list[Line]:
    return [(int(match.group(1), 16), match.group(2), line)
            for line in listing.splitlines() if (match := INSN_RE.match(line))]


class Step(NamedTuple):
    bad: set[int]  # calls objdump decoded from the wrong byte
    found: list[Line]  # instructions the listing lacks
    code: dict[int, Line]  # what the entry reaches
    following: dict[int, list[int]]  # where each goes on
    complete: bool  # no jump table and no gap, so nothing else can run


def table_arms(entry: int, last: int, code: list[str], word: Word) -> set[int]:
    """Where the jump tables of a function lead. The code loads the address of
    a table, and each word in it is an address inside the function. A word
    equal to the entry is a function pointer, so it ends the table."""
    arms: set[int] = set()
    for line in code:
        if match := VALUE_RE.search(line):
            at = int(match.group(1), 16)
            while (target := word(at)) is not None and entry < target <= last:
                arms.add(target)
                at += 4
    return arms


def in_step(entry: int, lines: list[Line], redecode: Redecode | None,
            no_return: frozenset[str] = frozenset(), word: Word | None = None) -> Step:
    """The code of a prebuilt function.
    Bytes after an unconditional jump are reached only through a branch, and
    objdump decodes them from the first byte, out of step when padding or data
    sits there. Only the code the function entry reaches is known to be in
    step: each instruction's fall-through and the targets of its branches. A
    target objdump has no instruction at is decoded again from that address.
    A call of the listing that an in-step instruction overlaps is data, not a
    call (`call8 __bufio_flush_locked` decoded from __d_vfprintf on CrowPanel
    CI for #277, a branch to +0x355 inside the `addx4` at +0x354, 2026-12-17),
    and an in-step call the listing lacks is added. A branch decoded out of
    step proves nothing, so it never starts a decode. A call the entry does
    not reach stays as objdump listed it when a jump table (`jx`) could lead
    there. With every branch known nothing can. With `word` the tables are
    read from the image, so their arms are in step too. Newlib's _strerror_r
    has a byte of padding before its last arms, and the calls decoded from it
    hit two function starts on CrowPanel (#336)."""
    if not lines:
        return Step(set(), [], {}, {}, False)
    # In-step code ends with the last listed instruction. A fall-through past
    # it (after a call that does not return) is the next function or padding.
    last = lines[-1][0]
    stop = last + 8
    decoded: dict[int, tuple[str, str, int]] = {}

    def learn(stream: list[Line]) -> None:
        for index, (address, mnemonic, line) in enumerate(stream):
            following = stream[index + 1][0] if index + 1 < len(stream) else address + 3
            decoded.setdefault(address, (mnemonic, line, following))

    learn(lines)
    reached: set[int] = set()
    onward: dict[int, list[int]] = {}
    complete = True
    jumps: list[int] = []
    pending = [entry]
    while pending or jumps:
        if not pending:
            # Every way without a table is followed, so its load is known.
            arms = table_arms(entry, last, [decoded[address][1] for address in reached], word) if word else set()
            onward.update({address: sorted(arms) for address in jumps})
            pending = sorted(arms - reached)
            if not pending:
                break
        address = pending.pop()
        if address in reached or not entry <= address <= last:
            continue
        if address not in decoded and redecode is not None:
            window = min(stop, address + REDECODE_BYTES)
            stream = instructions(redecode(address, window))
            # The last instruction of a cut window has no known length.
            learn(stream if window == stop else stream[:-1])
        if address not in decoded:
            complete = False
            continue
        reached.add(address)
        mnemonic, line, following = decoded[address]
        goes = [] if mnemonic in NO_FALL_THROUGH else [following]
        if not mnemonic.startswith("call") and mnemonic != "l32r" and (match := TARGET_RE.search(line)):
            goes.append(int(match.group(1), 16))
        onward[address] = goes
        pending += goes
        if mnemonic == "jx":
            complete = False
            jumps.append(address)
    spans = sorted((address, decoded[address][2]) for address in reached)
    starts = [start for start, _ in spans]

    def overlapped(address: int, following: int) -> bool:
        index = bisect.bisect_left(starts, following)
        return any(start != address and start < following and address < end
                   for start, end in spans[max(0, index - 3):index])

    listed = {address for address, _, _ in lines}
    bad = {address for address, _, line in lines
           if address not in reached and CALL_RE.search(line) and overlapped(address, decoded[address][2])}
    found = [(address, decoded[address][0], decoded[address][1]) for address in sorted(reached - listed)]
    if redecode is None:
        bad = set()
    # Code that only follows a call that never returns cannot run. A jump
    # table could enter it, so it stays when there is one.
    runs = live_code(entry, {address: (address, *decoded[address][:2]) for address in reached}, onward, no_return)
    if complete:
        bad |= reached - runs
        found = [line for line in found if line[0] in runs]
    else:
        runs = reached
    code = {address: (address, decoded[address][0], decoded[address][1]) for address in sorted(runs)}
    # Code only a jump table reaches, as objdump listed it.
    for address, mnemonic, line in lines:
        if address not in reached and not overlapped(address, decoded[address][2]):
            onward[address] = [] if mnemonic in NO_FALL_THROUGH else [decoded[address][2]]
            if not mnemonic.startswith("call") and mnemonic != "l32r" and (match := TARGET_RE.search(line)):
                onward[address].append(int(match.group(1), 16))
    return Step(bad, found, code, onward, complete)


def ends(line: str, before: Line | None, no_return: frozenset[str]) -> bool:
    """A call to a function that never returns, by name or through the
    literal the instruction before it loads."""
    if match := CALL_RE.search(line):
        return match.group(2) in no_return
    if (match := CALLX_RE.search(line)) and before is not None and (literal := LITERAL_RE.search(before[2])):
        return literal.group(1) == match.group(2) and literal.group(2) in no_return
    return False


def live_code(entry: int, code: dict[int, Line], following: dict[int, list[int]],
              no_return: frozenset[str]) -> set[int]:
    """What the entry reaches when those calls do not come back."""
    seen: set[int] = set()
    pending: list[tuple[int, Line | None]] = [(entry, None)]
    into: dict[int, int] = {}
    for targets in following.values():
        for target in targets:
            into[target] = into.get(target, 0) + 1
    while pending:
        address, before = pending.pop()
        if address in seen or address not in code:
            continue
        seen.add(address)
        # A second way in could carry another literal, so the load before a
        # `callx` counts only when it is the one way there.
        if not ends(code[address][2], before if into.get(address) == 1 else None, no_return):
            pending += [(target, code[address]) for target in following[address]]
    return seen


def no_return_findings(listing: str, names: list[str], redecode: Redecode | None = None) -> list[str]:
    """Each function of `no_return` must have no way to a return in the linked
    code. One may rest on another in the list, by a call or by a jump. A jump
    into any other function comes back when that one returns, so it fails. A
    name the image does not link cuts nothing."""
    chunks = {chunk[0].split("<", 1)[1][:-2]: chunk for chunk in functions_of(listing)}
    findings = []
    for name in names:
        lines = instructions("\n".join(chunks.get(name, [])))
        if not lines:
            continue
        step = in_step(lines[0][0], lines, redecode, frozenset(names) - {name})
        leaves = [match.group(2) for _, mnemonic, line in step.code.values()
                  if not mnemonic.startswith("call") and mnemonic != "l32r" and (match := TARGET_RE.search(line))
                  and not lines[0][0] <= int(match.group(1), 16) <= lines[-1][0]]
        if (not step.complete or not set(leaves) <= set(names)
                or any(mnemonic.startswith(("ret", "rf")) for _, mnemonic, _ in step.code.values())):
            findings.append(f"{name} is listed in no_return but can return")
    return findings


# These read their first register.
STORES = ("s8i", "s16i", "s32i", "s32e", "s32nb", "ssi", "sdi", "b", "wsr", "wur", "j", "loop", "ret", "call")
# The functions a register can hold, by register. A register that is missing,
# or holds UNKNOWN too, can hold something else.
Registers = dict[str, frozenset[str]]
UNKNOWN = frozenset({""})


def written(mnemonic: str, line: str) -> set[str]:
    """The address registers an instruction writes. One that also moves its
    pointer, as the vector loads do, counts as writing all it names."""
    if mnemonic.startswith("ee.") or mnemonic.split(".")[0].endswith(("ip", "xp")):
        return set(REGISTER_RE.findall(line))
    if mnemonic.startswith(STORES):
        return set()
    operands = [item.strip() for item in line.split("\t")[-1].split(",")] if line.count("\t") > 1 else [""]
    if mnemonic == "or" and len(set(operands)) == 1:
        return set()  # the long nop
    return {operands[0]} if REGISTER_RE.fullmatch(operands[0]) else set()


def after(registers: Registers, mnemonic: str, line: str) -> Registers:
    """The functions each register can hold after one instruction."""
    if match := re.match(r"callx?(\d+)$", mnemonic):
        # The callee takes the registers from its window on.
        return {name: held for name, held in registers.items() if int(name[1:]) < int(match.group(1))}
    out = {name: held for name, held in registers.items() if name not in written(mnemonic, line)}
    if match := LITERAL_RE.search(line):
        out[match.group(1)] = frozenset({match.group(2)})
    elif match := NULL_RE.search(line):
        out[match.group(1)] = frozenset()
    names = REGISTER_RE.findall(line.split("\t")[-1])
    if mnemonic in ("mov", "mov.n") or mnemonic == "or" and len(names) == 3 and names[1] == names[2]:
        if len(names) > 1 and names[1] in registers:
            out[names[0]] = registers[names[1]]
    return out


def held_registers(code: dict[int, Line], following: dict[int, list[int]], roots: list[int]) -> dict[int, Registers]:
    """What each register can hold before each instruction, over every way to it."""
    before: dict[int, Registers] = {root: {} for root in roots}
    pending = list(roots)
    while pending:
        address = pending.pop()
        _, mnemonic, line = code[address]
        out = after(before[address], mnemonic, line)
        for target in following[address]:
            if target not in code:
                continue
            old = before.get(target)
            new = out if old is None else {name: old.get(name, UNKNOWN) | out.get(name, UNKNOWN)
                                           for name in old.keys() | out.keys()}
            if new != old:
                before[target] = new
                pending.append(target)
    return before


def pointer_calls(step: Step, lines: list[Line]) -> tuple[set[str], set[str], set[str], bool]:
    """The functions `callx` reaches through a literal, those `callx0` and `jx`
    reach, the literals called both ways, and whether a target stays unknown.
    Newlib and libgcc call `malloc` and others with `l32r` and `callx8`, which
    counted as zero (#297)."""
    windowed: set[str] = set()
    windowless: set[str] = set()
    unknown = False
    rest = {line[0]: line for line in lines if line[0] in step.following and line[0] not in step.code}
    reached = {target for address in rest for target in step.following[address]}
    roots = [address for address in rest if address not in reached]
    start = [*step.code][:1]
    parts = [(step.code, start), (rest, roots)]
    if not step.complete:
        # An arm of a jump table can go on in code the entry reaches, with
        # another function in the register, so both are read together.
        parts = [({**rest, **step.code}, start + roots)]
    for code, begin in parts:
        for address, registers in held_registers(code, step.following, begin).items():
            _, _, line = code[address]
            if match := CALLX_RE.search(line):
                held = registers.get(match.group(2), UNKNOWN)
                (windowless if match.group(1) == "0" else windowed).update(held - UNKNOWN)
                if held & UNKNOWN and (code is step.code or not step.complete):
                    unknown = True
            elif match := JUMP_RE.search(line):
                windowless |= registers.get(match.group(1), UNKNOWN) - UNKNOWN
    return windowed, windowless, unknown




# A line objdump prints for bytes the ELF marks as data has no instruction.
UNDECODED_RE = re.compile(r"^[0-9a-f]{8}:\t\s*$")


def functions_of(listing: str) -> list[list[str]]:
    chunks: list[list[str]] = []
    for line in listing.splitlines():
        if FUNC_RE.match(line):
            chunks.append([])
        if chunks:
            chunks[-1].append(line)
    return chunks


def decode_marked_data(listing: str, again: Callable[[], str]) -> str:
    """The Wi-Fi and PHY libraries reach the linked ELF marked as data, so
    their frames and calls counted as zero (#297). Take each function with
    such bytes and no `entry` from a listing without the marks."""
    chunks = functions_of(listing)
    marked = {chunk[0] for chunk in chunks if any(map(UNDECODED_RE.match, chunk))
              and not any(map(ENTRY_RE.search, chunk))}
    if not marked:
        return listing
    plain = {chunk[0]: chunk for chunk in functions_of(again()) if chunk[0] in marked}
    return "\n".join(line for chunk in chunks for line in plain.get(chunk[0], chunk)) + "\n"


# Every defined function or label of an ELF, a name to its addresses and
# whether each is local, global or weak.
Symbols = dict[str, list[tuple[int, str]]]


def exported(symbols: Symbols, name: str) -> tuple[int, str] | None:
    """The one definition calls from other files reach. A local one is not."""
    return next((entry for entry in symbols.get(name, []) if entry[1] != "local"), None)


def add_disassembly(graph: Graph, listing: str, redecode: Redecode | None = None,
                    symbols: Symbols | None = None, no_return: frozenset[str] = frozenset(),
                    word: Word | None = None) -> None:
    """Frames and calls for linked code that has no .ci, from `objdump -d`.
    GCC titles a static function and one declared weak `path:symbol`. A strong
    symbol is neither, so one with only such a node is prebuilt code that
    replaced the weak function, and it is read here."""
    # A static function's .ci title is `path:symbol`, its ELF symbol is bare.
    static = {title.rsplit(":", 1)[1] for title in graph.functions if ":" in title}
    known = set(graph.functions) | static
    call0: list[tuple[Function, str]] = []
    undecoded: set[int] = set()
    addresses = symbols or {}

    listed: list[tuple[Function, int, list[Line]]] = []
    current: Function | None = None
    entry = 0
    for line in listing.splitlines():
        if match := FUNC_RE.match(line):
            entry = int(match.group(1), 16)
            name = match.group(2)
            here = addresses.get(name, [])
            replaced = name not in graph.functions and (entry, "global") in here
            # A prebuilt local function can share a name with one of ours. A
            # call by that name counts the larger of the two.
            shared = (name in graph.functions and name not in static and (entry, "local") in here
                      and any(binding != "local" for _, binding in here))
            current = None
            if name not in known or replaced or shared:
                current = Function(name=name, source="disassembly")
                listed.append((current, entry, []))
            continue
        if current is not None and UNDECODED_RE.match(line):
            undecoded.add(entry)
        if current is not None and (match := INSN_RE.match(line)):
            listed[-1][2].append((int(match.group(1), 16), match.group(2), line))
    # Each decode again is its own objdump run, so the functions go in parallel.
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        steps = list(pool.map(lambda item: in_step(item[1], item[2], redecode, no_return, word), listed))
    for (function, entry, lines), step in zip(listed, steps, strict=True):
        read_frame(function, step, lines)
        if function.source == "assembler" and entry in undecoded:
            function.source = "unknown"
        for address, _, line in lines + step.found:
            # Data, or the next function, which can have no symbol.
            if step.complete and address not in step.code:
                continue
            if (match := CALL_RE.search(line)) and address not in step.bad:
                if match.group(1) == "0":
                    call0.append((function, match.group(2)))
                else:
                    function.calls.add(match.group(2))
        windowed, windowless, function.indirect = pointer_calls(step, lines)
        # Assembler can end with a jump to another function.
        last = max((address for address, _, _ in lines), default=entry)
        for _, mnemonic, line in step.code.values():
            if mnemonic == "j" and (match := TARGET_RE.search(line)) and "+" not in match.group(2) \
                    and not entry <= int(match.group(1), 16) <= last:
                windowless.add(match.group(2))
        function.calls |= windowed | windowless
        function.windowless |= windowless - windowed
        function.loads = {match.group(2) for _, _, line in step.code.values() if (match := LITERAL_RE.search(line))}
        # Two local functions can share a name, the larger one counts.
        merge(graph, function.name, function)
    # A call0 cannot enter a windowed function, whose `entry` needs the window
    # a call4, call8 or call12 sets up, and GCC emits only those for the
    # windowed ABI. So a call0 is real only when it targets prebuilt code with
    # no `entry`. Data after a jump that objdump decodes as a call0 landing on
    # a function start is dropped, it is not a call (sys_thread_sem_init seen
    # from __dtoa_engine on CrowPanel, 2026-11-21).
    for caller, target in call0:
        function = graph.functions.get(target)
        if function is not None and (function.source == "assembler" or function.source == "unknown"
                                     and not function.frame):
            if target not in caller.calls:
                caller.windowless.add(target)
            caller.calls.add(target)


def read_frame(function: Function, step: Step, lines: list[Line]) -> None:
    """The frame of a prebuilt function. Code that moves the stack in another
    way than `entry` or an alloca has no frame we know, so it is unknown."""
    code = list(step.code.values()) or lines
    first = next((index for index, item in enumerate(code) if item[1] == "entry"), None)
    if first is None:
        function.source = "assembler"
    elif match := ENTRY_RE.search(code[first][2]):
        function.frame = int(match.group(1), 0)
    else:
        function.source = "unknown"
    for _, mnemonic, line in code:
        if mnemonic == "movsp" and "a1" in written(mnemonic, line):
            function.qualifier = "dynamic"
        elif mnemonic != "entry" and "a1" in written(mnemonic, line):
            function.source = "unknown"


class Rom:
    """The functions of the chip's ROM ELF, read when a call reaches them. The
    image calls the address of a jump, `l32r` and `jx`, to the function."""

    def __init__(self, listing: str, redecode: Redecode | None = None) -> None:
        self.redecode = redecode
        self.chunks: dict[str, list[str]] = {}
        self.names: dict[int, str] = {}
        for line in listing.splitlines():
            if match := FUNC_RE.match(line):
                name = match.group(2)
                self.names[int(match.group(1), 16)] = name
                chunk = self.chunks.setdefault(name, [])
            if self.names:
                chunk.append(line)

    def load(self, graph: Graph, address: int) -> str | None:
        """Add the function at address and all it calls, as `rom:` titles."""
        first = self.names.get(address)
        if first is None:
            return None
        pending = [first]
        while pending:
            name = pending.pop()
            if f"rom:{name}" in graph.functions or name not in self.chunks:
                continue
            alone = Graph()
            add_disassembly(alone, "\n".join(self.chunks[name]), self.redecode)
            function = alone.functions[name]
            pending += function.calls
            function.name = f"rom:{name}"
            function.calls = {f"rom:{target}" for target in function.calls}
            function.windowless = {f"rom:{target}" for target in function.windowless}
            graph.functions[function.name] = function
        return f"rom:{first}"

    def load_named(self, graph: Graph, patterns: Sequence[str]) -> None:
        """Add the functions a rule names as `rom:` targets. The ROM calls some
        only through a table, so no call of the image leads to them."""
        for pattern in patterns:
            for address, name in self.names.items():
                if fnmatch.fnmatchcase(f"rom:{name}", pattern):
                    self.load(graph, address)


MAP_RE = re.compile(r"^ \.\S+(?:\n)?\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)$", re.M)


def place_prebuilt(graph: Graph, symbols: Symbols, map_file: Path) -> None:
    """Give prebuilt functions their archive as location, `libpp.a(pm.o)`, from
    the link map, so a rule can name a library."""
    if not map_file.is_file():
        return
    placed = sorted((int(match.group(1), 16), int(match.group(2), 16), match.group(3).rsplit("/", 1)[-1])
                    for match in MAP_RE.finditer(map_file.read_text(errors="replace")) if int(match.group(2), 16))
    starts = [start for start, _, _ in placed]
    for title, function in graph.functions.items():
        if function.source in ("disassembly", "assembler") and title in symbols:
            address = symbols[title][0][0]
            index = bisect.bisect_right(starts, address) - 1
            if index >= 0 and address < placed[index][0] + placed[index][1]:
                function.location = placed[index][2] + ":0"


def rom_targets(specs: list) -> list[str]:
    return sorted({pattern for spec in specs for pattern in ([spec] if isinstance(spec, str) else spec["to"])
                   if pattern.startswith("rom:")})


def link_symbols(graph: Graph, listing: str, symbols: Symbols, rom: Rom | None,
                 rom_patterns: Sequence[str] = ()) -> None:
    """Point each called name that has no node at the function the linker
    chose, by the ELF symbol. Without this the name counts as zero, which hid
    the allocation hook of #311 in every task (#297). A name that stays without
    a frame is reported by `render`."""
    titled: dict[str, list[str]] = {}
    for title in graph.functions:
        if ":" in title:
            titled.setdefault(title.rsplit(":", 1)[1], []).append(title)
    names: dict[int, str] = {}
    frames: dict[int, int] = {}
    address = 0
    for line in listing.splitlines():
        if match := FUNC_RE.match(line):
            address = int(match.group(1), 16)
            names[address] = match.group(2)
        elif address not in frames and (match := ENTRY_RE.search(line)):
            frames[address] = int(match.group(1), 0)
    if rom is not None:
        rom.load_named(graph, rom_patterns)
    called = {target for function in graph.functions.values() for target in function.calls}
    for name in sorted(called - graph.functions.keys()):
        # `--wrap=x` leaves the wrapped function under its own name.
        if name.startswith("__real_") and name.removeprefix("__real_") in graph.functions:
            graph.aliases[name] = name.removeprefix("__real_")
            continue
        symbol = exported(symbols, name)
        if symbol is None:
            continue
        address, binding = symbol
        if binding == "weak" and name in titled:
            # A static function of another file can share the name. The frame
            # of the linked code tells them apart.
            fits = [title for title in titled[name] if graph.functions[title].frame == frames.get(address)]
            # Copies of one inline method share its line and are one function.
            if len({graph.functions[title].location for title in fits}) > 1:
                raise BudgetError(f"{name} is weak and {len(fits)} functions fit it, {', '.join(sorted(fits))}")
            if fits:
                graph.aliases[name] = fits[0]
        elif names.get(address) in graph.functions:
            graph.aliases[name] = names[address]  # one address, two names
        elif rom is not None and (title := rom.load(graph, address)):
            graph.aliases[name] = title


def pattern_matches(graph: Graph, pattern: str) -> list[str]:
    """A pattern is an fnmatch glob over the demangled signature or the symbol.
    `path-glob::glob` also requires the definition to sit in a matching file,
    or in a member of a prebuilt library as in `libpp.a(*::*`."""
    graph.index()  # forgets the matches when functions were added
    if pattern not in graph.matched:
        graph.matched[pattern] = find_matches(graph, pattern)
    return graph.matched[pattern]


def find_matches(graph: Graph, pattern: str) -> list[str]:
    path_glob = None
    head = pattern.split("::", 1)[0]
    if head != pattern and not pattern.startswith("*") and ("/" in head or ".a(" in head):
        path_glob, pattern = pattern.split("::", 1)
    by_file, by_name = graph.index()
    if path_glob:
        titles = [title for path, inside in by_file.items() if fnmatch.fnmatchcase(path, path_glob) for title in inside]
    elif not set("*?[") & set(pattern):
        return sorted(by_name.get(pattern, ()))
    else:
        titles = [title for inside in by_file.values() for title in inside]
    if pattern == "*":
        return sorted(titles)
    match = re.compile(fnmatch.translate(pattern)).match
    return sorted(title for title in titles if match(graph.functions[title].name) or match(title))


@dataclass
class TaskResult:
    worst: int
    path: list[tuple[str, int]]
    recursion: list[list[str]]
    pointer_cycles: int
    dynamic: list[str]
    unknown: list[str]
    unresolved_indirect: int
    no_rule: list[str]  # functions whose pointer call no rule covers


class IndirectRule(NamedTuple):
    callers: frozenset[str] | None  # None reaches from any pointer call
    targets: list[str]
    exact: bool = False  # the targets are every value the pointer can hold
    called_by: frozenset[str] | None = None  # only when one of these made the call
    under: frozenset[str] | None = None  # only below one of these on the path


def indirect_rules(graph: Graph, specs: list) -> list[IndirectRule]:
    """A plain pattern is a target any pointer call may reach. An object
    `{"from": [...], "to": [...]}` limits its targets to pointer calls made by
    the matching callers, so a library's own callbacks stay out of our paths.
    `"exact": true` marks a closed set, a pointer read from a constant table,
    whose calls do not use up `indirect_depth`. `"called_by": [...]` is for a
    caller that fills in the pointer itself, as snprintf does. Its targets then
    replace every other rule. `"under": [...]` does the same for the calls made
    anywhere below a function, as a print that only reaches the console."""
    rules: list[IndirectRule] = []
    loose: set[str] = set()
    for spec in specs:
        if isinstance(spec, str):
            loose.update(pattern_matches(graph, spec))
            continue
        callers = frozenset(title for pattern in spec["from"] for title in pattern_matches(graph, pattern))
        targets = sorted({title for pattern in spec["to"] for title in pattern_matches(graph, pattern)})
        limits = [frozenset(title for pattern in spec[key] for title in pattern_matches(graph, pattern))
                  if key in spec else None for key in ("called_by", "under")]
        rules.append(IndirectRule(callers, targets, bool(spec.get("exact", False)), *limits))
    if loose:
        rules.insert(0, IndirectRule(None, sorted(loose)))
    return rules


def called_by_findings(graph: Graph, specs: list) -> list[str]:
    """A function a `called_by` rule names must load a target of the rule, and
    nothing another rule gives the same call."""
    findings = []
    others = {title for spec in specs if isinstance(spec, dict) and "called_by" not in spec
              for pattern in spec["to"] for title in pattern_matches(graph, pattern)}
    for spec in specs:
        if isinstance(spec, str) or "called_by" not in spec:
            continue
        targets = {title for pattern in spec["to"] for title in pattern_matches(graph, pattern)}
        for title in sorted({title for pattern in spec["called_by"] for title in pattern_matches(graph, pattern)}):
            loads = {graph.aliases.get(name, name) for name in graph.functions[title].loads}
            if not loads & targets or loads & (others - targets):
                findings.append(f"{title} does not fill in {' or '.join(spec['to'])}, so the called_by rule is wrong")
    return findings


def unmatched_findings(graph: Graph, spec: dict, budgets: dict) -> list[str]:
    """Every pattern of a rule must match a function. A renamed or inlined
    function drops its frames from the task (`supervise_worker` left
    esp_timer, #297). A shared rule can name a part this image lacks,
    `unmatched` lists those."""
    where, absent = absent_patterns(graph, spec, budgets)
    findings = [f"{key} has no reason for {', '.join(rule['from'])}" for key in ("no_target", "impossible")
                for rule in budgets.get(key, []) if not rule["reason"].strip()]
    listed = set(spec.get("unmatched", []))
    for rule in budgets.get("impossible", []):
        for source in set(rule["from"]) - absent:
            if not skipped_calls(graph, [{"from": [source], "to": rule["to"]}]):
                findings.append(f"impossible: {source} does not call {' or '.join(rule['to'])}, drop the entry")
    return (findings + [f"{where[pattern]}: the rule pattern {pattern} matches nothing"
                        for pattern in sorted(absent - listed)]
            + [f"{pattern} is listed as unmatched but " + ("matches" if pattern in where else "no rule has it")
               for pattern in sorted(listed - absent)])


def absent_patterns(graph: Graph, spec: dict, budgets: dict) -> tuple[dict[str, str], set[str]]:
    """Every pattern of the rules with the task that brought it, and those that
    match no function of this image."""
    where: dict[str, str] = {}
    for task_name, image_task in spec["tasks"].items():
        task = budgets["tasks"][task_name]
        for rule in budgets.get("shared_indirect", []) + task.get("indirect", []) + image_task.get("indirect", []):
            for pattern in [rule] if isinstance(rule, str) else (
                    rule["from"] + rule["to"] + rule.get("called_by", []) + rule.get("under", [])):
                where.setdefault(pattern, task_name)
    for key in ("no_target", "impossible"):
        for rule in budgets.get(key, []):
            for pattern in rule["from"] + rule.get("under", []):
                where.setdefault(pattern, key)
    return where, {pattern for pattern in where if not pattern_matches(graph, pattern)}


def skipped_calls(graph: Graph, specs: list[dict]) -> set[tuple[str, str]]:
    """The calls a task's `skip` rules leave out, such as an error log a small
    SDK stack never had room for. The report prints the figure with them too."""
    return {(caller, target) for spec in specs
            for source in spec["from"] for caller in pattern_matches(graph, source)
            for target in graph.functions[caller].calls
            if any(fnmatch.fnmatchcase(target.rsplit(":", 1)[-1], pattern) for pattern in spec["to"])}


Below = tuple[frozenset[str], set[tuple[str, str]]]


def skipped_below(graph: Graph, specs: list[dict]) -> list[Below]:
    """The calls that cannot happen below the functions in `under`."""
    return [(frozenset(title for pattern in spec["under"] for title in pattern_matches(graph, pattern)),
             skipped_calls(graph, [spec])) for spec in specs if "under" in spec]


def loaded_functions(graph: Graph, listing: str, redecode: Redecode | None = None,
                     callers: set[str] | None = None) -> dict[str, set[str]]:
    """The functions whose address the code of each function loads, by symbol.
    With `redecode` it reads the code of `callers` in step, as in_step() does
    for a prebuilt function. The listing alone showed a load that is not there,
    of esp_wifi_scan_get_ap_records in start_links on CoreS3 for #328, decoded
    from the padding after a jump (2026-12-23)."""
    titles: dict[str, set[str]] = {}
    for title in graph.functions:
        titles.setdefault(title.rsplit(":", 1)[-1], set()).add(title)
    code: list[tuple[str, int, list[str]]] = []
    for line in listing.splitlines():
        if match := FUNC_RE.match(line):
            code.append((match.group(2), int(match.group(1), 16), []))
        elif code:
            code[-1][2].append(line)
    held: dict[str, set[str]] = {}
    for name, entry, lines in code:
        if redecode is not None and callers is not None and name in callers:
            listed = instructions("\n".join(lines))
            step = in_step(entry, listed, redecode)
            # Code only a jump table reaches stays as listed.
            rest = [] if step.complete else [item for item in listed if item[0] in step.following]
            lines = [line for _, _, line in [*step.code.values(), *rest]]
        for line in lines:
            if match := LITERAL_RE.search(line):
                held.setdefault(name, set()).update(titles.get(match.group(2), ()))
    return held


def dispatch_rule(graph: Graph, task_name: str, spec: dict, symbols: Symbols,
                  loaded: dict[str, set[str]] | None = None) -> tuple[IndirectRule, list[str]]:
    """A task that runs what others hand it, such as ipc0 with esp_ipc_call or
    the event loop with the handlers. Every linked function that calls
    `through` names what it sends, so a new caller fails here instead of
    staying an unresolved pointer. A function whose address the caller loads
    and does not call is sent too, unless `elsewhere` lists it. One that sits
    in a constant table is not seen there, so the caller has to name it."""
    targets: set[str] = set()
    findings = []
    seen = False
    through = set(spec["through"]).union(*(pattern_matches(graph, pattern) for pattern in spec["through"]))
    named: dict[str, list[str]] = {}
    apart: dict[str, set[str]] = {}
    for pattern, sent in spec["callers"].items():
        for title in {pattern, *pattern_matches(graph, pattern)}:
            named.setdefault(title.rsplit(":", 1)[-1], []).extend(sent)
    for pattern, given in spec.get("elsewhere", {}).items():
        for title in {pattern, *pattern_matches(graph, pattern)}:
            apart.setdefault(title.rsplit(":", 1)[-1], set()).update(given)
    for title, function in sorted(graph.functions.items()):
        name = title.rsplit(":", 1)[-1]
        if title in through or name in through or name not in symbols or not function.calls & through:
            continue
        seen = True
        if name not in named:
            findings.append(f"{task_name}: {display(function)} sends a function to this task, list it in callers")
            continue
        if not named[name]:
            findings.append(f"{task_name}: {display(function).split(" [")[0]} names no function, list what it sends in callers")
        held = (loaded or {}).get(name, set())
        for pattern in sorted(apart.get(name, set())):
            if not held & set(pattern_matches(graph, pattern)):
                findings.append(f"{task_name}: {name} does not load {pattern}, drop it from elsewhere")
        # The listing knows a function by symbol only. Two files can hold one of
        # that name, and one address can have two names, as free and cfree do.
        known = {title for pattern in [*named[name], *apart.get(name, set())] for title in pattern_matches(graph, pattern)}
        known |= function.calls | {graph.aliases.get(target, target) for target in function.calls} | through
        places = {address for title in known for address, _ in symbols.get(title.rsplit(":", 1)[-1], ())}
        for other in sorted(held - known):
            if any(address in places for address, _ in symbols.get(other.rsplit(":", 1)[-1], ())):
                continue
            findings.append(f"{task_name}: {display(function)} also hands over {display(graph.functions[other])}, "
                            "list it in callers")
        for pattern in named[name]:
            matched = pattern_matches(graph, pattern)
            targets.update(matched)
            if not matched:
                findings.append(f"{task_name}: {name} sends {pattern}, which matches nothing")
    if not seen:
        findings.append(f"{task_name}: nothing calls {' or '.join(spec['through'])}, update the dispatch rule")
    callers = frozenset(title for pattern in spec["from"] for title in pattern_matches(graph, pattern))
    if not callers:
        findings.append(f"{task_name}: {' or '.join(spec['from'])} matches nothing, update the dispatch rule")
    return IndirectRule(callers, sorted(targets), True), findings


# A function and the `under` rules that hold where it is called.
Place = tuple[str, tuple[int, ...]]
Call = tuple[Place, int, int | None]
Key = tuple[Place, int, int | None, frozenset[Place]]


def strong_groups(nodes: set[Place], calls: dict[Place, set[Place]]) -> list[set[Place]]:
    """The groups of functions that can all reach each other (Tarjan)."""
    order: dict[Place, int] = {}
    low: dict[Place, int] = {}
    stack: list[Place] = []
    inside: set[Place] = set()
    groups: list[set[Place]] = []
    for root in sorted(nodes):
        if root in order:
            continue
        work = [(root, iter(sorted(calls[root] & nodes)))]
        order[root] = low[root] = len(order)
        stack.append(root)
        inside.add(root)
        while work:
            name, rest = work[-1]
            for target in rest:
                if target not in order:
                    order[target] = low[target] = len(order)
                    stack.append(target)
                    inside.add(target)
                    work.append((target, iter(sorted(calls[target] & nodes))))
                    break
                if target in inside:
                    low[name] = min(low[name], order[target])
            else:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[name])
                if low[name] == order[name]:
                    group = set()
                    while name not in group:
                        group.add(stack.pop())
                    inside -= group
                    groups.append(group)
    return groups


# Cycles left in a group this small are cheap to walk.
SMALL_GROUP = 6
HUB_LEAVES = 0.5


def cycle_hubs(calls: dict[Place, set[Place]]) -> tuple[dict[Place, int], frozenset[Place]]:
    """The group each function is in, and the functions most cycles run
    through, such as `esp_log`, which prints through locks and an allocation
    that can log. `analyse` keeps the hubs on the path in its memo key."""
    group_of: dict[Place, int] = {}
    hubs: set[Place] = set()
    pending = []
    for number, group in enumerate(strong_groups(set(calls), calls)):
        group_of.update(dict.fromkeys(group, number))
        pending.append(group)
    while pending:
        group = pending.pop()
        if len(group) <= SMALL_GROUP:
            continue
        # The one that leaves the smallest group behind. Only a function with
        # several callers in the group can join cycles.
        callers = {name: 0 for name in group}
        for name in group:
            for target in calls[name] & group:
                callers[target] += 1
        joined = [name for name in sorted(group) if callers[name] > 1] or sorted(group)
        hub = min(joined, key=lambda name: max(map(len, strong_groups(group - {name}, calls))))
        rest = strong_groups(group - {hub}, calls)
        # Each hub can double the results kept, so it has to break the group.
        if max(map(len, rest)) <= len(group) * HUB_LEAVES:
            hubs.add(hub)
            pending += rest
    return group_of, frozenset(hubs)


class Worst(NamedTuple):
    cost: int
    title: str
    heads: frozenset[Place]  # the functions above it where a cycle was cut
    below: Worst | None


def analyse(graph: Graph, entries: list[str], indirect: list[IndirectRule], depth: int,
            skip: set[tuple[str, str]] | None = None, below: Sequence[Below] = ()) -> TaskResult:
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 20000))
    # A key is a function and the pointer calls already taken on the path to
    # it. Without the cap every hook could reach every other hook and the
    # worst case would be a chain no event loop can run.
    # The third part is the called_by rule its caller brought, the last one the
    # cycle hubs on the path that it can call again.
    pinned = [(index, rule) for index, rule in enumerate(indirect) if rule.called_by is not None]
    # The rules, then the calls to leave out, that hold below a function.
    limited = [rule.under or frozenset() for rule in indirect] + [under for under, _ in below]
    starts = {title: frozenset(index for index, under in enumerate(limited) if title in under)
              for title in frozenset().union(*limited)}

    def key_for(caller: str, target: str, level: int, held: tuple[int, ...] = ()) -> Call:
        pin = next((index for index, rule in pinned if caller in rule.called_by and target in rule.callers), None)
        return (target, tuple(sorted({*held, *starts.get(target, ())}))), level, pin

    # A result cut short where a cycle closed above the function depends on
    # the path that reached it. It keeps the cycle heads it was cut at and is
    # reused only while all of them are on the path again, which cuts the
    # same cycles. Each function keeps one result per set of heads. A complete
    # result reused inside a cycle can count a frame twice, which errs high.
    memo: dict[Key, dict[frozenset[Place], Worst]] = {}
    on_stack: list[Key] = []
    on_stack_places: set[Place] = set()
    cycles: dict[frozenset[str], list[str]] = {}
    pointer_cycles: set[frozenset[str]] = set()
    dynamic: set[str] = set()
    unknown: set[str] = set()
    unresolved: set[str] = set()
    no_rule: set[str] = set()

    def callees(key: Call) -> list[Call]:
        (title, held), level, pin = key
        limits = [indirect[index] for index in held if index < len(indirect) and title in indirect[index].callers]
        absent = [below[index - len(indirect)][1] for index in held if index >= len(indirect)]
        function = graph.functions[title]
        out = []
        for target in sorted(function.calls):
            if skip and (title, target) in skip or any((title, target) in pairs for pairs in absent):
                continue
            out.append(key_for(title, graph.resolve(target), level, held))
            # A windowed call needs an `entry`, or a jump to a function with one.
            called = graph.functions[out[-1][0][0]]
            if called.source == "assembler" and target not in function.windowless and not called.windowless:
                unknown.add(called.name)
        if function.indirect and pin is not None:
            out += [key_for(title, target, level, held) for target in indirect[pin].targets]
        elif function.indirect and limits:
            targets = sorted({target for rule in limits for target in rule.targets})
            out += [key_for(title, target, level, held) for target in targets]
        elif function.indirect:
            exact: set[str] = set()
            counted: set[str] = set()
            for rule in indirect:
                if rule.called_by is None and rule.under is None and (rule.callers is None or title in rule.callers):
                    (exact if rule.exact else counted).update(rule.targets)
            # An exact target keeps the level, the pointer comes from a
            # reviewed constant table and cannot start a longer hook chain.
            out += [key_for(title, target, level, held) for target in sorted(exact)]
            counted -= exact
            if counted and level < depth:
                out += [key_for(title, target, level + 1, held) for target in sorted(counted)]
            elif counted or not exact:
                unresolved.add(title)
                if not counted:
                    no_rule.add(title)
        return out

    calls: dict[Place, set[Place]] = {}
    children: dict[Call, list[Call]] = {}
    pending: list[Call] = [key_for("", entry, 0) for entry in entries]
    while pending:
        step = pending.pop()
        if step not in children:
            children[step] = callees(step)
            calls.setdefault(step[0], set()).update(child[0] for child in children[step])
            pending += children[step]
    group_of, hubs = cycle_hubs(calls)

    def visit(key: Key) -> Worst:
        known = memo.setdefault(key, {})
        for heads_before, result in known.items():
            if heads_before <= on_stack_places:
                return result
        function = graph.functions[key[0][0]]
        if function.source == "unknown":
            unknown.add(function.name)
        if function.qualifier.startswith("dynamic"):
            dynamic.add(f"{display(function)} ({function.qualifier}, {function.frame} B)")
        on_stack.append(key)
        on_stack_places.add(key[0])
        best: Worst | None = None
        heads: set[Place] = set()
        active = key[-1] | {key[0]} if key[0] in hubs else key[-1]
        for following in children[key[:-1]]:
            same_group = group_of[following[0]] == group_of[key[0]]
            child: Key = (*following, active if same_group else frozenset())
            # A function already on the path closes a cycle. Direct recursion
            # is listed. A cycle closed through a pointer call is usually the
            # pattern over-approximation (a library calling back into itself
            # through a hook), so it is only counted.
            if child[0] in on_stack_places:
                start = next(i for i, item in enumerate(on_stack) if item[0] == child[0])
                if child[0] not in active:
                    heads.add(child[0])
                names = sorted({display(graph.functions[place[0]]) for place, *_ in on_stack[start:]})
                if on_stack[start][:2] == child[:2]:
                    cycles.setdefault(frozenset(names), names)
                else:
                    pointer_cycles.add(frozenset(names))
                continue
            worst = visit(child)
            heads |= worst.heads
            if worst.cost > (best.cost if best else 0):
                best = worst
        on_stack.pop()
        on_stack_places.discard(key[0])
        heads.discard(key[0])
        result = Worst(function.frame + (best.cost if best else 0), key[0][0], frozenset(heads), best)
        known[result.heads] = result
        return result

    start: Worst | None = None
    for entry in entries:
        result = visit((*key_for("", entry, 0), frozenset()))
        if start is None or result.cost > start.cost:
            start = result
    path = []
    step = start
    while step is not None:
        function = graph.functions[step.title]
        path.append((display(function), function.frame))
        step = step.below
    return TaskResult(start.cost if start else 0, path, sorted(cycles.values()), len(pointer_cycles), sorted(dynamic), sorted(unknown),
                      len(unresolved), sorted(no_rule))


def display(function: Function) -> str:
    name = function.name
    if function.location:
        name += f" [{function.location.rsplit(':', 1)[0]}]"
    return name


def elf_sections(path: Path) -> dict[str, int]:
    data = path.read_bytes()
    if data[:6] != b"\x7fELF\x01\x01":
        raise BudgetError(f"{path} is not a 32-bit little-endian ELF")
    offset = struct.unpack_from("<I", data, 0x20)[0]
    size, count, names_index = struct.unpack_from("<HHH", data, 0x2E)
    headers = [struct.unpack_from("<10I", data, offset + index * size) for index in range(count)]
    names = headers[names_index][4]
    sections = {}
    for header in headers:
        if header[2] & 2 and header[5]:  # SHF_ALLOC and not empty
            start = names + header[0]
            sections[data[start:data.index(b"\0", start)].decode()] = header[5]
    return sections


def elf_word(path: Path) -> Word:
    """Reads the words of the sections the image holds."""
    data = path.read_bytes()
    offset = struct.unpack_from("<I", data, 0x20)[0]
    size, count = struct.unpack_from("<HH", data, 0x2E)
    headers = [struct.unpack_from("<10I", data, offset + index * size) for index in range(count)]
    held = [(header[3], header[5], header[4]) for header in headers if header[1] == 1 and header[2] & 2]

    def word(address: int) -> int | None:
        return next((struct.unpack_from("<I", data, at + address - start)[0] for start, length, at in held
                     if start <= address <= start + length - 4), None)

    return word


def elf_symbols(path: Path) -> Symbols:
    data = path.read_bytes()
    offset = struct.unpack_from("<I", data, 0x20)[0]
    size, count = struct.unpack_from("<HH", data, 0x2E)
    headers = [struct.unpack_from("<10I", data, offset + index * size) for index in range(count)]
    symbols: Symbols = {}
    for header in headers:
        if header[1] != 2:  # SHT_SYMTAB
            continue
        strings = headers[header[6]][4]
        for at in range(header[4], header[4] + header[5], 16):
            name, value, _, info, _, section = struct.unpack_from("<IIIBBH", data, at)
            if not name or not section or info & 15 in (3, 4):  # undefined, a section or a file
                continue
            start = strings + name
            symbols.setdefault(data[start:data.index(b"\0", start)].decode(), []).append(
                (value, {0: "local", 2: "weak"}.get(info >> 4, "global")))
    return symbols


def rom_elf(build: Path, objdump: Path) -> Path | None:
    """The ROM ELF of the pinned SDK tools, next to the compiler that built the image."""
    description = json.loads((build / "project_description.json").read_text())
    if "idf_path" not in description:
        return None
    tools = json.loads((Path(description["idf_path"]) / "tools" / "tools.json").read_text())["tools"]
    version = next(item["name"] for tool in tools if tool["name"] == "esp-rom-elfs"
                   for item in tool["versions"] if item["status"] == "recommended")
    for parent in objdump.parents:
        if (found := parent / "esp-rom-elfs" / version / f"{description['target']}_rev0_rom.elf").is_file():
            return found
    raise BudgetError(f"the ROM ELF of esp-rom-elfs {version} is missing, run pixi run idf-setup")


def sdkconfig(build: Path) -> dict[str, str]:
    values = {}
    for line in (build / "sdkconfig").read_text().splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value.strip('"')
    return values


def disassemble(tool: Path, elf: Path, start: int | None = None, stop: int | None = None) -> str:
    """`objdump -d` of the image, or of one address range with the same flags."""
    command = [str(tool), "-d", "--no-show-raw-insn"]
    if start is not None and stop is not None:
        command += [f"--start-address=0x{start:x}", f"--stop-address=0x{stop:x}"]
    return subprocess.run(command + [str(elf)], check=True, capture_output=True, text=True).stdout


def objdump_path(build: Path) -> Path | None:
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text().splitlines():
            if line.startswith("CMAKE_OBJDUMP:FILEPATH="):
                tool = Path(line.split("=", 1)[1])
                return tool if tool.is_file() else None
    return None


@dataclass
class ImageReport:
    name: str
    tasks: dict[str, dict]
    sections: dict[str, int]
    stack_memory: list[str] = field(default_factory=list)
    stack_memory_checked: bool = True
    task_sites: list[str] = field(default_factory=list)
    scrubs: list[str] = field(default_factory=list)
    scrub_findings: list[str] = field(default_factory=list)
    rule_findings: list[str] = field(default_factory=list)
    linked: frozenset[str] = frozenset()
    tls_bytes: int = 0
    excused: dict[str, frozenset[str]] = field(default_factory=dict)  # what each no_target pattern matches
    absent: list[str] = field(default_factory=list)  # rule patterns that match nothing here


TLS_PART = "thread local data"


def reserve_bytes(policy: dict) -> int:
    reserve = int(policy["reserve_bytes"])
    if parts := policy.get("reserve_parts"):
        total = sum(part["bytes"] for part in parts)
        if total != reserve:
            raise BudgetError(f"the reserve parts add up to {total} B, reserve_bytes is {reserve} B")
    return reserve


# NVS and SPI flash writes disable the cache, so a task that writes NVS must
# run on an internal RAM stack. xTaskCreate always allocates its stack from
# internal RAM. CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY (an ESP-IDF default
# with PSRAM) only lets the calls below take a PSRAM stack, so any of them in
# repo firmware fails the check until it is reviewed. Comments are skipped.
# There is no allowlist, so a reviewed internal RAM static task means
# extending this check rather than silencing it.
EXTERNAL_STACK_CONFIG = "CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY"
EXTERNAL_STACK_RE = re.compile(r"\b(xTaskCreateWithCaps|xTaskCreatePinnedToCoreWithCaps|xTaskCreateStatic"
                               r"|xTaskCreateStaticPinnedToCore|xTaskCreateRestrictedStatic)\s*\(")
# xTaskCreate(entry, "name", stack, ...). The stack is a constant expression
# or a member whose single default the scan finds in the same sources. Every
# other xTaskCreate* call (a lambda entry, a name in a variable, a Static or
# WithCaps variant, a call split by a macro) is kept as an unparsed site and
# fails in any image that links its file, so the scan fails closed.
TASK_TOKEN_RE = re.compile(r"\bxTaskCreate\w*\s*\(")
TASK_CREATE_RE = re.compile(r'\bxTaskCreate(?:PinnedToCore)?\s*\(\s*([A-Za-z_]\w*)\s*,\s*"([^"]*)"\s*,\s*([^,]+?)\s*,')
CONSTANT_RE = re.compile(r"^[0-9\s*+()]+$")
# Comments, literals, identifiers and numbers in one pass, so none hides
# another. A raw string R"d(...)d" ends only at its own delimiter. Identifiers
# and preprocessing numbers are matched whole and kept, so a quote inside a
# number such as 4'096 is a digit separator, and a quote right after any word
# (a keyword as in case'"', or an encoding prefix as in L'"') opens a
# character literal. Line splices come before comments in C, so a line
# comment ending in a backslash goes on over the next line.
LEXEME_RE = re.compile(r'(?P<raw>(?<!\w)(?:u8|[uUL])?R"(?P<delim>[^()\\\s"]{0,16})\(.*?\)(?P=delim)")'
                       r"|(?P<word>\.?\d(?:[eEpP][+-]|'\w|[\w.])*|[A-Za-z_]\w*)"
                       r'|(?P<string>"(?:\\.|[^"\\\n])*")'
                       r"|(?P<char>'(?:\\.|[^'\\\n])*')"
                       r"|(?P<comment>//(?:\\\r?\n|[^\n])*|/\*.*?\*/)", re.S)
# A conditional directive opens, continues or closes a group of branches.
DIRECTIVE_RE = re.compile(r"[ \t]*#[ \t]*(if|ifdef|ifndef|elif|elifdef|elifndef|else|endif)\b")
SOURCE_SKIP = {"build", "managed_components", "vendor"}


@dataclass
class TaskSite:
    where: str  # path:line
    path: str
    entry: str
    name: str
    stack: int | None
    stack_text: str
    parsed: bool = True
    # The (group, branch) pairs of every #if around the call, see conditional_branches.
    branches: tuple[tuple[str, int], ...] = ()


@dataclass
class SourceScan:
    external: list[str] = field(default_factory=list)
    sites: list[TaskSite] = field(default_factory=list)


def strip_comments(text: str) -> str:
    """Blank out comments and keep string literals and line numbers."""
    def blank(match: re.Match) -> str:
        token = match.group(0)
        return re.sub(r"[^\n]", " ", token) if match.group("comment") else token
    return LEXEME_RE.sub(blank, text)


def blank_literals(text: str) -> str:
    """Blank the inside of string and character literals, keeping any prefix,
    the quotes, the length and line numbers, so call names in log text are not
    calls."""
    def blank(match: re.Match) -> str:
        token = match.group(0)
        if not (match.group("raw") or match.group("string") or match.group("char")):
            return token
        start = min(i for i in (token.find('"'), token.find("'")) if i >= 0) + 1
        return token[:start] + re.sub(r"[^\n]", " ", token[start:-1]) + token[-1]
    return LEXEME_RE.sub(blank, text)


def conditional_branches(code: str, path: str) -> list[tuple[tuple[str, int], ...]]:
    """For each line, the `#if` groups it sits in, outermost first, as (group,
    branch) pairs. A group is named by the path and line of its `#if`, and
    each `#elif` or `#else` moves to the next branch. Comments and literals
    must already be blank, so a directive in a raw string is not one. The
    conditions are never evaluated, so every branch is scanned."""
    stack: list[tuple[str, int]] = []
    lines = []
    continued = False
    for number, line in enumerate(code.split("\n"), 1):
        directive = None if continued else DIRECTIVE_RE.match(line)
        continued = line.rstrip().endswith("\\")
        if directive and directive.group(1).startswith("if"):
            stack.append((f"{path}:{number}", 0))
        elif directive and directive.group(1) == "endif":
            stack = stack[:-1]
        elif directive and stack:
            stack[-1] = (stack[-1][0], stack[-1][1] + 1)
        lines.append(tuple(stack))
    return lines


def exclusive(a: TaskSite, b: TaskSite) -> bool:
    """True when the two sites sit in different branches of one `#if` group,
    so at most one of them is compiled."""
    branches = dict(a.branches)
    return any(group in branches and branches[group] != branch for group, branch in b.branches)


def constant(text: str) -> int | None:
    """Digits, spaces, `*`, `+` and parentheses only, such as `16 * 1024`."""
    def value(node: ast.expr) -> int:
        if isinstance(node, ast.Constant) and type(node.value) is int:
            return node.value
        if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Mult, ast.Add)):
            left, right = value(node.left), value(node.right)
            return left * right if isinstance(node.op, ast.Mult) else left + right
        raise ValueError(ast.dump(node))

    if not CONSTANT_RE.match(text.strip()):
        return None
    try:
        return value(ast.parse(text.strip(), mode="eval").body)
    except (SyntaxError, ValueError):
        return None


def scan_sources(root: Path) -> SourceScan:
    texts = {}
    for path in sorted((root / "firmware").rglob("*")):
        relative = path.relative_to(root)
        if path.suffix in {".c", ".cc", ".cpp", ".h", ".hpp"} and not SOURCE_SKIP & set(relative.parts):
            texts[relative.as_posix()] = strip_comments(path.read_text(errors="replace"))
    scan = SourceScan()
    for name, text in texts.items():
        # Calls are found in code only. The literal text at the same offsets
        # still gives the task name.
        code = blank_literals(text)
        branches = conditional_branches(code, name)
        for match in EXTERNAL_STACK_RE.finditer(code):
            scan.external.append(f"{name}:{text.count(chr(10), 0, match.start()) + 1}")
        for token in TASK_TOKEN_RE.finditer(code):
            line = text.count(chr(10), 0, token.start()) + 1
            where = f"{name}:{line}"
            if not (match := TASK_CREATE_RE.match(text, token.start())):
                call = " ".join(text[token.start():token.start() + 80].split(";")[0].split())
                scan.sites.append(TaskSite(where, name, "", "", None, call, parsed=False,
                                           branches=branches[line - 1]))
                continue
            entry, task, stack_text = match.groups()
            scan.sites.append(TaskSite(where, name, entry, task, constant(stack_text), " ".join(stack_text.split()),
                                       branches=branches[line - 1]))
    for site in scan.sites:
        if site.stack is None and (words := re.findall(r"[A-Za-z_]\w*", site.stack_text)):
            member = re.compile(rf"\b{words[-1]}\s*(?:=|\{{)\s*([0-9\s*+()]+?)\s*[;}},]")
            values = {constant(match.group(1)) for text in texts.values() for match in member.finditer(text)}
            site.stack = values.pop() if len(values) == 1 else None
    return scan


def external_stack_sources(root: Path) -> list[str]:
    return scan_sources(root).external


def stack_memory_findings(config: dict[str, str], sources: list[str]) -> list[str]:
    if config.get(EXTERNAL_STACK_CONFIG) != "y":
        return []  # A PSRAM stack buffer would fail at task creation instead.
    return [f"{where} creates a task with a caller-chosen stack, check it is internal RAM" for where in sources]


def task_site_findings(graph: Graph, spec: dict, budgets: dict, sites: list[TaskSite]) -> list[str]:
    """Every xTaskCreate in a file this image links names a tracked task, and
    its stack in source matches the copied `stack_bytes`, so neither can
    drift. A file counts as linked when any of its functions is in the graph,
    whatever file the entry lives in."""
    linked_files = {function.location.split(":", 1)[0] for function in graph.functions.values()
                    if function.location}

    names = {task_name: image_task.get("task_name", budgets["tasks"][task_name].get("task_name", task_name))
             for task_name, image_task in spec["tasks"].items()}
    here = [site for site in sites if site.path in linked_files]
    findings = []
    for site in here:
        if not site.parsed:
            findings.append(f"{site.where} creates a task the scan cannot parse ({site.stack_text}). "
                            'Use xTaskCreate(entry, "literal name", stack, ...) with a named entry')
            continue
        tracked = [task_name for task_name, name in names.items() if name == site.name]
        if not tracked:
            findings.append(f'{site.where} creates task "{site.name}", which no task in this image tracks. '
                            "Add it to tools/stack_budget.json")
            continue
        copied = spec["tasks"][tracked[0]].get("stack_bytes")
        if site.stack is None:
            findings.append(f'{site.where} creates "{site.name}" with a stack the scan cannot read '
                            f"({site.stack_text}). Use a constant or a member with one default")
        elif copied != site.stack:
            findings.append(f"{tracked[0]} stack_bytes {copied} does not match the {site.stack} B "
                            f"stack at {site.where}")
    # One creation site per tracked name. A second copy takes its own stack
    # from the heap, which no budget here counts. Sites in different branches
    # of one #if group are alternatives, so only a pair that can be compiled
    # together counts. Keys that share a task name report it once.
    for name in sorted(set(names.values())):
        copies = [site for site in here if site.parsed and site.name == name]
        if any(not exclusive(a, b) for i, a in enumerate(copies) for b in copies[i + 1:]):
            findings.append(f'task "{name}" is created at {len(copies)} sites '
                            f'({", ".join(site.where for site in copies)}). Keep one creation site per tracked task')
    created = {site.name for site in here}
    for task_name, image_task in spec["tasks"].items():
        if "stack_bytes" in image_task and names[task_name] not in created:
            findings.append(f'{task_name} has stack_bytes but this image creates no task "{names[task_name]}"')
    return findings


def scrub_check(graph: Graph, task_name: str, scrub: dict, indirect: list[IndirectRule], depth: int,
                never: set[tuple[str, str]] | None = None, below: Sequence[Below] = ()) -> tuple[str | None, list[str]]:
    """A summary line, and a finding for each way the scrub fails to cover."""
    titles = pattern_matches(graph, scrub["function"])
    if len(titles) != 1:
        return None, [f"{task_name}: the scrub pattern {scrub['function']} matches {len(titles)} functions, "
                      "it must match one"]
    frame = graph.functions[titles[0]].frame
    margin = int(scrub.get("margin_bytes", 0))
    findings, deepest = [], 0
    for pattern in scrub["covers"]:
        covered = pattern_matches(graph, pattern)
        if not covered:
            findings.append(f"{task_name}: the scrub cover {pattern} matches nothing, update the pattern "
                            "if the function was renamed or inlined")
            continue
        worst = analyse(graph, covered, indirect, depth, never, below).worst
        deepest = max(deepest, worst)
        if worst + margin > frame:
            findings.append(f"{task_name}: {pattern} uses {worst} B below its caller, past the {frame} B "
                            f"scrub frame less its {margin} B margin")
    return (f"{task_name} scrub frame {frame} B covers {deepest} B with {margin} B margin", findings)


def measure_image(name: str, spec: dict, budgets: dict, require_objdump: bool,
                  scan: SourceScan | None = None) -> ImageReport:
    build = ROOT / spec["build"]
    description = build / "project_description.json"
    if not description.is_file():
        raise BudgetError(f"{name}: no build in {spec['build']}, run the board build first")
    elf = build / json.loads(description.read_text())["app_elf"]
    ci_files = sorted(build.rglob("*.ci"))
    if not ci_files:
        raise BudgetError(f"{name}: no .ci call graphs in {spec['build']}, rebuild with os_enable_stack_usage()")
    graph = load_ci(ci_files)
    symbols = elf_symbols(elf)
    listing = ""
    loaded: dict[str, set[str]] = {}
    tool = objdump_path(build)
    if tool is None:
        if require_objdump:
            raise BudgetError(f"{name}: the toolchain objdump named in CMakeCache.txt is missing")
        print(f"warning: {name}: no objdump, prebuilt library frames count as zero", file=sys.stderr)
    else:
        with tempfile.TemporaryDirectory() as raw:
            plain = Path(raw) / "plain.elf"

            def unmarked() -> str:
                objcopy = tool.with_name(tool.name.replace("objdump", "objcopy"))
                subprocess.run([str(objcopy), "--remove-section=.xt.prop", str(elf), str(plain)], check=True,
                               capture_output=True)
                return disassemble(tool, plain)

            listing = decode_marked_data(disassemble(tool, elf), unmarked)
            source = plain if plain.is_file() else elf
            add_disassembly(graph, listing, lambda start, stop: disassemble(tool, source, start, stop), symbols,
                            frozenset(budgets.get("no_return", {})), elf_word(elf))
            place_prebuilt(graph, symbols, elf.with_suffix(".map"))
            no_return = no_return_findings(listing, list(budgets.get("no_return", {})),
                                           lambda start, stop: disassemble(tool, source, start, stop))
            rom_path = rom_elf(build, tool)
            rom = None if rom_path is None else Rom(
                disassemble(tool, rom_path), lambda start, stop: disassemble(tool, rom_path, start, stop))
            specs = [rule for holder in [{"indirect": budgets.get("shared_indirect", [])}, *budgets["tasks"].values(),
                                         *spec["tasks"].values()] for rule in holder.get("indirect", [])]
            link_symbols(graph, listing, symbols, rom, rom_targets(specs))
            through = {title for task_name in spec["tasks"] for rule in budgets["tasks"][task_name].get("dispatch", [])
                       for pattern in rule["through"] for title in {pattern, *pattern_matches(graph, pattern)}}
            callers = {title.rsplit(":", 1)[-1] for title, function in graph.functions.items() if function.calls & through}
            loaded = loaded_functions(graph, listing, lambda start, stop: disassemble(tool, source, start, stop), callers)
    config = sdkconfig(build)
    scan = scan or SourceScan()
    sites = task_site_findings(graph, spec, budgets, scan.sites)
    tasks = {}
    scrubs: list[str] = []
    scrub_findings: list[str] = []
    rule_findings = unmatched_findings(graph, spec, budgets)
    impossible = budgets.get("impossible", [])
    never = skipped_calls(graph, [rule for rule in impossible if "under" not in rule])
    below = skipped_below(graph, impossible)
    if tool is not None:
        rule_findings += no_return
    for task_name, image_task in spec["tasks"].items():
        task = budgets["tasks"][task_name]
        entries = [title for pattern in image_task.get("entry", task.get("entry", []))
                   for title in pattern_matches(graph, pattern)]
        if not entries:
            raise BudgetError(f"{name}: no function matches the {task_name} entry {task['entry']}")
        specs = budgets.get("shared_indirect", []) + task.get("indirect", []) + image_task.get("indirect", [])
        indirect = indirect_rules(graph, specs)
        rule_findings += [item for item in called_by_findings(graph, specs) if item not in rule_findings]
        for dispatch in task.get("dispatch", []):
            rule, findings = dispatch_rule(graph, task_name, dispatch, symbols, loaded)
            indirect.append(rule)
            rule_findings += findings
        depth = int(task.get("indirect_depth", 2))
        result = analyse(graph, entries, indirect, depth, never | skipped_calls(graph, task.get("skip", [])), below)
        if "scrub" in task:
            line, findings = scrub_check(graph, task_name, task["scrub"], indirect,
                                         int(task.get("indirect_depth", 2)), never, below)
            scrubs += [line] if line else []
            scrub_findings += findings
        stack = image_task.get("stack_bytes")
        if stack is None and "stack_sdkconfig" in task:
            stack = int(config.get(task["stack_sdkconfig"], "0")) or None
        tasks[task_name] = {"result": result, "stack": stack,
                            "uncovered": analyse(graph, entries, indirect, depth, never, below).worst
                            if "skip" in task else None,
                            "indirect_targets": len({target for rule in indirect for target in rule.targets})}
    sections = elf_sections(elf)
    return ImageReport(name, tasks, sections, stack_memory_findings(config, scan.external),
                       config.get(EXTERNAL_STACK_CONFIG) == "y", sites, scrubs, scrub_findings, rule_findings,
                       frozenset(symbols), tls_bytes(symbols),
                       {pattern: frozenset(pattern_matches(graph, pattern)) for rule in budgets.get("no_target", [])
                        for pattern in rule["from"]}, sorted(absent_patterns(graph, spec, budgets)[1]))


def tls_bytes(symbols: Symbols) -> int:
    """The thread local area FreeRTOS puts on each task stack, rounded as port.c does."""
    start, end = (exported(symbols, name) for name in ("_thread_local_data_start", "_thread_local_bss_end"))
    return (end[0] - start[0] + 15) // 16 * 16 if start and end else 0


def headroom(value: int, percent: float, step: int) -> int:
    return int(math.ceil(value * (1 + percent / 100) / step) * step)


def kib(value: int) -> str:
    return f"{value:,}"


def render(report: ImageReport, spec: dict, budgets: dict, show_path: bool) -> tuple[list[str], list[str]]:
    reserve = reserve_bytes(budgets["policy"])
    lines = [f"## {report.name}", "",
             "| Task | Stack | Static worst | Plus reserve | Margin | Budget | Flags |",
             "| --- | ---: | ---: | ---: | ---: | ---: | --- |"]
    failures = []
    for task_name, measured in report.tasks.items():
        result: TaskResult = measured["result"]
        stack = measured["stack"]
        budget = spec["tasks"][task_name].get("budget")
        flags = []
        if result.recursion:
            flags.append(f"recursion x{len(result.recursion)}")
        if result.pointer_cycles:
            flags.append(f"pointer cycle x{result.pointer_cycles}")
        if any("(dynamic,bounded" not in item for item in result.dynamic):
            flags.append("unbounded frame")
        elif result.dynamic:
            flags.append("bounded dynamic frame")
        if result.unresolved_indirect:
            flags.append(f"unresolved indirect x{result.unresolved_indirect}")
        with_reserve = result.worst + reserve
        margin = "" if stack is None else kib(stack - with_reserve)
        if stack is not None and with_reserve > stack:
            flags.append("OVER STACK")
            failures.append(f"{report.name} {task_name}: static worst {result.worst} B plus the "
                            f"{reserve} B reserve is past the {stack} B stack")
        if budget is None:
            flags.append("NO BUDGET")
            failures.append(f"{report.name} {task_name}: no budget")
        elif result.worst > budget:
            flags.append("OVER BUDGET")
            failures.append(f"{report.name} {task_name}: static worst {result.worst} B is past "
                            f"its budget {budget} B")
        lines.append(f"| {task_name} | {'' if stack is None else kib(stack)} | {kib(result.worst)} | "
                     f"{kib(with_reserve)} | {margin} | {'' if budget is None else kib(budget)} | "
                     f"{', '.join(flags)} |")
    for part in budgets["policy"].get("reserve_parts", []):
        if part["name"] == TLS_PART and report.tls_bytes > part["bytes"]:
            failures.append(f"{report.name}: {TLS_PART} takes {report.tls_bytes} B of each task stack, "
                            f"the reserve has {part['bytes']} B")
    for task_name, measured in report.tasks.items():
        for skipped in budgets["tasks"][task_name].get("skip", []) if measured["uncovered"] is not None else []:
            lines += ["", f"NOT COVERED in {task_name}. {skipped['reason']} With it the static worst is "
                          f"{kib(measured['uncovered'])} B."]
    # A function with no frame counts as zero. Only a name this image does not
    # link may do that, with its reason in `no_frame`.
    reasons = budgets.get("no_frame", {})
    moves = budgets.get("moves_stack", {})
    without: dict[str, list[str]] = {}
    for task_name, measured in report.tasks.items():
        for name in measured["result"].unknown:
            without.setdefault(name, []).append(task_name)
    for name, reached in sorted(without.items()):
        if name in reasons and name not in report.linked:
            lines += ["", f"No frame data, counted as zero. {name}, {reasons[name]}"]
        elif name in moves:
            lines += ["", f"Counted without a frame of its own. {name}, {moves[name]}"]
        else:
            failures.append(f"{report.name}: {name} has no frame data and would count as zero in "
                            f"{', '.join(reached)}")
    # A pointer call no rule covers counts as zero, so each has its reason.
    pointers: dict[str, list[str]] = {}
    for task_name, measured in report.tasks.items():
        for title in measured["result"].no_rule:
            pointers.setdefault(title, []).append(task_name)
    for title, reached in sorted(pointers.items()):
        name = title.split("/")[-1]
        reason = next((rule["reason"] for rule in budgets.get("no_target", [])
                       if any(title in report.excused.get(pattern, ()) for pattern in rule["from"])), None)
        if reason:
            lines += ["", f"Pointer call counted as zero. {name}, {reason}"]
        else:
            failures.append(f"{report.name}: {title} calls a pointer no rule covers and would count as zero in "
                            f"{', '.join(reached)}")
    if report.task_sites:
        failures += [f"{report.name} task source: {item}" for item in report.task_sites]
        lines += ["", *[f"Task source check failed. {item}." for item in report.task_sites]]
    else:
        lines += ["", "Task source check passed. Every xTaskCreate in a file this image links is tracked with its "
                  "stack size."]
    if report.rule_findings:
        failures += [f"{report.name} indirect rule: {item}" for item in report.rule_findings]
        lines += ["", *[f"Rule check failed. {item}." for item in report.rule_findings]]
    if report.scrub_findings:
        failures += [f"{report.name} scrub: {item}" for item in report.scrub_findings]
        lines += ["", *[f"Scrub check failed. {item}." for item in report.scrub_findings]]
    elif report.scrubs:
        lines += ["", *[f"Scrub check passed. {item}." for item in report.scrubs]]
    if report.stack_memory:
        failures += [f"{report.name} internal stack: {item}" for item in report.stack_memory]
        lines += ["", *[f"Internal stack check failed. {item}." for item in report.stack_memory]]
    elif report.stack_memory_checked:
        lines += ["", "Internal stack check passed. Repo firmware creates every task with xTaskCreate, so "
                      "every task stack (the NVS writers included) is internal RAM."]
    else:
        lines += ["", f"Internal stack check skipped. {EXTERNAL_STACK_CONFIG} is off in this image, so no "
                      "task stack can be in PSRAM."]
    lines += ["", "| Section | Bytes | Budget |", "| --- | ---: | ---: |"]
    for section, budget in spec.get("sections", {}).items():
        used = report.sections.get(section, 0)
        mark = ""
        if used > budget:
            mark = " OVER BUDGET"
            failures.append(f"{report.name} {section}: {used} B is past its budget {budget} B")
        lines.append(f"| {section} | {kib(used)} | {kib(budget)}{mark} |")
    for task_name, measured in report.tasks.items():
        result = measured["result"]
        details = []
        if show_path:
            details += [f"    {frame:>6}  {name}" for name, frame in result.path]
        details += [f"    recursion: {' -> '.join(cycle)}" for cycle in result.recursion]
        details += [f"    dynamic frame: {item}" for item in result.dynamic]
        if details:
            lines += ["", f"{task_name}, {measured['indirect_targets']} indirect targets, "
                          f"{len(result.path)} frames deep", "", "```", *details, "```"]
    return lines, failures


def write_budgets(path: Path, budgets: dict, reports: list[ImageReport]) -> None:
    policy = budgets["policy"]
    reserve = reserve_bytes(policy)
    for report in reports:
        spec = budgets["images"][report.name]
        for task_name, measured in report.tasks.items():
            worst = measured["result"].worst
            budget = headroom(worst, policy["stack_headroom_percent"], policy["stack_round_bytes"])
            # Headroom never reaches past the task stack minus the reserve, so a
            # task that is already tight keeps the little room it has.
            if measured["stack"] is not None:
                budget = max(worst, min(budget, measured["stack"] - reserve))
            spec["tasks"][task_name]["measured"] = worst
            spec["tasks"][task_name]["budget"] = budget
        spec["sections_measured"] = {name: report.sections.get(name, 0) for name in spec["sections"]}
        spec["sections"] = {name: headroom(report.sections.get(name, 0), policy["section_headroom_percent"],
                                           policy["section_round_bytes"]) for name in spec["sections"]}
    path.write_text(json.dumps(budgets, indent=2) + "\n")


def write_unmatched(path: Path, budgets: dict, reports: list[ImageReport]) -> list[str]:
    """List the rule patterns an image has no function for. Returns what
    changed, for the review."""
    changes = []
    for report in reports:
        spec = budgets["images"][report.name]
        before = set(spec.get("unmatched", []))
        spec["unmatched"] = report.absent
        changes += [f"{'+' if pattern in report.absent else '-'} {pattern}"
                    for pattern in sorted(before ^ set(report.absent))]
    path.write_text(json.dumps(budgets, indent=2) + "\n")
    return changes


RULES = "tools/stack_budget.json"
# What to do about each kind of finding, by a part of its text.
KINDS = [
    (("matches nothing", "is listed as unmatched"),
     f"A rule names a function this image does not have. If you renamed the function, change its pattern in {RULES}. "
     "If this board lacks the part, run `pixi run stack-budget --write-unmatched {images}` and review what it lists."),
    (("in callers", "names no function", "drop it from elsewhere", "update the dispatch rule"),
     "A task such as ipc, sys_evt or esp_timer runs functions that others hand it. Name each one under `callers` in "
     f"the `dispatch` rule of that task in {RULES}, or under `elsewhere` when it goes to something else."),
    (("calls a pointer no rule covers",),
     f"A call through a pointer needs a rule. In {RULES} add `from`, the caller, and `to`, the functions the pointer "
     "can hold, to `indirect` of the task, or of this image when it is board code."),
    (("task source:",),
     f"Each task needs an entry with its stack under this image in {RULES}."),
    (("past the",),
     "The stack is too small. Raise it where the task is created, or in tools/idf-sdkconfig.defaults for a task of "
     "the SDK, or shorten the deepest path. `pixi run stack-budget --path {images}` prints it."),
    (("past its budget", "no budget"),
     "Something grew, or is new. If that is intended, review it and run "
     "`pixi run stack-budget --write-budgets {images}`."),
    ((), f"Other findings. The rules are in {RULES}, docs/shared/development.md explains them."),
]
SHOWN = 8


def explain(failures: list[str], names: list[str], show_all: bool) -> list[str]:
    """The failures by kind, each with what to do, so a new board does not
    start with one long list."""
    groups: dict[int, list[str]] = {}
    for failure in failures:
        kind = next(index for index, (marks, _) in enumerate(KINDS) if not marks or any(mark in failure for mark in marks))
        groups.setdefault(kind, []).append(failure)
    lines = []
    for kind, found in sorted(groups.items()):
        images = " ".join(f"--image {name}" for name in names if any(item.startswith(name) for item in found))
        lines += [f"{len(found)} x {KINDS[kind][1].replace('{images}', images)}"]
        shown = found if show_all else found[:SHOWN]
        lines += [f"  {item}" for item in shown]
        if len(found) > len(shown):
            lines.append(f"  and {len(found) - len(shown)} more, --all prints them")
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--image", action="append", help="board/variant, repeatable (default every built image)")
    parser.add_argument("--budgets", type=Path, default=DEFAULT_BUDGETS)
    parser.add_argument("--check", action="store_true", help="exit 1 when a task or section is past its budget")
    parser.add_argument("--write-budgets", action="store_true",
                        help="rewrite measured values and budgets with the policy headroom")
    parser.add_argument("--write-unmatched", action="store_true",
                        help="list the rule patterns the --image has no function for, for a new board")
    parser.add_argument("--all", action="store_true", help="print every finding, not the first of each kind")
    parser.add_argument("--path", action="store_true", help="print each task's deepest call path")
    args = parser.parse_args(argv)
    if args.write_unmatched and not args.image:
        print("error: --write-unmatched needs --image", file=sys.stderr)
        return 2
    budgets = json.loads(args.budgets.read_text())
    names = args.image or [name for name, spec in budgets["images"].items()
                           if (ROOT / spec["build"] / "project_description.json").is_file()]
    if not names:
        print("error: no board build found, run cores3-build or waveshare-build first", file=sys.stderr)
        return 2
    reports, failures, output = [], [], []
    scan = scan_sources(ROOT)
    try:
        for name in names:
            if name not in budgets["images"]:
                raise BudgetError(f"unknown image {name}, known: {', '.join(budgets['images'])}")
            spec = budgets["images"][name]
            report = measure_image(name, spec, budgets, require_objdump=args.check or args.write_budgets
                                   or args.write_unmatched,
                                   scan=scan)
            reports.append(report)
            lines, image_failures = render(report, spec, budgets, args.path)
            output += lines + [""]
            failures += image_failures
    except BudgetError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    policy = budgets["policy"]
    print(f"# Stack and section budgets\n\nStatic worst case in bytes from GCC call graphs. "
          f"Plus reserve adds {policy['reserve_bytes']} B for what FreeRTOS keeps on each task stack. "
          f"Budgets allow {policy['stack_headroom_percent']} % on stacks and "
          f"{policy['section_headroom_percent']} % on sections over the committed measurement.\n")
    print("\n".join(output))
    if args.write_unmatched:
        changes = write_unmatched(args.budgets, budgets, reports)
        print("\n".join([f"{len(changes)} changes to unmatched, review them", *changes]))
        return 0
    if args.write_budgets:
        if stale := [item for report in reports for item in report.task_sites]:
            print("error: fix the task source findings before writing budgets, the stack cap reads stack_bytes",
                  file=sys.stderr)
            for item in stale:
                print(f"  {item}", file=sys.stderr)
            return 2
        if unmatched := [item for report in reports for item in report.rule_findings]:
            print("error: fix the indirect rules before writing budgets, a rule that matches nothing "
                  "drops frames from the worst case", file=sys.stderr)
            for item in unmatched:
                print(f"  {item}", file=sys.stderr)
            return 2
        write_budgets(args.budgets, budgets, reports)
        print(f"wrote {args.budgets.relative_to(ROOT) if args.budgets.is_relative_to(ROOT) else args.budgets}")
        return 0
    if failures:
        print("\n".join(["Stack check failed.", *explain(failures, names, args.all)]), file=sys.stderr)
        return 1 if args.check else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
