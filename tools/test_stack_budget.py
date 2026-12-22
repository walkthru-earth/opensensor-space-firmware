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
    # `bbci` at 0x26) starts no decode, so the call it lands in stays, and so
    # does a call no in-step instruction overlaps (after_jump).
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
    assert graph.functions["printer"].calls == {"missed", "kept", "after_jump", "cold"}, \
        graph.functions["printer"].calls
    assert asked == [0x50000010], [hex(address) for address in asked]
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
    assert rules == [(frozenset({"dispatch"}), ["hook_a"], False)]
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
    assert loose == [(None, ["relay"], False)]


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
    assert [frame for _, frame in result.path] == [8, 1000, 16, 900], result.path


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
    assert rules[1] == (frozenset({"table"}), ["entry"], True), rules
    result = sb.analyse(graph, ["task"], rules, 2)
    assert result.worst == 16 + 32 + 48 + 64 + 80 + 1000 and result.unresolved_indirect == 0, result
    assert sb.analyse(graph, ["task"], rules, 1).worst == result.worst, "exact calls use no depth"
    # An exact target does not hide a counted call past the depth.
    mixed = sb.indirect_rules(graph, [*exact, {"from": ["entry"], "to": ["hook"]}])
    assert sb.analyse(graph, ["task"], mixed, 1).unresolved_indirect == 1
    assert sb.exact_rule_findings(graph, "board", exact) == []
    stale = [{"exact": True, "from": ["table"], "to": ["entry", "gone"]}, {"from": ["nothing"], "to": ["read"]}]
    assert sb.exact_rule_findings(graph, "board", stale) == [
        "board: the exact rule to pattern gone matches nothing, update it if the function was renamed, "
        "removed or inlined"]

    build, budgets = make_build(root, {".flash.text": 0, ".dram0.bss": 0})
    budgets["images"]["fake/app"]["tasks"] = {"main": {"budget": 4096, "indirect": [
        {"exact": True, "from": ["main_task"], "to": ["gone"]}]}}
    path = root / "exact.json"
    path.write_text(json.dumps(budgets))
    code, out, err = run(["--budgets", str(path), "--check"], sites=[])
    assert code == 1 and "Exact rule check failed. main: the exact rule to pattern gone" in out, out
    assert "fake/app indirect rule: main: the exact rule to pattern gone" in err, err
    code, _, err = run(["--budgets", str(path), "--write-budgets"], sites=[])
    assert code == 2 and "fix the exact indirect rules" in err, err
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
        "read_rtc": ("board_modules::RtcRead telemetry::m5_sources::read_rtc()", M5),
        "read_touch": ("board_modules::TouchRead telemetry::m5_sources::read_touch()", M5),
        "probe_pms": ("bool telemetry::probe_pms()", "firmware/esp-idf-cores3/bringup/main.cpp"),
        "start_light": ("bool telemetry::{anonymous}::start_light()", CORES3_LOGGER),
    },
    "esp-idf-waveshare-sim7670g": {
        "settings": ("config::Settings config::get()", "firmware/common/runtime/src/device_config.cpp"),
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
                assert sb.exact_rule_findings(graph, "board", spec.get("indirect", [])) == [], (image, entry)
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
                assert sb.exact_rule_findings(graph, "board", spec.get("indirect", [])) == [], (image, init)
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
    for name, spec in budgets["images"].items():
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
