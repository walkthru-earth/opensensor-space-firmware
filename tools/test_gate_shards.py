"""Host tests for the CI shards of the host gate, tools/gate.sh --shard N/M.

gate.sh runs from a scratch tree whose `pixi` only records its arguments, so
no gate task starts. The real shard map must split the task list with every
task in exactly one shard, in list order and with its flags. Each defect of
the map and each bad --shard value is planted on a scratch copy and must stop
the gate before any task runs. The CI host-gate matrix must list every shard
of the map and pass its own index and the job count.
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

import yaml

ROOT = Path(__file__).resolve().parent.parent
GATE = ROOT / "tools/gate.sh"
SHARDS = ROOT / "tools/gate_shards.txt"
FAILURES: list[str] = []


def require(condition: bool, message: str) -> None:
    if not condition:
        FAILURES.append(message)


def gate_tasks() -> list[str]:
    """Every entry of the tasks list in gate.sh, flags included."""
    text = GATE.read_text()
    block = text.split("tasks=(\n", 1)[1].split("\n)\n", 1)[0]
    return re.findall(r'^  "([^"]+)"', block, re.M)


class Tree:
    """A scratch copy of gate.sh, its shard map and pixi.toml, with a fake pixi."""

    def __init__(self, base: Path) -> None:
        self.base = base
        (base / "tools").mkdir()
        (base / "bin").mkdir()
        shutil.copy2(GATE, base / "tools/gate.sh")
        shutil.copy2(SHARDS, base / "tools/gate_shards.txt")
        shutil.copy2(ROOT / "pixi.toml", base / "pixi.toml")
        self.calls = base / "calls.log"
        fake = base / "bin/pixi"
        fake.write_text(f'#!/bin/sh\nshift\nprintf "%s\\n" "$*" >> "{self.calls}"\n')
        fake.chmod(0o755)

    def shards(self, text: str) -> None:
        (self.base / "tools/gate_shards.txt").write_text(text)

    def run(self, *args: str) -> tuple[int, str, list[str]]:
        self.calls.unlink(missing_ok=True)
        env = dict(os.environ, PATH=f"{self.base / 'bin'}{os.pathsep}{os.environ['PATH']}")
        done = subprocess.run(["bash", str(self.base / "tools/gate.sh"), *args],
                              capture_output=True, text=True, env=env, timeout=120)
        calls = self.calls.read_text().splitlines() if self.calls.exists() else []
        return done.returncode, done.stdout + done.stderr, calls


def shard_count(text: str) -> int:
    return max(int(line.split()[0]) for line in text.splitlines()
               if line.strip() and not line.lstrip().startswith("#"))


def test_split(tree: Tree, tasks: list[str], count: int) -> None:
    status, out, full = tree.run("--keep-going")
    require(status == 0 and full == tasks, f"a full run calls every task in list order, status {status}\n{out[-400:]}")
    seen: list[str] = []
    for index in range(1, count + 1):
        status, out, calls = tree.run("--keep-going", "--shard", f"{index}/{count}")
        require(status == 0 and calls, f"shard {index}/{count} runs, status {status}\n{out[-400:]}")
        require(calls == [t for t in tasks if t in calls], f"shard {index} keeps list order and flags")
        require(f"summary shard {index}/{count}," in out, f"shard {index} names itself in the summary")
        seen += calls
    require(sorted(seen) == sorted(tasks), "the shards together run every task exactly once")
    status, _, calls = tree.run("--shard=1/" + str(count))
    require(status == 0 and calls and set(calls) <= set(tasks), "--shard=N/M is accepted")


def test_bad_maps(tree: Tree, text: str, count: int) -> None:
    first = next(line for line in text.splitlines() if line[:1].isdigit())
    shard, task, seconds = first.split()
    other = str(count if shard != str(count) else 1)
    cases = {
        "a task in no shard": (text.replace(first + "\n", ""), f"{task} is in no shard"),
        "a task in two shards": (text + f"{other} {task} 1\n", f"{task} is in shard {shard} and shard {other}"),
        "a line naming no gate task": (text + f"{shard} no-such-test 1\n", "no-such-test is in a shard but not in the gate"),
        "a line without seconds": (text.replace(first, f"{shard} {task}"), "is not <shard> <task> <seconds>"),
        "shard zero": (text.replace(first, f"0 {task} {seconds}"), "is not <shard> <task> <seconds>"),
        "an empty shard": (text.replace(first, f"{count + 2} {task} {seconds}"), f"shard {count + 1} is empty"),
    }
    for name, (planted, message) in cases.items():
        tree.shards(planted)
        status, out, calls = tree.run("--keep-going")
        require(status == 1 and message in out and not calls,
                f"{name} stops the gate before any task, status {status}\n{out[-400:]}")
    (tree.base / "tools/gate_shards.txt").unlink()
    status, out, calls = tree.run()
    require(status == 1 and "cannot read" in out and not calls, "a missing shard map stops the gate")
    tree.shards(text)


def test_bad_args(tree: Tree, count: int) -> None:
    for args in (["--shard", f"1/{count + 1}"], ["--shard", f"{count + 1}/{count}"], ["--shard", f"0/{count}"],
                 ["--shard", "x"], ["--shard", f"1/{count}/1"], ["--shard"], ["--fast"]):
        status, out, calls = tree.run(*args)
        require(status == 2 and not calls, f"{' '.join(args)} exits 2 before any task, status {status}\n{out[-300:]}")


def test_ci(count: int) -> None:
    ci = yaml.safe_load((ROOT / ".github/workflows/ci.yml").read_text())
    job = ci["jobs"]["host-gate"]
    strategy = job.get("strategy", {})
    require(strategy.get("matrix", {}).get("shard") == list(range(1, count + 1)),
            f"ci.yml host-gate matrix lists shards 1 to {count} in order")
    require(strategy.get("fail-fast") is False, "every shard reports when one fails")
    step = next((s for s in job["steps"] if s.get("name") == "Run host gate"), {})
    env = step.get("env", {})
    require(env.get("SHARD_INDEX") == "${{ strategy.job-index }}" and env.get("SHARD_TOTAL") == "${{ strategy.job-total }}",
            "the gate step takes its shard from the job index and count")
    require('--shard "${shard}"' in step.get("run", "") and "--keep-going" in step.get("run", ""),
            "the gate step runs its shard with --keep-going")
    # Pinned exactly, so raising either limit to hide a slow shard is caught.
    # Rebalance tools/gate_shards.txt instead.
    require(step.get("timeout-minutes") == 20, "each shard keeps exactly a 20 minute step")
    require(job.get("timeout-minutes") == 25, "each shard job keeps exactly a 25 minute limit")
    require("host-gate" in ci["jobs"]["ci-result"]["needs"], "CI result needs every host gate shard")


def main() -> int:
    tasks = gate_tasks()
    text = SHARDS.read_text()
    count = shard_count(text)
    with tempfile.TemporaryDirectory() as scratch:
        tree = Tree(Path(scratch))
        test_split(tree, tasks, count)
        test_bad_maps(tree, text, count)
        test_bad_args(tree, count)
    test_ci(count)
    for failure in FAILURES:
        print(f"FAIL {failure}")
    if FAILURES:
        return 1
    print(f"PASS gate shards: {len(tasks)} tasks in {count} shards, each map defect and bad --shard refused, CI matrix matches")
    return 0


if __name__ == "__main__":
    sys.exit(main())
