"""Host tests for stack_budget.py on synthetic GCC call graphs and a tiny ELF; no SDK build is read."""

from __future__ import annotations

import contextlib
from dataclasses import dataclass
import faulthandler
import io
import json
from pathlib import Path
import re
import stat
import struct
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

import stack_budget as sb


def node(title: str, name: str, frame: int, qualifier: str = "static", where: str = "src/a.c:1:1") -> str:
    return f'node: {{ title: "{title}" label: "{name}\\n{where}\\n{frame} bytes ({qualifier})" }}'


def edge(source: str, target: str) -> str:
    return f'edge: {{ sourcename: "{source}" targetname: "{target}" label: "" }}'


def write_ci(path: Path, lines: list[str]) -> Path:
    path.write_text("graph: { title: \"x\"\n" + "\n".join(lines) + "\n}\n")
    return path


def tiny_elf(path: Path, sections: dict[str, int]) -> None:
    """A 32-bit little-endian ELF with only section headers, enough for elf_sections()."""
    names = b"\0" + b"".join(name.encode() + b"\0" for name in [*sections, ".shstrtab"])
    header_offset = 52 + len(names)
    headers = [struct.pack("<10I", *([0] * 10))]
    cursor = 1
    for name, size in sections.items():
        headers.append(struct.pack("<10I", cursor, 1, 2 | 4, 0, 0, size, 0, 0, 4, 0))
        cursor += len(name) + 1
    headers.append(struct.pack("<10I", cursor, 3, 0, 0, 52, len(names), 0, 0, 1, 0))
    ident = b"\x7fELF\x01\x01\x01" + b"\0" * 9
    elf = ident + struct.pack("<HHIIIIIHHHHHH", 2, 94, 1, 0, 0, header_offset, 0, 52, 0, 0, 40,
                              len(headers), len(headers) - 1)
    path.write_bytes(elf + names + b"".join(headers))


def check_graph(root: Path) -> None:
    ci = write_ci(root / "a.ci", [
        node("worker", "void worker(void*)", 200),
        node("/src/a.c:helper", "int helper(int)", 64),
        node("walk", "void walk(int)", 96),
        node("vla", "void vla(int)", 40, "dynamic"),
        node("bounded", "void bounded(int)", 24, "dynamic,bounded"),
        node("/src/a.c:_ZN3Log6printfEPKcz", ")", 352),
        node("dispatch", "void dispatch()", 16),
        node("hook_a", "void hook_a()", 500, where="firmware/common/x.cpp:1:1"),
        node("hook_b", "void hook_b()", 900, where="firmware/board/y.cpp:1:1"),
        node("relay", "void relay()", 32),
        edge("worker", "/src/a.c:helper"), edge("worker", "walk"), edge("worker", "dispatch"),
        edge("walk", "walk"),
        edge("/src/a.c:helper", "vla"), edge("/src/a.c:helper", "bounded"),
        edge("/src/a.c:helper", "/src/a.c:_ZN3Log6printfEPKcz"),
        edge("dispatch", "__indirect_call"), edge("hook_a", "__indirect_call"), edge("relay", "__indirect_call"),
    ])
    graph = sb.load_ci([ci])
    # A variadic method GCC prints as ")" keeps its symbol.
    assert graph.functions["/src/a.c:_ZN3Log6printfEPKcz"].name == "_ZN3Log6printfEPKcz"
    assert graph.functions["worker"].calls == {"/src/a.c:helper", "walk", "dispatch"}
    assert graph.functions["dispatch"].indirect and not graph.functions["worker"].indirect

    # Prebuilt code takes its frame from `entry` and its calls from call8.
    sb.add_disassembly(graph, "\n".join([
        "40000000 <blob>:",
        "40000000:\tentry\ta1, 48",
        "40000003:\tcall8\t40000010 <helper>",
        "40000006:\tcall8\t40000020 <pool+0x4>",
        "40000009:\tcallx8\ta8",
        "4000000c:\tcall0\t40000030 <spill>",
        "4000000f:\tcall0\t40000040 <windowed>",
        "40000012:\tcall0\t40000010 <helper>",
        "40000010 <helper>:",
        "40000010:\tentry\ta1, 999",
        "40000030 <spill>:",
        "40000030:\tret",
        "40000040 <windowed>:",
        "40000040:\tentry\ta1, 32",
    ]))
    # A call0 reaches prebuilt code with no `entry`. One that lands on a
    # windowed function is data decoded as an instruction and is dropped.
    assert graph.functions["blob"].frame == 48 and graph.functions["blob"].calls == {"helper", "spill"}
    assert graph.functions["blob"].indirect
    assert "helper" not in graph.functions, "a static function's bare symbol keeps its .ci frame"

    # Bytes after a jump are reached only by a branch, and objdump decodes
    # them from the first byte. A branch from code the entry reaches lands at
    # 0x10, inside the `addx4` objdump listed at 0x0f, so the bytes are
    # decoded again from 0x10. The call8 the listing shows at 0x12 overlaps
    # the in-step `movi` at 0x10 and is dropped (__d_vfprintf on CrowPanel
    # CI for #277). The two decodes meet again at 0x18, and the call after
    # that stays (snprintf's call8 __d_vfprintf). The in-step decode finds a
    # call the listing missed at 0x13. A branch decoded out of step (the
    # `bbci` at 0x26) starts no decode. Nothing leads to the two calls after
    # the jump, so they are data. With a jump table they stay (after_jump).
    printer = "\n".join([
        "50000000 <printer>:",
        "50000000:\tentry\ta1, 32",
        "50000003:\tbeqz.n\ta12, 50000010 <printer+0x10>",
        "50000005:\tj\t5000001a <printer+0x1a>",
        "5000000f:\taddx4\ta9, a2, a0",
        "50000012:\tcall8\t50000040 <flusher>",
        "50000015:\ts32i\ta9, a1, 64",
        "50000018:\tmovi.n\ta15, 0",
        "5000001a:\tcall8\t50000050 <kept>",
        "5000001d:\tj\t50000030 <printer+0x30>",
        "50000020:\tcall8\t50000060 <after_jump>",
        "50000023:\tj\t50000030 <printer+0x30>",
        "50000026:\tbbci\ta8, 10, 5000002a <printer+0x2a>",
        "50000029:\tcall8\t50000070 <cold>",
        "50000030:\tretw.n",
        "50000040 <flusher>:",
        "50000040:\tentry\ta1, 4000",
        "50000050 <kept>:",
        "50000050:\tentry\ta1, 16",
        "50000060 <after_jump>:",
        "50000060:\tentry\ta1, 16",
        "50000070 <cold>:",
        "50000070:\tentry\ta1, 16",
        "50000080 <missed>:",
        "50000080:\tentry\ta1, 16",
    ])
    again = {0x50000010: ["50000010:\tmovi\ta9, 101",
                          "50000013:\tcall8\t50000080 <missed>",
                          "50000016:\tmovi.n\ta14, 0",
                          "50000018:\tmovi.n\ta15, 0"]}
    asked: list[int] = []

    def redecode(start: int, stop: int) -> str:
        asked.append(start)
        assert stop > start
        return "\n".join(again.get(start, []))

    sb.add_disassembly(graph, printer, redecode)
    assert graph.functions["printer"].calls == {"missed", "kept"}, graph.functions["printer"].calls
    assert asked == [0x50000010], [hex(address) for address in asked]
    table = sb.Graph()
    sb.add_disassembly(table, printer.replace("50000030:\tretw.n", "50000030:\tjx\ta8"), redecode)
    assert table.functions["printer"].calls == {"missed", "kept", "after_jump", "cold"}, table.functions["printer"].calls
    # The arms of a `switch` are reached through a table of addresses. Here one
    # byte of padding follows the jump, so objdump decodes the arm at 0x26 from
    # 0x25 and lists a call that is not there (_strerror_r of newlib on
    # CrowPanel, 2026-12-28, #336). The table gives the arm's first byte.
    switch = "\n".join([
        "50000000 <message>:",
        "50000000:\tentry\ta1, 32",
        "50000003:\tl32r\ta8, 4ffffff0 <pool> (3c000100 <texts+0x4>)",
        "50000006:\taddx4\ta8, a2, a8",
        "50000009:\tl32i.n\ta8, a8, 0",
        "5000000b:\tjx\ta8",
        "50000020:\tcall8\t50000050 <kept>",
        "50000023:\tretw.n",
        "50000025:\textui\ta2, a0, 17, 8",
        "50000028:\tcall4\t50000060 <not_there>",
        "5000002b:\tretw.n",
        "50000050 <kept>:",
        "50000050:\tentry\ta1, 16",
        "50000060 <not_there>:",
        "50000060:\tentry\ta1, 16",
        "50000080 <missed>:",
        "50000080:\tentry\ta1, 16",
    ])
    again[0x50000026] = ["50000026:\tcall8\t50000080 <missed>", "50000029:\tnop.n", "5000002b:\tretw.n"]
    # Two arms, then a word that is no address in the function ends the table.
    words = {0x3c000100: 0x50000020, 0x3c000104: 0x50000026, 0x3c000108: 0x50000050, 0x3c00010c: 0x50000028}

    def called(word: dict[int, int] | None) -> set[str]:
        arms = sb.Graph()
        sb.add_disassembly(arms, switch, redecode, word=None if word is None else word.get)
        return arms.functions["message"].calls

    assert called(words) == {"kept", "missed"}, called(words)
    # A table that cannot be read leaves the listing as it is, and so does a
    # table of functions, whose first word is the function itself.
    for unread in (None, {}, {0x3c000100: 0x50000000, 0x3c000104: 0x50000026}):
        assert called(unread) == {"kept", "not_there"}, called(unread)

    # Without a decoder the listing is taken as it is.
    plain = sb.Graph()
    sb.add_disassembly(plain, printer)
    assert plain.functions["printer"].calls == {"flusher", "kept", "after_jump", "cold"}

    # No rule, so the pointer call is unresolved and adds nothing.
    result = sb.analyse(graph, ["worker"], [], 2)
    assert result.worst == 200 + 64 + 352, result.worst
    assert [frame for _, frame in result.path] == [200, 64, 352]
    assert result.unresolved_indirect == 1
    assert result.recursion == [["void walk(int) [src/a.c:1]"]], result.recursion
    assert result.pointer_cycles == 0
    assert any("(dynamic, 40 B)" in item for item in result.dynamic)
    assert any("(dynamic,bounded, 24 B)" in item for item in result.dynamic)

    # A scoped rule reaches only from its callers, and the file filter picks hook_a.
    rules = sb.indirect_rules(graph, [{"from": ["dispatch"], "to": ["firmware/common/*::hook_*"]}])
    assert rules == [sb.IndirectRule(frozenset({"dispatch"}), ["hook_a"])]
    result = sb.analyse(graph, ["worker"], rules, 2)
    assert result.worst == 200 + 16 + 500, result.worst
    assert result.unresolved_indirect == 1, "hook_a has a pointer call no rule covers"

    # The depth cap stops a chain of pointer calls.
    chain = sb.indirect_rules(graph, [{"from": ["dispatch"], "to": ["hook_a"]},
                                      {"from": ["hook_a"], "to": ["relay"]},
                                      {"from": ["relay"], "to": ["hook_b"]}])
    assert sb.analyse(graph, ["worker"], chain, 3).worst == 200 + 16 + 500 + 32 + 900
    capped = sb.analyse(graph, ["worker"], chain, 2)
    assert capped.worst == 200 + 16 + 500 + 32 and capped.unresolved_indirect == 1

    # A cycle closed through a pointer call is counted, not listed as recursion.
    loop = sb.indirect_rules(graph, [{"from": ["dispatch"], "to": ["hook_a"]}, {"from": ["hook_a"], "to": ["dispatch"]}])
    looped = sb.analyse(graph, ["dispatch"], loop, 2)
    assert looped.pointer_cycles == 1 and looped.recursion == []

    # A plain string rule applies to every pointer call.
    loose = sb.indirect_rules(graph, ["relay"])
    assert loose == [sb.IndirectRule(None, ["relay"])]


def check_aliases_and_cycles(root: Path) -> None:
    # A frameless C1 or D1 alias keeps its edge to the body, a declaration stays unknown.
    ci = write_ci(root / "alias.ci", [
        node("caller", "void caller()", 32),
        'node: { title: "_ZN4LockD1Ev" label: "Lock::~Lock()\\nsrc/lock.cpp:9:3" shape : triangle }',
        node("_ZN4LockD2Ev", "Lock::~Lock()", 48),
        'node: { title: "xQueueGenericSend" label: "xQueueGenericSend\\nqueue.h:1:1" shape : ellipse }',
        node("send", "void send()", 64),
        edge("caller", "_ZN4LockD1Ev"), edge("_ZN4LockD1Ev", "_ZN4LockD2Ev"), edge("_ZN4LockD2Ev", "send"),
        edge("send", "xQueueGenericSend"),
    ])
    graph = sb.load_ci([ci])
    alias = graph.functions["_ZN4LockD1Ev"]
    assert alias.frame == 0 and alias.calls == {"_ZN4LockD2Ev"} and alias.source == "ci", alias
    assert "xQueueGenericSend" not in graph.functions
    assert sb.analyse(graph, ["caller"], [], 2).worst == 32 + 48 + 64

    # b is first reached inside the a and b cycle, where the cut hides a's
    # 900 B. The entry later reaches b through c without a, which counts a.
    # a's complete result already holds b's frame, so b counts twice there.
    # That errs high, never low.
    ci = write_ci(root / "cycle.ci", [
        node("entry", "void entry()", 8),
        node("a", "void a()", 900),
        node("b", "void b()", 16),
        node("c", "void c()", 1000),
        edge("entry", "a"), edge("entry", "c"), edge("a", "b"), edge("b", "a"), edge("c", "b"),
    ])
    result = sb.analyse(sb.load_ci([ci]), ["entry"], [], 2)
    assert result.worst == 8 + 1000 + 16 + 900 + 16, result.worst
    # The printed path adds up to the figure, so it lists b twice as well.
    assert [frame for _, frame in result.path] == [8, 1000, 16, 900, 16], result.path


def make_build(root: Path, sections: dict[str, int]) -> tuple[Path, dict]:
    build = root / "build"
    build.mkdir()
    write_ci(build / "main.ci", [
        node("main_task", "void main_task(void*)", 300),
        node("leaf", "void leaf()", 100),
        edge("main_task", "leaf"),
        edge("main_task", "blob"),
    ])
    tiny_elf(build / "app.elf", sections)
    (build / "project_description.json").write_text(json.dumps({"app_elf": "app.elf"}))
    (build / "sdkconfig").write_text("CONFIG_MAIN_STACK=4096\n")
    listing = build / "listing.txt"
    listing.write_text("40000000 <blob>:\n40000000:\tentry\ta1, 160\n")
    objdump = build / "fake-objdump"
    objdump.write_text(f"#!{sys.executable}\nimport sys\nsys.stdout.write(open({str(listing)!r}).read())\n")
    objdump.chmod(objdump.stat().st_mode | stat.S_IXUSR)
    (build / "CMakeCache.txt").write_text(f"CMAKE_OBJDUMP:FILEPATH={objdump}\n")
    budgets = {
        "policy": {"stack_headroom_percent": 10, "stack_round_bytes": 64, "section_headroom_percent": 2,
                   "section_round_bytes": 256, "reserve_bytes": 512},
        "shared_indirect": [],
        "tasks": {"main": {"entry": ["main_task"], "stack_sdkconfig": "CONFIG_MAIN_STACK"},
                  "tight": {"entry": ["main_task"]}},
        "images": {"fake/app": {"build": str(build),
                                "tasks": {"main": {}, "tight": {"stack_bytes": 1000}},
                                "sections": {".flash.text": 0, ".dram0.bss": 0}}},
    }
    return build, budgets


def symbol_elf(path: Path, symbols: list[tuple]) -> Path:
    """An ELF with one symbol table. A symbol is its name, value, binding,
    section index (0 undefined, 0xfff1 absolute, as the ROM names are) and type
    when it is not a function (3 a section, 4 a file)."""
    strings, entries = b"\0", [struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)]
    for name, value, binding, section, *kind in symbols:
        entries.append(struct.pack("<IIIBBH", len(strings), value, 0, binding << 4 | (kind or [2])[0], 0, section))
        strings += name.encode() + b"\0"
    table = b"".join(entries)
    offset = 52 + len(strings) + len(table)
    headers = [struct.pack("<10I", *([0] * 10)),
               struct.pack("<10I", 0, 2, 0, 0, 52 + len(strings), len(table), 2, 1, 4, 16),
               struct.pack("<10I", 0, 3, 0, 0, 52, len(strings), 0, 0, 1, 0)]
    ident = b"\x7fELF\x01\x01\x01" + b"\0" * 9
    path.write_bytes(ident + struct.pack("<HHIIIIIHHHHHH", 2, 94, 1, 0, 0, offset, 0, 52, 0, 0, 40, 3, 2)
                     + strings + table + b"".join(headers))
    return path


def check_elf_symbols(root: Path) -> None:
    symbols = sb.elf_symbols(symbol_elf(root / "s.elf", [
        ("local", 0x42000000, 0, 1), ("strong", 0x42000010, 1, 1), ("weak", 0x42000020, 2, 1),
        ("absent", 0, 2, 0), ("rom_memcpy", 0x400011F4, 1, 0xFFF1),
        # A file or a section can share the name of a function.
        ("weak", 0, 0, 0xFFF1, 4), ("strong", 0x42000000, 0, 1, 3)]))
    assert symbols == {"local": [(0x42000000, "local")], "strong": [(0x42000010, "global")],
                       "weak": [(0x42000020, "weak")], "rom_memcpy": [(0x400011F4, "global")]}, symbols


def check_added_functions(root: Path) -> None:
    """A pattern finds a function added after it was first read, and a function
    GCC compiled keeps its own frame data."""
    compiled = [node("main_task", "void main_task()", 48)]
    graph = link(root, compiled, "42000000 <main_task>:\n42000000:\tentry\ta1, 96\n"
                 "42000003:\tcall8\t42000200 <data>\n", {"main_task": [(0x42000000, "global")]})
    kept = graph.functions["main_task"]
    assert (kept.source, kept.frame, kept.calls) == ("ci", 48, set()), kept
    assert sb.pattern_matches(graph, "late") == []
    sb.add_disassembly(graph, "42000100 <late>:\n42000100:\tentry\ta1, 32\n")
    assert sb.pattern_matches(graph, "late") == ["late"]


def check_rom_version(root: Path) -> None:
    """The ROM frames come from the version the pinned SDK recommends."""
    (root / "tools").mkdir()
    (root / "tools" / "tools.json").write_text(json.dumps({"tools": [{"name": "esp-rom-elfs", "versions": [
        {"name": "old", "status": "supported"}, {"name": "new", "status": "recommended"}]}]}))
    (root / "project_description.json").write_text(json.dumps({"idf_path": str(root), "target": "esp32s3"}))
    for version in ("old", "new"):
        (root / "esp-rom-elfs" / version).mkdir(parents=True)
        (root / "esp-rom-elfs" / version / "esp32s3_rev0_rom.elf").write_text("")
    assert sb.rom_elf(root, root / "gcc" / "bin" / "objdump").parent.name == "new"


def link(root: Path, lines: list[str], listing: str, symbols: dict, rom: str = "",
         wanted: list[str] | None = None) -> sb.Graph:
    graph = sb.load_ci([write_ci(root / "link.ci", lines)])
    sb.add_disassembly(graph, listing, symbols=symbols)
    sb.link_symbols(graph, listing, symbols, sb.Rom(rom) if rom else None, wanted or [])
    return graph


def check_linked_names(root: Path) -> None:
    """A call by bare name finds the function the linker chose."""
    # The linker sends `__real_x` of a wrapped function to `x`.
    wrapped = [node("wrap", "wrap", 16), edge("wrap", "__real_set"), node("set", "set", 400)]
    assert sb.analyse(link(root, wrapped, "", {}), ["wrap"], [], 2).worst == 416
    declared = 'node: { title: "hook" label: "hook\\nheap.h:81:43" shape : ellipse }'
    hook = node("/src/heap_low.cpp:hook", "void hook(void*)", 32)
    caller = [node("alloc", "void alloc()", 48), declared, edge("alloc", "hook")]
    walk = [node("/src/heap_low.cpp:walk", "void walk()", 200), edge("/src/heap_low.cpp:hook", "/src/heap_low.cpp:walk")]
    at_hook = "42000000 <hook>:\n42000000:\tentry\ta1, 32\n"
    weak = {"hook": [(0x42000000, "weak")]}

    # GCC puts the path in front of a function a header declares weak (the
    # allocation hook of #311), so its frame and calls counted as zero.
    result = sb.analyse(link(root, [*caller, hook, *walk], at_hook, weak), ["alloc"], [], 2)
    assert result.worst == 48 + 32 + 200 and result.unknown == [], result

    # A static function with the same name in another file has another frame.
    other = node("/src/other.c:hook", "void hook(int)", 64, where="src/other.c:9:1")
    result = sb.analyse(link(root, [*caller, hook, *walk, other], at_hook, weak), ["alloc"], [], 2)
    assert result.worst == 48 + 32 + 200, result
    # Two with the frame of the linked one cannot be told apart.
    twin = node("/src/twin.c:hook", "void hook(int)", 32, where="src/twin.c:4:1")
    try:
        link(root, [*caller, hook, *walk, twin], at_hook, weak)
    except sb.BudgetError as error:
        assert "hook" in str(error) and "/src/twin.c" in str(error), error
    else:
        raise AssertionError("two functions fit the weak name")

    # Every object keeps its copy of one inline method, all from one line of a
    # header (Flash_Access::flush), and any of them is the linked one.
    copies = [node(f"/src/{name}.cpp:hook", "void hook(void*)", 32, where="inc/hook.h:28:23") for name in "abc"]
    result = sb.analyse(link(root, [*caller, *copies], at_hook, weak), ["alloc"], [], 2)
    assert result.worst == 48 + 32 and result.unknown == [], result

    # A strong function of a prebuilt library replaces the weak one that was
    # compiled (phy_wait_freq_hw_hop_done), so its own frame counts.
    strong = {"hook": [(0x42000000, "global")]}
    result = sb.analyse(link(root, [*caller, hook, *walk], at_hook.replace("32", "112"), strong), ["alloc"], [], 2)
    assert result.worst == 48 + 112, result

    # objdump names an address once. cos and cosl are one function in picolibc.
    result = sb.analyse(link(root, caller, "42000000 <hookl>:\n42000000:\tentry\ta1, 80\n",
                             {"hook": [(0x42000000, "global")], "hookl": [(0x42000000, "global")]}),
                        ["alloc"], [], 2)
    assert result.worst == 48 + 80 and result.unknown == [], result

    # A ROM name is the address of a jump to the function in the ROM ELF.
    rom = "\n".join([
        "400011f4 <__call_copy>:",
        "400011f4:\tl32r\ta9, 400011f0 <__call_set+0x8> (40056f44 <copy>)",
        "400011f7:\tjx\ta9",
        "40056f44 <copy>:",
        "40056f44:\tentry\ta1, 16",
        "40056f47:\tcall8\t40056f60 <inner>",
        "40056f60 <inner>:",
        "40056f60:\tentry\ta1, 96",
    ])
    result = sb.analyse(link(root, caller, "", {"hook": [(0x400011F4, "global")]}, rom), ["alloc"], [], 2)
    assert result.worst == 48 + 16 + 96 and result.unknown == [], result
    # A name in ROM with no function at its address stays unknown.
    result = sb.analyse(link(root, caller, "", {"hook": [(0x40001000, "global")]}, rom), ["alloc"], [], 2)
    assert result.unknown == ["hook"], result


def check_undecoded_code(root: Path) -> None:
    """The Wi-Fi and PHY libraries are marked as data in the linked ELF, so
    objdump prints their bytes and no instruction, not even `entry`."""
    listing = "42000000 <wifi_start>:\n42000000:\t\n42000004:\t\n42000010 <next>:\n42000010:\tentry\ta1, 32\n"
    again = ("42000000 <wifi_start>:\n42000000:\tentry\ta1, 96\n42000003:\tcall8\t42000010 <next>\n"
             "42000010 <next>:\n42000010:\tentry\ta1, 999\n")
    fixed = sb.decode_marked_data(listing, lambda: again)
    graph = sb.Graph()
    sb.add_disassembly(graph, fixed)
    assert sb.analyse(graph, ["wifi_start"], [], 2).worst == 96 + 32, fixed
    # A function whose entry decoded keeps its listing, data can follow its code.
    mixed = "42000000 <mixed>:\n42000000:\tentry\ta1, 48\n42000003:\tretw.n\n42000008:\t\n"
    other = "42000000 <mixed>:\n42000000:\tentry\ta1, 999\n"
    assert sb.decode_marked_data(mixed + listing, lambda: other + again).startswith(mixed)
    # Nothing is decoded again when every function decoded.
    clean = "42000010 <next>:\n42000010:\tentry\ta1, 32\n"
    assert sb.decode_marked_data(clean, lambda: 1 / 0) == clean
    # Bytes that still do not decode are missing data, not a zero frame.
    graph = sb.Graph()
    sb.add_disassembly(graph, listing)
    assert sb.analyse(graph, ["wifi_start"], [], 2).unknown == ["wifi_start"]


def asm(*blocks: tuple[str, list[str]]) -> str:
    """An objdump listing. A block is a name and its instructions, 3 bytes each."""
    lines = []
    for index, (name, body) in enumerate(blocks):
        start = 0x42000000 + index * 0x100
        lines.append(f"{start:08x} <{name}>:")
        lines += [f"{start + 3 * at:08x}:\t{text}" for at, text in enumerate(body)]
    return "\n".join(lines) + "\n"


def prebuilt(*blocks: tuple[str, list[str]]) -> sb.Graph:
    graph = sb.Graph()
    sb.add_disassembly(graph, asm(*blocks))
    return graph


def check_prebuilt_frames(root: Path) -> None:
    """objdump prints a frame from 256 bytes up in hex, and it counted as zero."""
    leaf = ("leaf", ["entry\ta1, 0x290", "retw.n"])
    assert sb.analyse(prebuilt(leaf), ["leaf"], [], 2).worst == 0x290
    assert sb.Rom(asm(leaf)).load(rom := sb.Graph(), 0x42000000) == "rom:leaf" and rom.functions["rom:leaf"].frame == 0x290
    # No code of the image calls a function that only a ROM table names, so a
    # rule loads it.
    graph = link(root, [node("print", "print", 32), edge("print", "__indirect_call")], "", {}, asm(leaf), ["rom:le*"])
    rule = {"from": ["print"], "to": ["rom:leaf"], "exact": True}
    assert sb.analyse(graph, ["print"], sb.indirect_rules(graph, [rule]), 2).worst == 32 + 0x290
    # A frame the reader does not understand, a windowed call to a function
    # without one and a stack moved by hand are missing data, not zero.
    call = ("caller", ["entry\ta1, 32", "call8\t42000100 <leaf>", "retw.n"])
    for body in (["entry\ta1, big", "retw.n"], ["movi.n\ta2, 0", "retw.n"],
                 ["entry\ta1, 32", "addmi\ta1, a1, -0x200", "retw.n"], ["entry\ta1, 32", "sub\ta1, a1, a3", "retw.n"]):
        assert sb.analyse(prebuilt(call, ("leaf", body)), ["caller"], [], 2).unknown == ["leaf"], body
    # movsp is an alloca, flagged like the one GCC reports.
    result = sb.analyse(prebuilt(("leaf", ["entry\ta1, 32", "movsp\ta1, a8", "retw.n"])), ["leaf"], [], 2)
    assert result.unknown == [] and len(result.dynamic) == 1, result
    # Plain assembler, reached by call0, has no frame of its own.
    call0 = ("caller", ["entry\ta1, 32", "call0\t42000100 <leaf>", "retw.n"])
    assert sb.analyse(prebuilt(call0, ("leaf", ["movi.n\ta2, 0", "ret.n"])), ["caller"], [], 2).unknown == []
    moved = ("leaf", ["addi\ta1, a1, -16", "ret.n"])
    assert sb.analyse(prebuilt(call0, moved), ["caller"], [], 2).unknown == ["leaf"]
    # Assembler that ends with a jump to another function goes on there.
    jump = ("leaf", ["movi.n\ta2, 0", "j\t42000200 <next>"])
    assert sb.analyse(prebuilt(call0, jump, ("next", ["entry\ta1, 64", "retw.n"])), ["caller"], [], 2).worst == 96
    # Two local functions with one name count as the larger one.
    twins = prebuilt(("twin", ["entry\ta1, 96", "retw.n"]), ("twin", ["entry\ta1, 32", "retw.n"]))
    assert sb.analyse(twins, ["twin"], [], 2).worst == 96
    # So does a prebuilt local function that shares a name with one of ours.
    graph = sb.load_ci([write_ci(root / "ours.ci", [node("same", "void same()", 32)])])
    listing = asm(("same", ["entry\ta1, 32", "retw.n"]), ("same", ["entry\ta1, 96", "retw.n"]))
    sb.add_disassembly(graph, listing, symbols={"same": [(0x42000000, "global"), (0x42000100, "local")]})
    assert sb.analyse(graph, ["same"], [], 2).worst == 96


def check_literal_calls(root: Path) -> None:
    """Prebuilt code loads the address of a function and calls the register."""
    load = "l32r\ta8, 41fff000 <pool+0x10> (42000100 <target>)"
    other = "l32r\ta8, 41fff004 <pool+0x14> (42000200 <other>)"
    ends = [("target", ["entry\ta1, 64", "retw.n"]), ("other", ["entry\ta1, 200", "retw.n"])]

    def caller(*body: str) -> sb.Function:
        return prebuilt(("caller", ["entry\ta1, 32", *body, "retw.n"]), *ends).functions["caller"]

    known = caller(load, "callx8\ta8")
    assert known.calls == {"target"} and not known.indirect, known
    # A copy keeps the target, any other write or a call loses it.
    known = caller(load, "mov.n\ta3, a8", "callx8\ta8", "callx8\ta3")
    assert known.calls == {"target"} and not known.indirect, known
    for lost in ("l32i.n\ta8, a8, 0", "addi.n\ta8, a8, 4", "callx8\ta9", "call4\t42000200 <other>"):
        assert caller(load, lost, "callx8\ta8").indirect, lost
    # A store reads the register and a branch leaves it alone.
    assert not caller(load, "s32i.n\ta8, a1, 0", "beqz\ta2, 4200000f <caller+0xf>", "nop", "callx8\ta8").indirect
    # Two ways into one call reach both targets, one unknown way is unknown.
    both = caller(load, "beqz\ta2, 4200000c <caller+0xc>", other, "callx8\ta8")
    assert both.calls == {"target", "other"} and not both.indirect, both
    half = caller(load, "beqz\ta2, 4200000c <caller+0xc>", "l32i.n\ta8, a3, 0", "callx8\ta8")
    assert half.calls == {"target"} and half.indirect, half
    # A jump through a literal goes on in the target.
    assert caller(load, "jx\ta8").calls == {"target"}
    # Code only a jump table reaches is read as well.
    table = caller("jx\ta9", load, "callx8\ta8")
    assert table.calls == {"target"} and not table.indirect, table
    # An arm of a jump table can load another function and go on in a call the
    # entry reaches as well. Both count.
    shared = caller(load, "beqz\ta2, 4200000f <caller+0xf>", "jx\ta9", other, "callx8\ta8")
    assert shared.calls == {"target", "other"} and not shared.indirect, shared
    # An arm that loads nothing of its own keeps no false certainty.
    lost = caller(load, "beqz\ta2, 4200000f <caller+0xf>", "jx\ta9", "l32i.n\ta8, a3, 0", "callx8\ta8")
    assert lost.calls == {"target"} and lost.indirect, lost

    # A pointer call no rule covers is named, and fails without a reason.
    build, budgets = make_build(root, {".flash.text": 100, ".dram0.bss": 3})
    (build / "listing.txt").write_text(asm(("blob", ["entry\ta1, 160", "l32i.n\ta8, a2, 0", "callx8\ta8", "retw.n"])))
    path = root / "budgets.json"

    def check(change: dict) -> tuple[int, str, str]:
        path.write_text(json.dumps({**budgets, **change}))
        assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
        return run(["--budgets", str(path), "--check"])

    code, _, err = check({})
    assert code == 1 and "blob calls a pointer no rule covers" in err, err
    code, out, err = check({"no_target": [{"from": ["blob"], "reason": "null in this image."}]})
    assert code == 0 and "Pointer call counted as zero. blob, null in this image." in out, (out, err)


def check_unnamed_neighbour(root: Path) -> None:
    """A library function without a symbol is listed below the one before it
    (`cnx_csa_fn+0x14`). Its calls are not calls of that function."""
    neighbour = ["entry\ta1, 32", "call8\t42000100 <deep>", "retw.n"]
    deep = ("deep", ["entry\ta1, 900", "retw.n"])
    small = ("small", ["entry\ta1, 32", "call8\t42000200 <post>", "retw.n", *neighbour])
    post = ("post", ["entry\ta1, 48", "retw.n"])
    assert sb.analyse(prebuilt(small, deep, post), ["small"], [], 2).worst == 32 + 48
    # With a jump table the code can go on there, so the call stays.
    table = ("small", ["entry\ta1, 32", "beqz\ta2, 42000009 <small+0x9>", "retw.n", "jx\ta3", *neighbour])
    assert sb.analyse(prebuilt(table, deep, post), ["small"], [], 2).worst == 932


def check_null_literal(root: Path) -> None:
    """A weak function no image defines is a null literal, which objdump names
    after any symbol at address 0. The code tests it before the call."""
    graph = prebuilt(("text", ["entry\ta1, 32", "l32r\ta8, 41fff000 <pool+0x10> (0 <errno>)", "callx8\ta8", "retw.n"]))
    result = sb.analyse(graph, ["text"], [], 2)
    assert (result.worst, result.unknown, result.no_rule) == (32, [], []), result


def check_unmatched_rules(root: Path) -> None:
    """A rule whose function was renamed drops its frames, so it fails."""
    _, budgets = make_build(root, {".flash.text": 100, ".dram0.bss": 3})
    path = root / "budgets.json"
    path.write_text(json.dumps(budgets))
    assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
    written = json.loads(path.read_text())

    def check(rule: dict, unmatched: list[str]) -> tuple[int, str]:
        written["tasks"]["main"]["indirect"] = [rule]
        written["images"]["fake/app"]["unmatched"] = unmatched
        path.write_text(json.dumps(written))
        code, _, err = run(["--budgets", str(path), "--check"])
        return code, err

    assert check({"from": ["main_task"], "to": ["leaf"]}, [])[0] == 0
    for rule in ({"from": ["main_task"], "to": ["leaf", "gone"]}, {"from": ["gone"], "to": ["leaf"]}):
        code, err = check(rule, [])
        assert code == 1 and "pattern gone matches nothing" in err, err
        # An image without that part says so, and only while it is true.
        assert check(rule, ["gone"])[0] == 0
    # An exact rule fails in the same way.
    code, err = check({"from": ["main_task"], "to": ["leaf", "gone"], "exact": True}, [])
    assert code == 1 and "pattern gone matches nothing" in err, err
    # So do a reviewed zero and a call that cannot happen, when they no longer
    # name anything in the image.
    plain = {"from": ["main_task"], "to": ["leaf"]}
    for key, entry, wrong in (("no_target", {"from": ["gone"], "reason": "r"}, "pattern gone matches nothing"),
                              ("impossible", {"from": ["main_task"], "to": ["gone"], "reason": "r"},
                               "main_task does not call gone"),
                              ("impossible", {"from": ["main_task"], "to": ["leaf"], "reason": ""}, "no reason"),
                              ("no_target", {"from": ["main_task"], "reason": ""}, "no reason")):
        written[key] = [entry]
        code, err = check(plain, [])
        assert code == 1 and wrong in err, (key, err)
        del written[key]
    # An impossible call leaves the worst case, everywhere or below a function.
    for limit, worst in (({}, 400), ({"under": ["main_task"]}, 400), ({"under": ["leaf"]}, 460)):
        path.write_text(json.dumps({**budgets, "impossible": [
            {"from": ["main_task"], "to": ["blob"], "reason": "r", **limit}]}))
        out = run(["--budgets", str(path)])[1]
        assert f"| main | 4,096 | {worst} |" in out, out
    code, err = check({"from": ["main_task"], "to": ["leaf"]}, ["leaf"])
    assert code == 1 and "leaf is listed as unmatched but matches" in err, err
    code, err = check({"from": ["main_task"], "to": ["leaf"]}, ["older"])
    assert code == 1 and "older is listed as unmatched but no rule has it" in err, err


def check_impossible_paths(root: Path) -> None:
    """Two paths the linked code rules out, checked in each image."""
    # Code after a call that never returns cannot run. The C++ throw helpers
    # call the allocation that aborts, so the exception object is never built.
    helper = ("helper", ["entry\ta1, 32", "call8\t42000200 <aborts>", "call8\t42000100 <build>", "retw.n"])
    build_it = ("build", ["entry\ta1, 500", "retw.n"])
    aborts = ("aborts", ["entry\ta1, 48", "j\t42000203 <aborts+0x3>"])
    graph = sb.Graph()
    listing = asm(helper, build_it, aborts)
    sb.add_disassembly(graph, listing, no_return=frozenset({"aborts"}))
    assert sb.analyse(graph, ["helper"], [], 2).worst == 80, graph.functions["helper"]
    assert sb.analyse(prebuilt(helper, build_it, aborts), ["helper"], [], 2).worst == 532
    # The way around the call still counts.
    around = ("helper", ["entry\ta1, 32", "beqz\ta2, 42000009 <helper+0x9>", "call8\t42000200 <aborts>",
                         "call8\t42000100 <build>", "retw.n"])
    graph = sb.Graph()
    sb.add_disassembly(graph, asm(around, build_it, aborts), no_return=frozenset({"aborts"}))
    assert sb.analyse(graph, ["helper"], [], 2).worst == 532
    # A jump table can enter the code after the call, so it stays.
    table = ("helper", ["entry\ta1, 32", "beqz\ta2, 4200000c <helper+0xc>", *helper[1][1:3], "jx\ta3"])
    graph = sb.Graph()
    sb.add_disassembly(graph, asm(table, build_it, aborts), no_return=frozenset({"aborts"}))
    assert sb.analyse(graph, ["helper"], [], 2).worst == 532
    # The listed functions must really never return, one can rest on another.
    wraps = ("wraps", ["entry\ta1, 32", "l32r\ta8, 41fff000 <pool+0x10> (42000200 <aborts>)", "callx8\ta8", "retw.n"])
    listing = asm(helper, build_it, aborts, wraps)
    assert sb.no_return_findings(listing, ["aborts", "wraps"]) == []
    assert len(sb.no_return_findings(listing, ["wraps"])) == 1
    assert len(sb.no_return_findings(listing, ["build"])) == 1
    # A jump into another function returns when that one does, so it has to be
    # in the list too.
    for target, count in (("42000100 <build>", 1), ("42000200 <aborts>", 0), ("42000203 <aborts+0x3>", 1)):
        jumps = asm(("jumps", ["entry\ta1, 32", f"j\t{target}"]), build_it, aborts)
        assert len(sb.no_return_findings(jumps, ["jumps", "aborts"])) == count, target
    branch = asm(("jumps", ["entry\ta1, 32", "beqz\ta2, 42000100 <build>", "j\t42000006 <jumps+0x6>"]), build_it)
    assert len(sb.no_return_findings(branch, ["jumps"])) == 1
    # A name this image does not link cuts nothing.
    assert sb.no_return_findings(listing, ["gone"]) == []
    # objdump can miss a branch target, as in the loop of `abort`. The check
    # decodes it again like the frames do, and does not guess without it.
    loop = ("loops", ["entry\ta1, 32", "bltui\ta7, 4, 42000007 <loops+0x7>", "movi.n\ta2, 0",
                      "call8\t42000200 <aborts>"])
    listing = asm(loop, build_it, aborts)
    again = "42000007:\t771b\taddi.n\ta7, a7, 1\n42000009:\t000000\tj\t42000003 <loops+0x3>\n"
    assert sb.no_return_findings(listing, ["loops", "aborts"], lambda start, stop: again) == []
    assert len(sb.no_return_findings(listing, ["loops", "aborts"])) == 1

    # snprintf fills in the put hook itself. A rule for that one caller must
    # find the hook in its code.
    load = "l32r\ta8, 41fff000 <pool+0x10> (42000200 <str_put>)"
    call = "call8\t42000100 <format>"
    graph = prebuilt(("to_string", ["entry\ta1, 32", load, "s32i\ta8, a1, 4", call, "retw.n"]),
                     ("format", ["entry\ta1, 64", "l32i\ta8, a2, 4", "callx8\ta8", "retw.n"]),
                     ("str_put", ["entry\ta1, 16", "retw.n"]), ("file_put", ["entry\ta1, 400", "retw.n"]),
                     ("to_file", ["entry\ta1, 32", call, "retw.n"]))
    specs = [{"from": ["format"], "to": ["str_put", "file_put"]},
             {"called_by": ["to_string"], "from": ["format"], "to": ["str_put"]}]
    rules = sb.indirect_rules(graph, specs)
    assert sb.analyse(graph, ["to_string"], rules, 2).worst == 32 + 64 + 16
    assert sb.analyse(graph, ["to_file"], rules, 2).worst == 32 + 64 + 400
    assert sb.called_by_findings(graph, specs) == []
    specs[1]["called_by"] = ["to_file"]
    assert len(sb.called_by_findings(graph, specs)) == 1


def check_rules_under(root: Path) -> None:
    """A print goes to the console. The same write below a file goes to the card."""
    graph = sb.load_ci([write_ci(root / "under.ci", [
        node("task", "task", 32), node("print", "print", 48), node("save", "save", 48), node("flush", "flush", 16),
        node("write", "write", 32), node("uart", "uart", 40), node("card", "card", 500),
        edge("task", "print"), edge("task", "save"), edge("print", "flush"), edge("save", "flush"),
        edge("flush", "write"), edge("write", "__indirect_call")])])
    specs = [{"from": ["write"], "to": ["uart", "card"], "exact": True},
             {"under": ["print"], "from": ["write"], "to": ["uart"], "exact": True}]
    rules = sb.indirect_rules(graph, specs)
    assert sb.analyse(graph, ["print"], rules, 2).worst == 48 + 16 + 32 + 40
    assert sb.analyse(graph, ["save"], rules, 2).worst == 48 + 16 + 32 + 500
    # The print is walked first here and must leave no result behind for save.
    assert sb.analyse(graph, ["task"], rules, 2).worst == 32 + 48 + 16 + 32 + 500
    # The card driver logs. The path runs through write twice, first to the
    # card and then to the console, and both count.
    graph.functions["card"].calls.add("print")
    assert sb.analyse(graph, ["save"], rules, 2).worst == 48 + 16 + 32 + 500 + 48 + 16 + 32 + 40


def check_skipped_calls(root: Path) -> None:
    """A path a task does not cover is measured beside the path it does."""
    graph = sb.load_ci([write_ci(root / "skip.ci", [
        node("task", "void task()", 32), node("alloc", "int alloc()", 100), node("log", "void log()", 900),
        node("work", "void work()", 200), edge("task", "alloc"), edge("alloc", "log"), edge("alloc", "work"),
        edge("work", "log")])])
    skip = sb.skipped_calls(graph, [{"from": ["alloc"], "to": ["log"], "reason": "error path"}])
    assert skip == {("alloc", "log")}
    assert sb.analyse(graph, ["task"], [], 2, skip).worst == 32 + 100 + 200 + 900, "work still logs"
    both = sb.skipped_calls(graph, [{"from": ["alloc", "work"], "to": ["log"], "reason": "error path"}])
    assert sb.analyse(graph, ["task"], [], 2, both).worst == 32 + 100 + 200


def check_impossible_calls(root: Path) -> None:
    """A call that cannot happen below one function still counts elsewhere."""
    graph = sb.load_ci([write_ci(root / "below.ci", [
        node("task", "task", 32), node("write", "write", 48), node("find", "find", 16), node("load", "load", 500),
        edge("task", "find"), edge("task", "write"), edge("write", "find"), edge("find", "load")])])
    below = sb.skipped_below(graph, [{"from": ["find"], "to": ["load"], "under": ["write"], "reason": "loaded"}])
    assert sb.analyse(graph, ["write"], [], 2, below=below).worst == 48 + 16
    assert sb.analyse(graph, ["task"], [], 2, below=below).worst == 32 + 16 + 500
    assert sb.analyse(graph, ["write"], [], 2).worst == 48 + 16 + 500


def check_dispatch(root: Path) -> None:
    """Every linked caller of a dispatcher names what it sends to the task."""
    graph = sb.load_ci([write_ci(root / "dispatch.ci", [
        node("ipc_task", "ipc_task", 32), node("bt_init", "bt_init", 64), node("/s/gpio.c:gpio_isr", "gpio_isr", 48),
        node("intr", "intr", 500), edge("ipc_task", "__indirect_call"),
        edge("bt_init", "ipc_call"), edge("/s/gpio.c:gpio_isr", "ipc_call")])])
    spec = {"from": ["ipc_task"], "through": ["ipc_call"], "callers": {"bt_init": ["intr"]}}
    linked = {name: [(1, "global")] for name in ("ipc_task", "bt_init", "intr")}
    rule, findings = sb.dispatch_rule(graph, "ipc", spec, linked)
    assert findings == [] and rule == sb.IndirectRule(frozenset({"ipc_task"}), ["intr"], True), (rule, findings)
    assert sb.analyse(graph, ["ipc_task"], [rule], 2).worst == 532
    # gpio_isr is compiled in every image and only counts where it is linked.
    _, findings = sb.dispatch_rule(graph, "ipc", spec, {**linked, "gpio_isr": [(2, "local")]})
    assert len(findings) == 1 and "gpio_isr" in findings[0], findings
    _, findings = sb.dispatch_rule(graph, "ipc", {**spec, "callers": {"bt_init": ["gone"]}}, linked)
    assert len(findings) == 1 and "gone" in findings[0], findings
    # Taking the function out of the list or the caller out of the rule fails.
    _, findings = sb.dispatch_rule(graph, "ipc", {**spec, "callers": {"bt_init": []}}, linked)
    assert len(findings) == 1 and "bt_init names no function" in findings[0], findings
    _, findings = sb.dispatch_rule(graph, "ipc", {**spec, "callers": {}}, linked)
    assert len(findings) == 1 and "bt_init" in findings[0], findings

    # A renamed way in, or a renamed task function, would drop them all.
    _, findings = sb.dispatch_rule(graph, "ipc", {**spec, "through": ["older_call"]}, linked)
    assert len(findings) == 1 and "nothing calls older_call" in findings[0], findings
    _, findings = sb.dispatch_rule(graph, "ipc", {**spec, "from": ["older_task"]}, linked)
    assert len(findings) == 1 and "older_task matches nothing" in findings[0], findings

    # Both sides can be a pattern, as our own names are mangled.
    graph = sb.load_ci([write_ci(root / "handler.ci", [
        node("_ZN3lan5beginEv", "bool lan::begin()", 64), node("_ZN3lan2evEv", "void lan::ev()", 48),
        node("_ZN3lan4moreEv", "void lan::more()", 900), node("loop_task", "loop_task", 32),
        node("_ZN3evt3addEv", "void evt::add()", 16),
        edge("loop_task", "__indirect_call"), edge("_ZN3lan5beginEv", "_ZN3evt3addEv")])])
    linked = {title: [(number, "global")] for number, title in enumerate(graph.functions, 1)}
    spec = {"from": ["loop_task"], "through": ["*evt::add(*"], "callers": {"*lan::begin(*": ["*lan::ev(*"]}}
    rule, findings = sb.dispatch_rule(graph, "loop", spec, linked)
    assert findings == [] and rule.targets == ["_ZN3lan2evEv"], (rule, findings)
    # The code of the caller loads the address of what it registers. A second
    # handler nobody named fails.
    code = ("42000000 <_ZN3lan5beginEv>:\n42000000:\tentry\ta1, 64\n"
            "42000003:\tl32r\ta10, 41fff000 <pool+0x10> (42000200 <_ZN3lan2evEv>)\n"
            "42000006:\tl32r\ta8, 41fff004 <pool+0x14> (42000300 <_ZN3evt3addEv>)\n42000009:\tcallx8\ta8\n")
    held = sb.loaded_functions(graph, code)
    assert sb.dispatch_rule(graph, "loop", spec, linked, held)[1] == [], held
    held = sb.loaded_functions(graph, code + "4200000c:\tl32r\ta10, 41fff008 <pool+0x18> (42000400 <_ZN3lan4moreEv>)\n")
    _, findings = sb.dispatch_rule(graph, "loop", spec, linked, held)
    assert len(findings) == 1 and "lan::more()" in findings[0], findings
    # A byte of padding after a jump throws the listing out of step. It shows a
    # load that is not there and hides the one that is (start_links, #328).
    skewed = (code.replace("42000009:\tcallx8\ta8\n", "42000009:\tcallx8\ta8\n"
                           "4200000c:\tj\t42000010 <_ZN3lan5beginEv+0x10>\n")
              + "4200000f:\tl32r\ta6, 41fff008 <pool+0x18> (42000400 <_ZN3lan4moreEv>)\n42000012:\tretw.n\n")
    right = ("42000010:\tmovi.n\ta2, 1\n42000012:\tretw.n\n42000014:\tnop.n\n")
    held = sb.loaded_functions(graph, skewed)
    assert len(sb.dispatch_rule(graph, "loop", spec, linked, held)[1]) == 1, held
    held = sb.loaded_functions(graph, skewed, lambda start, stop: right, {"_ZN3lan5beginEv"})
    assert sb.dispatch_rule(graph, "loop", spec, linked, held)[1] == [], held
    right = right.replace("movi.n\ta2, 1", "l32r\ta10, 41fff008 <pool+0x18> (42000400 <_ZN3lan4moreEv>)")
    skewed = skewed.replace("(42000400 <_ZN3lan4moreEv>)", "(3fc00000 <data>)")
    assert sb.dispatch_rule(graph, "loop", spec, linked, sb.loaded_functions(graph, skewed))[1] == []
    held = sb.loaded_functions(graph, skewed, lambda start, stop: right, {"_ZN3lan5beginEv"})
    assert len(sb.dispatch_rule(graph, "loop", spec, linked, held)[1]) == 1, held
    held = sb.loaded_functions(graph, code + "4200000c:\tl32r\ta10, 41fff008 <pool+0x18> (42000400 <_ZN3lan4moreEv>)\n")
    # Unless the caller gives that one to something else, such as a new task.
    other = {**spec, "elsewhere": {"*lan::begin(*": ["*lan::more(*"]}}
    assert sb.dispatch_rule(graph, "loop", other, linked, held)[1] == []
    other = {**spec, "elsewhere": {"*lan::begin(*": ["*lan::gone(*"]}}
    assert len(sb.dispatch_rule(graph, "loop", other, linked, held)[1]) == 2

    # Two files can hold a function of one name, and only one is linked. The
    # listing knows the name alone. A libc name can be a second one for a
    # function the caller calls, as cfree is for free.
    graph = sb.load_ci([write_ci(root / "twins.ci", [
        node("loop_task", "loop_task", 32), node("add", "add", 16), node("free", "free", 16),
        node("cfree", "cfree", 16), node("begin", "begin", 64), node("/s/a.c:on_start", "on_start", 48, where="src/a.c:3:1"),
        node("/s/b.c:on_start", "on_start", 48, where="src/b.c:3:1"),
        edge("loop_task", "__indirect_call"), edge("begin", "add"), edge("begin", "free")])])
    linked = {name: [(number, "global")] for number, name in enumerate(("loop_task", "add", "begin", "on_start"), 1)}
    linked.update(free=[(9, "global")], cfree=[(9, "weak")])
    spec = {"from": ["loop_task"], "through": ["add"], "callers": {"begin": ["src/a.c::on_start"]}}
    held = {"begin": {"/s/a.c:on_start", "/s/b.c:on_start", "cfree"}}
    assert sb.dispatch_rule(graph, "loop", spec, linked, held)[1] == []
    linked["cfree"] = [(10, "weak")]
    _, findings = sb.dispatch_rule(graph, "loop", spec, linked, held)
    assert len(findings) == 1 and "cfree" in findings[0], findings


# The callbacks our code and mDNS hand to a task: the task, the caller, the
# function that takes the callback, the callback, and the file they are in.
LOGGER = "firmware/common/logger/src/"
MDNS = "firmware/esp-idf-cores3/managed_components/espressif__mdns/"
HANDED_OVER = [
    ("os-lan", "bool oslogger::start_links(bool)", "bool ossync::begin(const ossync::ServiceConfig&)",
     "bool oslogger::enqueue_request(const uint8_t*, std::size_t)", LOGGER + "os_logger.cpp"),
    ("os-upload", "void oslogger::upload_port::{anonymous}::start_enabled(const oslogger::upload_port::StartConfig&)",
     "bool opensensor::upload::configure_task(const opensensor::upload::TaskConfig&)",
     "void oslogger::upload_port::{anonymous}::task_ended(void*)", LOGGER + "os_logger_upload.cpp"),
    ("sys_evt", "bool lan::begin(const lan::Config&)", "esp_event_handler_instance_register",
     "void lan::{anonymous}::station_event(void*, esp_event_base_t, int32_t, void*)",
     "firmware/common/connectivity/src/wifi_link.cpp"),
    ("sys_evt", "mdns_priv_netif_init", "esp_event_handler_register", "handle_system_event_for_preset",
     MDNS + "mdns_netif.c"),
    ("esp_timer", "bool oslogger::watchdog::prepare()", "esp_timer_create",
     "void oslogger::supervise_worker(void*)", LOGGER + "os_logger.cpp"),
    ("esp_timer", "bool {anonymous}::start_key_scan()", "esp_timer_create", "void {anonymous}::scan_keys(void*)",
     "firmware/esp-idf-crowpanel-epaper/logger/main.cpp"),
    ("esp_timer", "start_timer", "esp_timer_create", "timer_cb", MDNS + "mdns_service.c"),
]


def check_committed_dispatch(root: Path) -> None:
    """The committed rules name each of these callbacks, and taking one out, or
    its caller, fails. No board build is needed."""
    tasks = json.loads(sb.DEFAULT_BUDGETS.read_text())["tasks"]
    for number, (task, caller, through, callback, where) in enumerate(HANDED_OVER):
        graph = sb.load_ci([write_ci(root / f"{number}.ci", [
            node("caller", caller, 32, where=f"{where}:1:1"), node(through, through, 32), edge("caller", through),
            node("callback", callback, 48, where=f"{where}:9:1")])])
        linked = {title: [(place, "global")] for place, title in enumerate(graph.functions)}
        held = {"caller": {"callback"}}
        specs = [spec for spec in tasks[task]["dispatch"]
                 if any(sb.pattern_matches(graph, pattern) for pattern in spec["through"])]
        assert len(specs) == 1, (callback, specs)
        rule, findings = sb.dispatch_rule(graph, task, specs[0], linked, held)
        assert rule.targets == ["callback"], f"{task}: no dispatch rule names {callback}"
        assert not any("caller" in item or callback in item for item in findings
                       if "matches nothing" not in item and "does not load" not in item), findings
        for pattern in [key for key in specs[0]["callers"] if sb.pattern_matches(graph, key)]:
            rest = {key: sent for key, sent in specs[0]["callers"].items() if key != pattern}
            for callers in (rest, {**rest, pattern: []}):
                _, findings = sb.dispatch_rule(graph, task, {**specs[0], "callers": callers}, linked, held)
                assert any("in callers" in item for item in findings), (callback, findings)


def check_grouped_failures(root: Path) -> None:
    """Findings of one kind come under one line that says what to do."""
    build, budgets = make_build(root, {".flash.text": 0, ".dram0.bss": 0})
    path = root / "budgets.json"
    path.write_text(json.dumps(budgets))
    assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
    good = json.loads(path.read_text())

    # A new board has no use for some of the shared rules. One command lists
    # them, and it changes nothing else.
    shared = [{"from": ["main_task"], "to": [f"part_{number:02}"]} for number in range(12)]
    path.write_text(json.dumps({**good, "shared_indirect": shared}))
    code, _, err = run(["--budgets", str(path), "--check"])
    assert code == 1 and err.count("--write-unmatched --image fake/app") == 1, err
    assert "part_00" in err and "part_11" not in err and "and 4 more" in err, err
    assert "--write-budgets" not in err, "no budget is past, so new budgets fix nothing"
    code, _, err = run(["--budgets", str(path), "--check", "--all"])
    assert code == 1 and "part_11" in err and "more" not in err, err
    code, out, err = run(["--budgets", str(path), "--write-unmatched", "--image", "fake/app"])
    assert code == 0 and "+ part_00" in out and "+ part_11" in out, (out, err)
    written = json.loads(path.read_text())
    assert written["images"]["fake/app"].pop("unmatched") == [f"part_{number:02}" for number in range(12)]
    assert written == {**good, "shared_indirect": shared}
    assert run(["--budgets", str(path), "--write-unmatched", "--image", "fake/app"])[0] == 0
    assert run(["--budgets", str(path), "--check"])[0] == 0
    # A pattern that no rule has any more leaves the list.
    late = json.loads(path.read_text())
    path.write_text(json.dumps({**late, "shared_indirect": shared[1:]}))
    code, out, _ = run(["--budgets", str(path), "--write-unmatched", "--image", "fake/app"])
    assert code == 0 and "- part_00" in out and run(["--budgets", str(path), "--check"])[0] == 0, out
    # It asks for the image, so one command never rewrites every board.
    code, _, err = run(["--budgets", str(path), "--write-unmatched"])
    assert code == 2 and "--image" in err, err

    # A stack that is too small gets no hint about budgets either.
    small = json.loads(json.dumps(good))
    small["images"]["fake/app"]["tasks"]["tight"]["stack_bytes"] = 900
    path.write_text(json.dumps(small))
    _, _, err = run(["--budgets", str(path), "--check"], [site("tight", 900)])
    assert "past the 900 B stack" in err and "--write-budgets" not in err, err
    small = json.loads(json.dumps(good))
    small["images"]["fake/app"]["tasks"]["main"]["budget"] = 400
    path.write_text(json.dumps(small))
    _, _, err = run(["--budgets", str(path), "--check"])
    assert "--write-budgets --image fake/app" in err, err

    # A function in no_return that can return fails the check of the image.
    path.write_text(json.dumps({**good, "no_return": {"blob": "never comes back"}}))
    assert run(["--budgets", str(path), "--check"])[0] == 0
    (build / "listing.txt").write_text("40000000 <blob>:\n40000000:\tentry\ta1, 160\n40000003:\tretw.n\n")
    code, _, err = run(["--budgets", str(path), "--check"])
    assert code == 1 and "blob is listed in no_return but can return" in err, err


def check_reserve_and_no_frame(root: Path) -> None:
    build, budgets = make_build(root, {".flash.text": 100, ".dram0.bss": 3})
    write_ci(build / "more.ci", [node("leaf", "void leaf()", 100), edge("leaf", "absorb_hook")])
    path = root / "budgets.json"

    def check(change: dict) -> tuple[int, str, str]:
        path.write_text(json.dumps({**budgets, **change}))
        assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
        return run(["--budgets", str(path), "--check"])

    # A reachable function with no frame fails until it has a reason.
    code, _, err = check({})
    assert code == 1 and "absorb_hook has no frame data" in err, err
    code, out, err = check({"no_frame": {"absorb_hook": "weak, tested for null"}})
    assert code == 0 and "absorb_hook, weak, tested for null" in out, (out, err)
    # The reason is only for a name the image does not link.
    with patch.object(sb, "elf_symbols", return_value={"absorb_hook": [(0x42000000, "global")]}):
        code, _, err = check({"no_frame": {"absorb_hook": "weak, tested for null"}})
    assert code == 1 and "absorb_hook has no frame data" in err, err

    # Linked assembler that leaves for the stack of another task has no frame.
    with patch.object(sb, "elf_symbols", return_value={"absorb_hook": [(0x42000000, "global")]}):
        code, out, err = check({"moves_stack": {"absorb_hook": "runs on the interrupt stack"}})
    assert code == 0 and "absorb_hook, runs on the interrupt stack" in out, (out, err)

    listed = {"no_frame": {"absorb_hook": "weak"}}
    # A skipped call is printed with the figure that counts it.
    tasks = {**budgets["tasks"], "main": {**budgets["tasks"]["main"], "skip": [
        {"from": ["main_task"], "to": ["blob"], "reason": "Only after a failure."}]}}
    code, out, err = check({**listed, "tasks": tasks})
    assert code == 0 and "| main | 4,096 | 400 |" in out, out
    assert "NOT COVERED in main. Only after a failure. With it the static worst is 460 B." in out, out
    parts = [{"name": "interrupt frame", "bytes": 496, "source": "x"}, {"name": sb.TLS_PART, "bytes": 16, "source": "y"}]
    assert check({**listed, "policy": {**budgets["policy"], "reserve_parts": parts}})[0] == 0
    # The parts add up to the reserve.
    path.write_text(json.dumps({**budgets, **listed, "policy": {
        **budgets["policy"], "reserve_parts": [{**parts[0], "bytes": 500}, parts[1]]}}))
    code, _, err = run(["--budgets", str(path), "--check"])
    assert code == 2 and "516" in err and "512" in err, err
    # Thread local data past its part fails, the linker decides its size.
    tls = {"_thread_local_data_start": [(0x100, "global")], "_thread_local_bss_end": [(0x111, "global")]}
    with patch.object(sb, "elf_symbols", return_value=tls):
        code, _, err = check({**listed, "policy": {**budgets["policy"], "reserve_parts": parts}})
    assert code == 1 and "thread local data" in err and "32 B" in err, err


def site(name: str, stack: int | None, entry: str = "main_task", path: str = "src/a.c") -> sb.TaskSite:
    return sb.TaskSite(f"{path}:7", path, entry, name, stack, str(stack))


def run(argv: list[str], sites: list[sb.TaskSite] | None = None) -> tuple[int, str, str]:
    """main() with the repo source scan replaced by task sites in the fake build."""
    scan = sb.SourceScan(sites=[site("tight", 1000)] if sites is None else sites)
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), \
            patch.object(sb, "scan_sources", return_value=scan):
        code = sb.main(argv)
    return code, out.getvalue(), err.getvalue()


def check_cli(root: Path) -> None:
    build, budgets = make_build(root, {".flash.text": 10_000, ".dram0.bss": 300})
    path = root / "budgets.json"
    path.write_text(json.dumps(budgets))

    # Zero section budgets fail the check, and report mode only warns.
    code, out, err = run(["--budgets", str(path), "--check"])
    assert code == 1 and ".flash.text: 10000 B is past its budget 0 B" in err, err
    assert run(["--budgets", str(path)])[0] == 0
    assert "| main | 4,096 | 460 | 972 | 3,124 |" in out, out

    # --write-budgets records headroom, capped at the stack minus the reserve.
    assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
    written = json.loads(path.read_text())["images"]["fake/app"]
    assert written["tasks"]["main"] == {"measured": 460, "budget": 512}
    assert written["tasks"]["tight"] == {"stack_bytes": 1000, "measured": 460, "budget": 488}
    assert written["sections"] == {".flash.text": 10_240, ".dram0.bss": 512}
    assert written["sections_measured"] == {".flash.text": 10_000, ".dram0.bss": 300}
    code, out, err = run(["--budgets", str(path), "--check", "--path"])
    assert code == 0, err
    assert "       300  void main_task(void*)" in out and "       160  blob" in out, out
    assert "Task source check passed" in out and "Internal stack check skipped" in out, out
    clean = path.read_text()

    # Mutation: a lowered task budget fails, and so does a stack the worst case outgrows.
    mutated = json.loads(path.read_text())
    mutated["images"]["fake/app"]["tasks"]["main"]["budget"] = 400
    mutated["images"]["fake/app"]["tasks"]["tight"]["stack_bytes"] = 900
    path.write_text(json.dumps(mutated))
    code, _, err = run(["--budgets", str(path), "--check"])
    assert code == 1
    assert "main: static worst 460 B is past its budget 400 B" in err, err
    assert "tight: static worst 460 B plus the 512 B reserve is past the 900 B stack" in err, err
    assert "tight stack_bytes 900 does not match the 1000 B stack at src/a.c:7" in err, err

    # Mutation: a deleted budget fails instead of passing with a flag.
    mutated = json.loads(clean)
    del mutated["images"]["fake/app"]["tasks"]["main"]["budget"]
    path.write_text(json.dumps(mutated))
    code, out, err = run(["--budgets", str(path), "--check"])
    assert code == 1 and "fake/app main: no budget" in err and "NO BUDGET" in out, err

    # Mutation: a new xTaskCreate the budget file does not track fails, and so
    # does a stack the source scan cannot read.
    path.write_text(clean)
    code, _, err = run(["--budgets", str(path), "--check"], [site("tight", 1000), site("aq-new-task", 2048)])
    assert code == 1 and 'creates task "aq-new-task", which no task in this image tracks' in err, err
    code, _, err = run(["--budgets", str(path), "--check"], [site("tight", None)])
    assert code == 1 and "with a stack the scan cannot read" in err, err
    # A site in a file this image does not link belongs to another image, so
    # the tracked stack_bytes here is stale.
    code, _, err = run(["--budgets", str(path), "--check"], [site("tight", 1000, path="src/other.c")])
    assert code == 1 and 'tight has stack_bytes but this image creates no task "tight"' in err, err
    # The file links, so its sites count even when the entry is defined in
    # another file the graph never saw.
    code, _, err = run(["--budgets", str(path), "--check"],
                       [site("tight", 1000), site("aq-new-task", 2048, entry="defined_elsewhere")])
    assert code == 1 and 'creates task "aq-new-task", which no task in this image tracks' in err, err
    # A call the scan cannot parse (a lambda entry or a name in a variable)
    # fails closed in an image that links its file.
    unparsed = sb.TaskSite("src/a.c:9", "src/a.c", "", "", None, "xTaskCreate(task_name_var", parsed=False)
    code, _, err = run(["--budgets", str(path), "--check"], [site("tight", 1000), unparsed])
    assert code == 1 and "src/a.c:9 creates a task the scan cannot parse (xTaskCreate(task_name_var" in err, err
    # A second creation site for one tracked name fails. Each copy takes its
    # own stack from the heap, which the check does not count.
    code, _, err = run(["--budgets", str(path), "--check"],
                       [site("tight", 1000), sb.TaskSite("src/a.c:12", "src/a.c", "main_task", "tight", 1000, "1000")])
    assert code == 1 and 'task "tight" is created at 2 sites (src/a.c:7, src/a.c:12)' in err, err
    # Two tracked keys that share one task name report the duplicate once.
    shared = json.loads(clean)
    shared["tasks"]["also"] = {"entry": ["main_task"], "task_name": "tight"}
    shared["images"]["fake/app"]["tasks"]["also"] = {"stack_bytes": 1000}
    path.write_text(json.dumps(shared))
    code, _, err = run(["--budgets", str(path), "--check"],
                       [site("tight", 1000), sb.TaskSite("src/a.c:12", "src/a.c", "main_task", "tight", 1000, "1000")])
    assert code == 1 and err.count("is created at 2 sites") == 1, err
    path.write_text(clean)
    # Sites in different branches of one #if group are alternatives, so one
    # name in each is a single site. Every branch is still checked against
    # the budget, and two sites in the same branch are still two.
    first, second = ("src/a.c:3", 0), ("src/a.c:3", 1)
    branch_sites = [sb.TaskSite("src/a.c:4", "src/a.c", "main_task", "tight", 1000, "1000", branches=(first,)),
                    sb.TaskSite("src/a.c:6", "src/a.c", "main_task", "tight", 1000, "1000", branches=(second,))]
    code, _, err = run(["--budgets", str(path), "--check"], branch_sites)
    assert code == 0, err
    code, _, err = run(["--budgets", str(path), "--check"], [*branch_sites, site("tight", 1000)])
    assert code == 1 and 'task "tight" is created at 3 sites' in err, err
    code, _, err = run(["--budgets", str(path), "--check"],
                       [branch_sites[0], sb.TaskSite("src/a.c:6", "src/a.c", "main_task", "tight", 900, "900",
                                                     branches=(second,))])
    assert code == 1 and "tight stack_bytes 1000 does not match the 900 B stack at src/a.c:6" in err, err
    code, _, err = run(["--budgets", str(path), "--check"],
                       [branch_sites[0], sb.TaskSite("src/a.c:6", "src/a.c", "main_task", "aq-other", 1000, "1000",
                                                     branches=(second,))])
    assert code == 1 and 'creates task "aq-other", which no task in this image tracks' in err, err
    # --write-budgets refuses while the stack sizes disagree.
    assert run(["--budgets", str(path), "--write-budgets"], [site("tight", 2000)])[0] == 2
    assert path.read_text() == clean
    assert run(["--budgets", str(path), "--check"])[0] == 0

    # A missing build or an unknown image is a usage error, not a pass.
    assert run(["--budgets", str(path), "--image", "nope/none"])[0] == 2
    (build / "project_description.json").unlink()
    assert run(["--budgets", str(path), "--image", "fake/app"])[0] == 2


def check_scrub(root: Path) -> None:
    """A scrub frame must cover each named subtree plus its margin (#172)."""
    build, budgets = make_build(root, {".flash.text": 10_000, ".dram0.bss": 300})
    write_ci(build / "gnss.ci", [
        node("scrub", "void ns::scrub_stack()", 600),
        node("on_line", "ns::poll(int)::<lambda(int)>", 100),
        node("parse", "int ns::Dialect::parse(int)", 300),
        node("convert", "int ns::convert(int)", 150),
        node("deep", "int ns::deep(int)", 90),
        edge("on_line", "parse"), edge("on_line", "convert"), edge("convert", "deep"),
    ])
    path = root / "budgets.json"
    path.write_text(json.dumps(budgets))
    assert run(["--budgets", str(path), "--write-budgets"])[0] == 0
    budgets = json.loads(path.read_text())
    budgets["tasks"]["main"]["scrub"] = {"function": "*ns::scrub_stack()", "margin_bytes": 128,
                                         "covers": ["*ns::poll(int)::<lambda*", "*ns::convert(*"]}
    path.write_text(json.dumps(budgets))
    code, out, err = run(["--budgets", str(path), "--check"])
    assert code == 0, err
    assert "Scrub check passed. main scrub frame 600 B covers 400 B with 128 B margin." in out, out

    graph = sb.load_ci([build / "gnss.ci"])
    spec = budgets["tasks"]["main"]["scrub"]
    line, findings = sb.scrub_check(graph, "main", spec, [], 2)
    assert line and not findings, findings
    # Mutation: a parse that grows past the frame less the margin fails.
    line, findings = sb.scrub_check(graph, "main", {**spec, "margin_bytes": 256}, [], 2)
    assert findings == ["main: *ns::poll(int)::<lambda* uses 400 B below its caller, past the 600 B "
                        "scrub frame less its 256 B margin"], findings
    # Mutation: a renamed or inlined cover, and a scrub pattern that is not unique.
    _, findings = sb.scrub_check(graph, "main", {**spec, "covers": ["*ns::gone(*"]}, [], 2)
    assert findings and "the scrub cover *ns::gone(* matches nothing" in findings[0], findings
    _, findings = sb.scrub_check(graph, "main", {**spec, "function": "*ns::*"}, [], 2)
    assert findings and "matches 5 functions, it must match one" in findings[0], findings
    # A pointer call reaches the parse only through the task's indirect rules.
    graph.functions["on_line"].calls.discard("parse")
    graph.functions["on_line"].indirect = True
    _, findings = sb.scrub_check(graph, "main", spec, [sb.IndirectRule(None, ["parse"])], 2)
    assert not findings, findings
    assert sb.analyse(graph, ["on_line"], [sb.IndirectRule(None, ["parse"])], 2).worst == 400

    # A call that cannot happen leaves this figure as well.
    never = [{"from": ["*ns::poll(int)::<lambda*"], "to": ["parse"], "reason": "r"}]
    for limit in ({}, {"under": ["*ns::poll(int)::<lambda*"]}):
        path.write_text(json.dumps({**budgets, "impossible": [{**never[0], **limit}]}))
        out = run(["--budgets", str(path), "--check"])[1]
        assert "covers 340 B with 128 B margin." in out, out

    # The CLI fails --check when the scrub stops covering.
    budgets["tasks"]["main"]["scrub"]["margin_bytes"] = 256
    path.write_text(json.dumps(budgets))
    code, out, err = run(["--budgets", str(path), "--check"])
    assert code == 1 and "fake/app scrub: main: *ns::poll(int)::<lambda* uses 400 B" in err, err
    assert "Scrub check failed." in out, out


def check_internal_stacks(root: Path) -> None:
    source = root / "firmware" / "common" / "x.cpp"
    source.parent.mkdir(parents=True)
    source.write_text("void a() { xTaskCreate(f, \"ok\", 4096, nullptr, 1, nullptr); }\n")
    skipped = root / "firmware" / "board" / "managed_components" / "lib" / "y.c"
    skipped.parent.mkdir(parents=True)
    skipped.write_text("xTaskCreateWithCaps(f, \"lib\", 4096, 0, 1, 0, MALLOC_CAP_SPIRAM);\n")
    assert sb.external_stack_sources(root) == []
    source.write_text("void a() {\n  xTaskCreateStatic (f, \"psram\", 4096, nullptr, 1, stack, &tcb);\n}\n")
    assert sb.external_stack_sources(root) == ["firmware/common/x.cpp:2"]
    # Comments do not count, and a string holding // does not hide the rest of its line.
    source.write_text("// xTaskCreateStatic(f, ...)\n/* xTaskCreateWithCaps(\n */ const char *u = \"http://x\";"
                      " xTaskCreateStatic(f, \"s\", 1, 0, 1, 0, 0);\n")
    assert sb.external_stack_sources(root) == ["firmware/common/x.cpp:3"]

    # The scan reads names and stacks, a constant expression or a member default.
    source.write_text("struct O { std::uint32_t task_stack_bytes = 8192; };\n"
                      "void a(O o) {\n  xTaskCreate(lan_task, \"os-lan\",\n    o.task_stack_bytes, nullptr, 1, nullptr);\n"
                      "  xTaskCreate(board_task, \"board\", 16 * 1024, nullptr, 1, nullptr);\n"
                      "  // xTaskCreate(old_task, \"old\", 1024, nullptr, 1, nullptr);\n"
                      "  xTaskCreate(w, \"w\", static_cast<std::uint32_t>(c.worker_stack_bytes), nullptr, 1, 0);\n}\n"
                      "struct C { std::size_t worker_stack_bytes = 2048; };\nvoid b(C c) { c.worker_stack_bytes = 4096; }\n")
    sites = {item.name: item for item in sb.scan_sources(root).sites}
    assert set(sites) == {"os-lan", "board", "w"}, sites
    assert sites["os-lan"].stack == 8192 and sites["os-lan"].where == "firmware/common/x.cpp:3"
    assert sites["os-lan"].entry == "lan_task"
    assert sites["board"].stack == 16384
    assert sites["w"].stack is None, "two values for one member are ambiguous"
    assert all(item.parsed for item in sites.values())
    # A lambda entry, a name in a variable and any other xTaskCreate* form are
    # kept unparsed, so the image check fails closed on them.
    source.write_text("void a(const char *n) {\n"
                      "  xTaskCreate([](void *) {}, \"lambda\", 2048, nullptr, 1, nullptr);\n"
                      "  xTaskCreatePinnedToCore(task, n, 2048, nullptr, 1, nullptr, 0);\n"
                      "  xTaskCreate(defined_elsewhere, \"ok\", 2048, nullptr, 1, nullptr);\n}\n")
    sites = sb.scan_sources(root).sites
    assert [(item.where, item.parsed) for item in sites] == [
        ("firmware/common/x.cpp:2", False), ("firmware/common/x.cpp:3", False),
        ("firmware/common/x.cpp:4", True)], sites
    assert sites[0].stack_text.startswith("xTaskCreate([](void *)") and sites[2].entry == "defined_elsewhere"
    # A string literal that mentions a task call is text, not a call.
    source.write_text("void a() {\n  ESP_LOGI(\"t\", \"xTaskCreate(failed)\");\n"
                      "  puts(\"xTaskCreateStatic(x) \\\" xTaskCreate(\");\n"
                      "  xTaskCreate(board_task, \"board\", 4096, nullptr, 1, nullptr);\n}\n")
    scan = sb.scan_sources(root)
    assert scan.external == [], scan.external
    assert [(item.where, item.name, item.stack, item.parsed) for item in scan.sites] == [
        ("firmware/common/x.cpp:4", "board", 4096, True)], scan.sites
    # A digit separator is not a character literal, so its quote cannot pair
    # with a later one and hide the call between them.
    source.write_text("int n = 4'096; xTaskCreate(t, \"ds\", 4096, nullptr, 1, nullptr); char c = 'x';\n"
                      "auto w = L'\"'; xTaskCreate(u, \"wide\", 2048, nullptr, 1, nullptr);\n")
    assert [(item.name, item.stack) for item in sb.scan_sources(root).sites] == [
        ("ds", 4096), ("wide", 2048)], sb.scan_sources(root).sites
    # A raw string ends only at its own delimiter, so a quote inside it does
    # not open a literal that hides the call after it. Its text is not a call.
    source.write_text('auto r = R"(he said ")"; xTaskCreate(t, "raw", 4096, nullptr, 1, nullptr); auto q = "z";\n'
                      'auto d = u8R"x(xTaskCreate(f)" )x"; xTaskCreate(v, "delim", 1024, nullptr, 1, nullptr);\n'
                      'auto m = R"(\nxTaskCreateStatic(\n)";\n')
    scan = sb.scan_sources(root)
    assert [(item.where, item.name) for item in scan.sites] == [
        ("firmware/common/x.cpp:1", "raw"), ("firmware/common/x.cpp:2", "delim")], scan.sites
    assert scan.external == [], scan.external
    # Comment stripping uses the same literal rules, so a // inside a raw
    # string does not hide the rest of its line, and one after 4'096 counts.
    assert sb.strip_comments('R"(//)" x; 4\'0 // c') == 'R"(//)" x; 4\'0     '
    # A character literal right after a keyword is still a literal, so its
    # quote cannot open a string that hides the call after it.
    source.write_text("switch (c) { case'\"': xTaskCreate(t, \"kw\", 4096, nullptr, 1, nullptr); }"
                      " auto q = \"x\";\nreturn'\"'; xTaskCreate(u, \"ret\", 2048, nullptr, 1, nullptr); \"y\";\n"
                      # The digit of an encoding prefix does not start a number with a separator.
                      "auto e = u8'a'; xTaskCreate(v, \"u8\", 1024, nullptr, 1, nullptr); char d = 'z';\n")
    assert [(item.where, item.name) for item in sb.scan_sources(root).sites] == [
        ("firmware/common/x.cpp:1", "kw"), ("firmware/common/x.cpp:2", "ret"),
        ("firmware/common/x.cpp:3", "u8")], sb.scan_sources(root).sites
    assert sb.blank_literals("case'\"': 0x1'0'0 L'\"' u8\"a\"") == "case' ': 0x1'0'0 L' ' u8\" \""
    # A string right after a macro name, as in "%"PRIu32"\n", is still a string.
    assert sb.blank_literals('f("a"PRIu32"xTaskCreate(");') == 'f(" "PRIu32"            ");'

    # Each #if, #elif and #else starts a new branch of its group, groups nest,
    # and every branch is scanned. A directive inside a raw string, or on a
    # line continued from a directive, is not one.
    source.write_text("#if CONFIG_A\n"                                                # 1
                      "xTaskCreate(a, \"dup\", 4096, nullptr, 1, nullptr);\n"       # 2
                      "#elif CONFIG_B\n"                                               # 3
                      "xTaskCreate(b, \"dup\", 4096, nullptr, 1, nullptr);\n"       # 4
                      "  #  else\n"                                                    # 5
                      "auto r = R\"(\n#endif\n)\";\n"                              # 6-8
                      "xTaskCreate(c, \"dup\", 4096, nullptr, 1, nullptr);\n"       # 9
                      "#endif\n"                                                       # 10
                      "#ifdef X \\\n#else\n"                                        # 11-12
                      "#ifndef Y\n"                                                    # 13
                      "xTaskCreate(d, \"nest\", 4096, nullptr, 1, nullptr);\n"      # 14
                      "#endif\n"                                                       # 15
                      "xTaskCreate(e, \"nest\", 4096, nullptr, 1, nullptr);\n"      # 16
                      "#endif\n"                                                       # 17
                      "xTaskCreate(f, \"top\", 4096, nullptr, 1, nullptr);\n")      # 18
    sites = sb.scan_sources(root).sites
    name = "firmware/common/x.cpp"
    assert [(item.entry, item.branches) for item in sites] == [
        ("a", ((f"{name}:1", 0),)), ("b", ((f"{name}:1", 1),)), ("c", ((f"{name}:1", 2),)),
        ("d", ((f"{name}:11", 0), (f"{name}:13", 0))), ("e", ((f"{name}:11", 0),)), ("f", ())], sites
    assert sb.exclusive(sites[0], sites[1]) and sb.exclusive(sites[1], sites[2]) and sb.exclusive(sites[2], sites[0])
    assert not sb.exclusive(sites[3], sites[4]) and not sb.exclusive(sites[4], sites[3])
    assert not sb.exclusive(sites[0], sites[5]) and not sb.exclusive(sites[5], sites[0])
    # A line comment ending in a backslash goes on over the next line, so a
    # #else there is comment text and both calls share one branch.
    source.write_text("#if A\nxTaskCreate(a, \"c\", 4096, nullptr, 1, nullptr);\n// note \\\n#else\n"
                      "xTaskCreate(b, \"c\", 4096, nullptr, 1, nullptr);\n#endif\n")
    sites = sb.scan_sources(root).sites
    assert [item.branches for item in sites] == [((f"{name}:1", 0),)] * 2, sites
    assert not sb.exclusive(sites[0], sites[1])

    assert sb.constant("(4 + 4) * 1024") == 8192 and sb.constant("1 << 4") is None
    allowed = {sb.EXTERNAL_STACK_CONFIG: "y"}
    findings = sb.stack_memory_findings(allowed, ["firmware/common/x.cpp:2"])
    assert findings and "firmware/common/x.cpp:2" in findings[0]
    assert sb.stack_memory_findings({}, ["firmware/common/x.cpp:2"]) == []
    # The committed firmware only uses xTaskCreate, and the scan reads every stack.
    scan = sb.scan_sources(sb.ROOT)
    assert scan.external == []
    assert scan.sites and all(item.parsed and item.stack for item in scan.sites), scan.sites


def check_runtime_report() -> None:
    """`parquet mem` is answered on the board task and parquet_device waits for the heap line."""
    source = (sb.ROOT / "firmware" / "common" / "logger" / "src" / "os_logger.cpp").read_text()
    code = " ".join(source.split())
    assert 'std::strcmp(input.text, "parquet mem") == 0) report_runtime(input.received_mono_us, true);' in code
    # New fields go at the end so a reader of the older lines keeps working.
    assert '"nimble_host=%ld tcpip=%ld uptime_s=%lld esp_timer=%ld sys_evt=%ld "' in code
    assert '"os-upload=%ld\\n"' in code
    assert '"psram_min=%lu psram_largest=%lu\\n"' in code

    import parquet_device
    tasks = "DIAG tasks os-board=5000 parquet-sd=12000 os-lan=-1 os_ble_error=900"
    heap = "DIAG heap internal_free=1 internal_min=1 internal_largest=1 psram_largest=1"
    printed: list[str] = []
    with patch.object(parquet_device, "send_command") as send, \
            patch.object(parquet_device, "lines_until", return_value=iter([tasks, heap, "PARQUET ROW"])), \
            patch("builtins.print", side_effect=lambda line, **_: printed.append(line)):
        assert parquet_device.command(None, SimpleNamespace(text="parquet  mem", timeout=1)) == 0
    send.assert_called_once_with(None, "parquet mem")
    assert printed == [tasks, heap]


def check_no_allocation_hook() -> None:
    """No firmware code runs inside the allocations of other tasks (#297)."""
    import check_allocation_hooks as hooks
    findings, files = hooks.scan(sb.ROOT)
    assert findings == [] and files > 100, (findings, files)
    cases = {
        "firmware/common/x/src/a.cpp": 'extern "C" void esp_heap_trace_alloc_hook(void *, size_t, uint32_t) {}\n',
        "firmware/board/logger/b.c": "void esp_heap_trace_free_hook(void *p) {}\n",
        "firmware/board/logger/c.cpp": "heap_caps_register_failed_alloc_callback(report);\n",
        "firmware/board/sdkconfig.defaults": "CONFIG_HEAP_USE_HOOKS=y\n",
        "firmware/common/x/Kconfig": "    select HEAP_USE_HOOKS\n",
        "firmware/board/board.json": '{"sdkconfig": ["CONFIG_HEAP_USE_HOOKS=y"]}\n',
        "tools/idf-shared-sdkconfig.defaults": "CONFIG_HEAP_USE_HOOKS=y\n",
    }
    for name, text in cases.items():
        with tempfile.TemporaryDirectory(prefix="os-hook-check-") as directory:
            root = Path(directory).resolve()
            for path in (root / "firmware", root / "tools", (root / name).parent):
                path.mkdir(parents=True, exist_ok=True)
            with patch("builtins.print"):
                assert hooks.main([directory]) == 2, "an empty tree reads as clean"
                (root / name).write_text("// clean\n" + text)
                assert hooks.scan(root) == ([f"{name}:2"], 1), name
                assert hooks.main([directory]) == 1, name
                (root / name).write_text("// clean\n")
                assert hooks.main([directory]) == 0, name
    # A build folder of any name holds generated files and SDK code. A source
    # file or another folder with such a name is still read.
    setting = "CONFIG_HEAP_USE_HOOKS=y\n"
    for name, read in (("firmware/board/build/logger/sdkconfig", False),
                       ("firmware/board/build-clean/logger/sdkconfig", False),
                       ("firmware/board/managed_components/x/sdkconfig.defaults", False),
                       ("firmware/board/logger/build_info.cpp", True), ("firmware/board/rebuild/sdkconfig", True)):
        with tempfile.TemporaryDirectory(prefix="os-hook-check-") as directory:
            root = Path(directory).resolve()
            (root / name).parent.mkdir(parents=True)
            (root / name).write_text(setting)
            assert hooks.scan(root) == (([f"{name}:1"], 1) if read else ([], 0)), name
    # Mutants of the real files, the hook of #311 and its setting put back.
    for name, text in (("firmware/common/runtime/src/debug_log.cpp",
                        'extern "C" void IRAM_ATTR esp_heap_trace_alloc_hook(void *, size_t, uint32_t) {}\n'),
                       ("tools/idf-connectivity-sdkconfig.defaults", "CONFIG_HEAP_USE_HOOKS=y\n")):
        original = (sb.ROOT / name).read_text()
        with tempfile.TemporaryDirectory(prefix="os-hook-check-") as directory, patch("builtins.print"):
            copy = Path(directory).resolve() / name
            copy.parent.mkdir(parents=True)
            copy.write_text(original)
            assert hooks.main([directory]) == 0, name
            copy.write_text(original + text)
            assert hooks.main([directory]) == 1, name


def check_hook_symbol_in_image(root: Path) -> None:
    """An image with only the hook symbol fails. ESP-IDF declares the hook
    weak, so the linker keeps the definition as a weak symbol (#297)."""
    import check_idf_target
    for binding in (1, 2):
        elf = symbol_elf(root / "hook.elf", [("app_main", 0x42000000, 1, 1),
                                             ("esp_heap_trace_alloc_hook", 0x42000010, binding, 1)])
        assert check_idf_target.allocation_hooks(elf) == ["esp_heap_trace_alloc_hook"], binding
    # The linker keeps this function only when something calls it.
    elf = symbol_elf(root / "failed.elf", [("heap_caps_register_failed_alloc_callback", 0x42000010, 1, 1)])
    assert check_idf_target.allocation_hooks(elf) == ["heap_caps_register_failed_alloc_callback"]
    # A weak reference nothing defines is no hook.
    elf = symbol_elf(root / "clean.elf", [("app_main", 0x42000000, 1, 1), ("esp_heap_trace_free_hook", 0, 2, 0)])
    assert check_idf_target.allocation_hooks(elf) == []


def check_logger_hooks_traced(root: Path) -> None:
    """Every board logger main.cpp hands lambdas to oslogger::Hooks. The board
    and parquet-sd rules must trace them like the bringup and component ones
    (issue #198), for each logger found in the tree, so a new board is covered."""
    budgets = json.loads(sb.DEFAULT_BUDGETS.read_text())
    mains = sorted((sb.ROOT / "firmware").glob("esp-idf-*/logger/main.cpp"))
    assert len(mains) >= 3, "no board logger main.cpp found"
    lines = []
    for main in mains:
        where = f"{main.relative_to(sb.ROOT)}:1:1"
        lines.append(node(f"hook_{main.parent.parent.name}",
                          "{anonymous}::kHooks::{lambda(void*)#1}::_FUN(void*)", 16, where=where))
    graph = sb.load_ci([write_ci(root / "hooks.ci", lines)])
    for task_name in ("parquet-sd", "board"):
        rules = [rule for rule in budgets["tasks"][task_name]["indirect"]
                 if any(target.startswith("firmware/esp-idf-") for target in rule["to"])]
        assert rules, f"{task_name} has no board hook rule"
        for rule in rules:
            matched = {title for pattern in rule["to"] for title in sb.pattern_matches(graph, pattern)}
            for title in graph.functions:
                assert title in matched, f"{task_name} does not trace the hook {title}"


def check_exact_rules(root: Path) -> None:
    """An exact rule lists every value a pointer from a constant table can
    hold, so its calls do not use up the depth, and a pattern that matches
    nothing fails the check and refuses --write-budgets (#254)."""
    ci = write_ci(root / "exact.ci", [
        node("task", "void task(void*)", 16),
        node("poll", "void poll()", 32),
        node("hook", "void hook()", 48),
        node("table", "void table()", 64),
        node("entry", "void entry()", 80),
        node("read", "void read()", 1000),
        edge("task", "poll"), edge("poll", "__indirect_call"), edge("hook", "table"),
        edge("table", "__indirect_call"), edge("entry", "__indirect_call"),
    ])
    graph = sb.load_ci([ci])
    specs = [{"from": ["poll"], "to": ["hook"]}, {"from": ["table"], "to": ["entry"]},
             {"from": ["entry"], "to": ["read"]}]
    counted = sb.analyse(graph, ["task"], sb.indirect_rules(graph, specs), 2)
    assert counted.worst == 16 + 32 + 48 + 64 + 80 and counted.unresolved_indirect == 1, counted
    exact = [specs[0], *({**spec, "exact": True} for spec in specs[1:])]
    rules = sb.indirect_rules(graph, exact)
    assert rules[1] == sb.IndirectRule(frozenset({"table"}), ["entry"], True), rules
    result = sb.analyse(graph, ["task"], rules, 2)
    assert result.worst == 16 + 32 + 48 + 64 + 80 + 1000 and result.unresolved_indirect == 0, result
    assert sb.analyse(graph, ["task"], rules, 1).worst == result.worst, "exact calls use no depth"
    # An exact target does not hide a counted call past the depth.
    mixed = sb.indirect_rules(graph, [*exact, {"from": ["entry"], "to": ["hook"]}])
    assert sb.analyse(graph, ["task"], mixed, 1).unresolved_indirect == 1

    build, budgets = make_build(root, {".flash.text": 0, ".dram0.bss": 0})
    budgets["images"]["fake/app"]["tasks"] = {"main": {"budget": 4096, "indirect": [
        {"exact": True, "from": ["main_task"], "to": ["gone"]}]}}
    path = root / "exact.json"
    path.write_text(json.dumps(budgets))
    code, out, err = run(["--budgets", str(path), "--check"], sites=[])
    assert code == 1 and "Rule check failed. main: the rule pattern gone matches nothing" in out, out
    assert "fake/app indirect rule: main: the rule pattern gone matches nothing" in err, err
    code, _, err = run(["--budgets", str(path), "--write-budgets"], sites=[])
    assert code == 2 and "fix the indirect rules" in err, err
    assert json.loads(path.read_text()) == budgets, "a refused write leaves the file"
    budgets["images"]["fake/app"]["tasks"]["main"]["indirect"][0]["to"] = ["leaf"]
    path.write_text(json.dumps(budgets))
    code, out, err = run(["--budgets", str(path), "--check"], sites=[])
    assert code == 0 and "Exact rule check" not in out, err


# The GCC name and file of the function behind each Sources callback member
# that a board's module entries call, the collect reads from the board builds
# of 2026-12-17 and the init calls of #17. The real build check fails when a
# rule pattern matches nothing, so a rename shows there.
M5 = "firmware/esp-idf-cores3/bringup/m5_sources.h"
CORES3_LOGGER = "firmware/esp-idf-cores3/bringup/telemetry_logger.cpp"
WAVESHARE_MAIN = "firmware/esp-idf-waveshare-sim7670g/logger/main.cpp"
SOURCE_READS = {
    "esp-idf-cores3": {
        "read_imu": ("board_modules::ImuRead telemetry::m5_sources::read_imu()", M5),
        "read_light": ("static constexpr board_modules::LightRead telemetry::{anonymous}::<lambda()>::_FUN()",
                       CORES3_LOGGER),
        "read_power": ("board_modules::PowerRead telemetry::m5_sources::read_supply()", M5),
        "probe_pms": ("bool telemetry::probe_pms()", "firmware/esp-idf-cores3/bringup/main.cpp"),
        "start_light": ("bool telemetry::{anonymous}::start_light()", CORES3_LOGGER),
    },
    "esp-idf-waveshare-sim7670g": {
        "read_gauge": ("telemetry::contract::BatteryHealth {anonymous}::read_gauge(int64_t)", WAVESHARE_MAIN),
        "check_gauge_reset": ("void {anonymous}::check_gauge_reset()", WAVESHARE_MAIN),
        "check_thresholds": ("bool {anonymous}::check_thresholds()", WAVESHARE_MAIN),
        "start_sen63c": ("bool {anonymous}::start_sen63c()", WAVESHARE_MAIN),
        "start_sps30": ("bool {anonymous}::start_sps30()", WAVESHARE_MAIN),
    },
    "esp-idf-crowpanel-epaper": {
        "start_sensor": ("bool {anonymous}::start_sen63c()", "firmware/esp-idf-crowpanel-epaper/logger/main.cpp"),
    },
    "esp-idf-waveshare-epaper-397": {
        "start_sensor": ("bool {anonymous}::start_sen63c()", "firmware/esp-idf-waveshare-epaper-397/logger/main.cpp"),
    },
}


@dataclass
class ModuleTable:
    entries: list[str]  # Module::collect functions in table order
    calls: dict[str, set[str]]  # collect or init entry to the Sources callback members it calls
    inits: list[str]  # Module::init functions other than nullptr
    pointers: set[str]  # every Sources callback member


def module_table(header: Path) -> ModuleTable:
    """Every `.collect` and `.init` value of a board table must be a plain
    function defined in the header, so a lambda or a pointer from elsewhere
    cannot slip past the rules. Each entry's body is scanned for the Sources
    callback members it calls."""
    text = sb.strip_comments(header.read_text())
    sources = re.search(r"struct Sources \{(.*?)\n\};", text, re.S)
    pointers = set(re.findall(r"\(\s*\*\s*(\w+)\s*\)\s*\(", sources.group(1))) if sources else set()
    defined = set(re.findall(r"^(?:inline |static |\[\[nodiscard\]\] )*[A-Za-z_][\w:<>, ]*?[\s*&](\w+)\([^;]*?\)\s*\{",
                             text, re.M))
    values: dict[str, list[str]] = {"collect": [], "init": []}
    for field_name, value in re.findall(r"\.(collect|init)\s*=\s*([^,}]*)", text):
        value = value.strip()
        if field_name == "init" and value == "nullptr":
            continue
        assert re.fullmatch(r"\w+", value) and value in defined, (
            f"{header}: .{field_name} = {value} must name a function defined in this header")
        values[field_name].append(value)
    calls = {}
    for entry in values["collect"] + values["init"]:
        body = re.search(rf"\b{entry}\([^)]*\)\s*\{{(.*?)\n\}}", text, re.S)
        assert body, f"{header}: no body for {entry}"
        calls[entry] = pointers & set(re.findall(r"\.\s*(\w+)\s*\(", body.group(1)))
    return ModuleTable(values["collect"], calls, values["init"], pointers)


def check_module_table_parser(root: Path) -> None:
    """The parser fails on a lambda entry and reports each callback an entry
    calls, so a second read in one entry is seen (#266 review)."""
    header = root / "sensor_modules.h"
    good = """struct Sources {
  int (*read_a)() = nullptr;
  int (*read_b)() = nullptr;
  bool bus_ready = false;
  bool (*start_c)() = nullptr;
};
inline void collect_a(oslogger::Row &row, std::int64_t, void *context) {
  write_a(row, sources_of(context).read_a());
  write_b(row, sources_of(context).read_b());
}
inline std::expected<void, InitErrorCode> init_a(void *context) {
  if (!sources_of(context).start_c())
    return std::unexpected(InitErrorCode{});
  return {};
}
table = {{.procedure = a, .init = init_a, .collect = collect_a, .context = &sources},
         {.procedure = b, .init = nullptr, .collect = collect_a, .context = &sources}};
"""
    header.write_text(good)
    table = module_table(header)
    assert table.entries == ["collect_a", "collect_a"] and table.inits == ["init_a"], table
    assert table.calls == {"collect_a": {"read_a", "read_b"}, "init_a": {"start_c"}}, table
    assert table.pointers == {"read_a", "read_b", "start_c"}, table
    for bad in (".collect = [](oslogger::Row &, std::int64_t, void *) {}", ".collect = other::collect_b",
                ".collect = collect_missing", ".init = [](void *) { return ok; }"):
        header.write_text(good.replace(".collect = collect_a, .context", f"{bad}, .context", 1))
        try:
            module_table(header)
        except AssertionError as error:
            assert "must name a function defined in this header" in str(error), error
        else:
            raise AssertionError(f"the parser accepts {bad}")


def unmatched_exact(graph: sb.Graph, specs: list) -> list[str]:
    return [pattern for spec in specs if isinstance(spec, dict) and spec.get("exact")
            for pattern in spec["from"] + spec["to"] if not sb.pattern_matches(graph, pattern)]


def check_module_tables_traced(root: Path) -> None:
    """Each board's board task follows its static constexpr sensor module
    table and the Sources reads behind it (#254). For every module entry, and
    for every Sources callback each entry calls, a planted frame of the whole
    committed budget must be reached through the committed rules, from the
    board task for an entry and from that same entry for a read. With only the
    rules main had before (no image rules), the planted entries pass, which is
    the gap the rules close. Each Module::init needs an exact rule from
    ossensor::init_module, and each Sources callback an init calls an exact
    rule from that init (#17)."""
    budgets = json.loads(sb.DEFAULT_BUDGETS.read_text())
    headers = sorted((sb.ROOT / "firmware").glob("esp-idf-*/*/sensor_modules.h"))
    assert len(headers) >= 4, "no board sensor_modules.h found"
    board_task = budgets["tasks"]["board"]
    depth = int(board_task.get("indirect_depth", 2))
    for header in headers:
        board = header.parent.parent.name
        relative = header.relative_to(sb.ROOT).as_posix()
        base = header.parent.relative_to(sb.ROOT).as_posix()
        images = [name for name, spec in budgets["images"].items()
                  if spec["build"] == f"{header.parent.parent.relative_to(sb.ROOT).as_posix()}/build/"
                  f"{header.parent.name}"]
        assert images, f"{relative}: no image in tools/stack_budget.json builds this table"
        table = module_table(header)
        assert table.entries, f"{relative}: no .collect entries"
        reads = SOURCE_READS.get(board, {})
        called = set().union(*table.calls.values())
        assert called == set(reads), (
            f"{relative}: the entries call the Sources callbacks {sorted(called)}, SOURCE_READS and the board "
            f"rules in tools/stack_budget.json name {sorted(reads)}")
        for image in images:
            spec = budgets["images"][image]["tasks"]["board"]
            budget = spec["budget"]
            for rule in spec.get("indirect", []):
                if any("board_modules::" in pattern for pattern in rule["from"]):
                    assert rule.get("exact") is True, f"{image}: a module table rule must be exact, {rule['from']}"

            def graph_with(planted: str | None) -> sb.Graph:
                lines = [
                    node("board_task", "void {anonymous}::board_task(void*)", 64, where=f"{base}/main.cpp:1:1"),
                    node("poll", "bool oslogger::poll()", 64, where="firmware/common/logger/src/os_logger.cpp:1:1"),
                    node("hook", "void {anonymous}::collect(oslogger::Row&, int64_t, int64_t, void*)", 48,
                         where=f"{base}/main.cpp:2:1"),
                    node("table", "void board_modules::collect(std::span<const ossensor::Module>, oslogger::Row&, "
                         "int64_t)", 48, where=f"{relative}:9:1"),
                    # GCC prints the parameter as declared, inside namespace ossensor.
                    node("init_module", "std::expected<void, ossensor::InitErrorCode> "
                         "ossensor::init_module(const Module&)", 32,
                         where="firmware/common/logger/src/os_sensor_module.h:62:1"),
                    edge("board_task", "poll"), edge("poll", "__indirect_call"), edge("hook", "table"),
                    edge("table", "__indirect_call"), edge("init_module", "__indirect_call"),
                ]
                for entry in dict.fromkeys(table.entries + table.inits):
                    signature = (f"void board_modules::{entry}(oslogger::Row&, int64_t, void*)"
                                 if entry in table.entries else
                                 f"std::expected<void, ossensor::InitErrorCode> board_modules::{entry}(void*)")
                    lines.append(node(entry, signature, budget if planted == entry else 32, where=f"{relative}:20:1"))
                    if table.calls.get(entry):
                        lines.append(edge(entry, "__indirect_call"))
                for member, (name, where) in reads.items():
                    lines.append(node(f"read_{member}", name, budget if planted == f"read_{member}" else 48,
                                      where=f"{where}:1:1"))
                return sb.load_ci([write_ci(root / f"{board}.ci", lines)])

            def rules(graph: sb.Graph, with_image: bool = True) -> list[sb.IndirectRule]:
                return sb.indirect_rules(graph, budgets["shared_indirect"] + board_task["indirect"]
                                         + (spec.get("indirect", []) if with_image else []))

            gaps = 0
            for entry in dict.fromkeys(table.entries):
                graph = graph_with(entry)
                assert unmatched_exact(graph, spec.get("indirect", [])) == [], (image, entry)
                worst = sb.analyse(graph, ["board_task"], rules(graph), depth).worst
                assert worst > budget, f"{image}: a {budget} B frame in {entry} is not traced"
                blind = sb.analyse(graph, ["board_task"], rules(graph, with_image=False), depth).worst
                assert blind < budget, f"{image}: the rules before #254 already trace {entry}"
                gaps += 1
                # Each callback the entry calls, reached from that entry, so a
                # second read in one entry needs its own rule.
                for member in sorted(table.calls[entry]):
                    graph = graph_with(f"read_{member}")
                    worst = sb.analyse(graph, [entry], rules(graph), depth).worst
                    assert worst > budget, f"{image}: {entry} calls Sources.{member}, no exact rule reaches it"
            for init in dict.fromkeys(table.inits):
                graph = graph_with(init)
                assert unmatched_exact(graph, spec.get("indirect", [])) == [], (image, init)
                worst = sb.analyse(graph, ["init_module"], rules(graph), depth).worst
                assert worst > budget, (f"{image}: Module::init {init} needs an exact rule from "
                                        "ossensor::init_module on the task that runs it")
                for member in sorted(table.calls[init]):
                    graph = graph_with(f"read_{member}")
                    worst = sb.analyse(graph, [init], rules(graph), depth).worst
                    assert worst > budget, f"{image}: {init} calls Sources.{member}, no exact rule reaches it"
            assert gaps, f"{image}: no planted frame shows the gap the rules close"


def check_committed_budgets() -> None:
    budgets = json.loads(sb.DEFAULT_BUDGETS.read_text())
    policy = budgets["policy"]
    # The parts are read from one SDK commit, so a new SDK needs them read again.
    assert sb.reserve_bytes(policy) == sum(part["bytes"] for part in policy["reserve_parts"])
    assert all(part["source"] for part in policy["reserve_parts"])
    lock = (sb.ROOT / "tools" / "idf-dependencies.lock").read_text()
    assert f"ESP_IDF_COMMIT={policy['reserve_sdk']}" in lock, "read the reserve parts in the new SDK"
    assert all(budgets["no_frame"].values()) and all(budgets["moves_stack"].values())
    # The interrupt frame and the two words the level 1 vector writes below it.
    assert sb.reserve_bytes(policy) == 608
    patterns = {pattern for spec in budgets["images"].values() for pattern in spec["unmatched"]}
    for pattern in patterns:
        assert any(pattern not in spec["unmatched"] for spec in budgets["images"].values()), f"{pattern} is in no image"
    for name, spec in budgets["images"].items():
        assert "ipc" in spec["tasks"], f"{name} does not track the ipc tasks"
        for task_name, task in spec["tasks"].items():
            assert task_name in budgets["tasks"], f"{name} names an undefined task {task_name}"
            assert "budget" in task and "measured" in task, f"{name} {task_name} has no budget"
            assert task["budget"] >= task["measured"], f"{name} {task_name} budget below measured"
            if "stack_bytes" in task and "budget" in task:
                assert task["budget"] + policy["reserve_bytes"] <= task["stack_bytes"], f"{name} {task_name}"
        for section, budget in spec["sections"].items():
            assert budget >= spec["sections_measured"][section], f"{name} {section}"


def main() -> None:
    with tempfile.TemporaryDirectory() as raw:
        root = Path(raw)
        (root / "graph").mkdir()
        (root / "cli").mkdir()
        (root / "src").mkdir()
        check_graph(root / "graph")
        (root / "alias").mkdir()
        check_aliases_and_cycles(root / "alias")
        check_cli(root / "cli")
        (root / "scrub").mkdir()
        check_scrub(root / "scrub")
        check_internal_stacks(root / "src")
    for check in (check_elf_symbols, check_linked_names, check_undecoded_code, check_skipped_calls,
                  check_rules_under, check_impossible_calls, check_dispatch, check_committed_dispatch,
                  check_grouped_failures,
                  check_reserve_and_no_frame, check_rom_version, check_added_functions, check_unnamed_neighbour,
                  check_hook_symbol_in_image, check_prebuilt_frames,
                  check_literal_calls, check_null_literal, check_unmatched_rules, check_impossible_paths):
        with tempfile.TemporaryDirectory() as raw:
            check(Path(raw))
    check_runtime_report()
    check_no_allocation_hook()
    check_committed_budgets()
    with tempfile.TemporaryDirectory() as raw:
        check_logger_hooks_traced(Path(raw))
    with tempfile.TemporaryDirectory() as raw:
        check_exact_rules(Path(raw))
    with tempfile.TemporaryDirectory() as raw:
        check_module_table_parser(Path(raw))
    with tempfile.TemporaryDirectory() as raw:
        check_module_tables_traced(Path(raw))
    print("stack_budget tests passed")


if __name__ == "__main__":
    faulthandler.dump_traceback_later(120, exit=True)
    main()
