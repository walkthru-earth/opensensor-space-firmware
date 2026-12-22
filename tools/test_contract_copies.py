"""Host gate for the copies of outside contracts (tools/contract_copies.json).

The checkout must pass, and each broken copy of it must fail with its own
message. Then update_contract_copies.py runs on a scratch copy against a small
upstream repository made from the copies. It has no Node and no network, so
the case files are skipped here. Run with `pixi run contract-copies-test`.
"""

from __future__ import annotations

import contextlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

import check_contract_copies as gate
import update_contract_copies as updater

FIXTURES = updater.FIXTURES


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"contract-copies-test: {message}")


def scratch(directory: Path) -> Path:
    """The files the check and the update read, copied out of the checkout."""
    root = directory / "repo"
    for folder in (*gate.FOLDERS, FIXTURES, updater.TEMPLATES):
        shutil.copytree(gate.ROOT / folder, root / folder)
    names = {gate.MANIFEST.as_posix()} | {n for s in gate.load(gate.ROOT)["sources"] for n in s["named_in"]}
    for name in names:
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(gate.ROOT / name, root / name)
    return root


def append(name: str):
    def edit(root: Path) -> None:
        with (root / name).open("a") as out:
            out.write("\n")
    return edit


def manifest(change):
    def edit(root: Path) -> None:
        document = gate.load(root)
        change(document)
        (root / gate.MANIFEST).write_text(json.dumps(document))
    return edit


def one_mention(root: Path) -> None:
    """One of the two commit mentions stays at an old commit."""
    path = root / "tools/footer_contract.py"
    commit = gate.load(root)["sources"][0]["commit"]
    path.write_text(path.read_text().replace(commit, "0" * 40, 1))


def new_folder(root: Path) -> None:
    (root / "tools/geoparquet/v3.0.0").mkdir()
    (root / "tools/geoparquet/v3.0.0/schema.json").write_text("{}")


def check_mutations() -> None:
    old = manifest(lambda d: d["sources"][0].update(commit="0" * 40))
    mutations = {
        "a changed copy": (append(f"{gate.STAC}/v0.1.0/template.json"), "listed as"),
        "a missing copy": (lambda r: (r / gate.STAC / "v0.1.0/schema.json").unlink(), "is missing"),
        "an extra file": (lambda r: (r / gate.STAC / "new.json").write_text("{}"), "is not listed"),
        "a new folder": (new_folder, "v3.0.0/schema.json is not listed"),
        "a removed source": (manifest(lambda d: d["sources"].pop()), "is not listed"),
        "no source at all": (manifest(lambda d: d["sources"].clear()), "is not listed"),
        "a short commit": (manifest(lambda d: d["sources"][0].update(commit="732983f0")), "is not 40 hex"),
        "links at another commit": (old, "links to"),
        "a notice with another commit": (old, "THIRD_PARTY_NOTICES.md names"),
        "one of two mentions left behind": (one_mention, "footer_contract.py names"),
        "a changed STAC fixture": (append(f"{FIXTURES}/json-schema/profile.json"), "differs from"),
    }
    for name, (edit, message) in mutations.items():
        with tempfile.TemporaryDirectory(prefix="os-contract-copies-") as temporary:
            root = scratch(Path(temporary))
            require(not gate.problems(root), "the unedited scratch copy fails")
            edit(root)
            require(any(message in problem for problem in gate.problems(root)), f"{name} passes")
            print(f"PASS rejects {name}")


def git(repo: Path, *arguments: str) -> str:
    identity = ["-c", "user.name=test", "-c", "user.email=test@example.org", "-c", "commit.gpgsign=false"]
    return subprocess.run(["git", "-C", str(repo), *identity, *arguments], check=True,
                          capture_output=True, text=True).stdout.strip()


def commit_all(repo: Path) -> str:
    git(repo, "add", "-A")
    git(repo, "commit", "-qm", "test")
    return git(repo, "rev-parse", "HEAD")


def upstream(directory: Path) -> Path:
    """A stac-opensensor stand in with the copied files at their own paths."""
    repo = directory / "upstream"
    for folder in (*updater.UPSTREAM_FOLDERS, "templates"):
        shutil.copytree(gate.ROOT / FIXTURES / folder, repo / folder)
    source = gate.load(gate.ROOT)["sources"][0]
    for name, entry in source["files"].items():
        (repo / entry["from"]).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(gate.ROOT / source["folder"] / name, repo / entry["from"])
    (repo / "PROFILE.md").write_text(
        "[file](registry/scales.json) [folder](registry) [part](registry/scales.json#a) "
        "[page](#top) [web](https://example.org/a)\n")
    (repo / "scripts").mkdir()
    for script in ("canonical.mjs", "portolan.mjs"):
        (repo / "scripts" / script).write_text("// first\n")
    git(repo, "init", "-q")
    return repo


def snapshot(root: Path) -> dict[str, bytes]:
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def run(root: Path, repo: Path, commit: str, skip_cases: bool = True) -> tuple[list[str], str]:
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        changed = updater.update(root, repo, commit, skip_cases)
    return changed, out.getvalue()


def refused(root: Path, repo: Path, commit: str, message: str, skip_cases: bool = True) -> None:
    before = snapshot(root)
    try:
        run(root, repo, commit, skip_cases)
    except updater.Refused as reason:
        require(message in str(reason), f"refused for another reason, {reason}")
        require(snapshot(root) == before, f"a refusal wrote files, {message}")
        print(f"PASS update refuses, {message}")
        return
    raise SystemExit(f"contract-copies-test: the update accepts it, {message}")


def check_update() -> None:
    with tempfile.TemporaryDirectory(prefix="os-contract-update-") as temporary:
        root, repo = scratch(Path(temporary)), upstream(Path(temporary))
        first = commit_all(repo)

        def only_cases_left() -> None:
            left = [p for p in gate.problems(root) if not p.startswith(updater.CASES)]
            require(not left, f"the check fails after an update, {left}")
            sums = (root / FIXTURES / "SHA256SUMS").read_text().splitlines()
            for digest, name in (line.split("  ", 1) for line in sums):
                require(gate.digest(root / FIXTURES / name) == digest, f"SHA256SUMS is wrong for {name}")

        run(root, repo, first)
        only_cases_left()
        base = f"https://github.com/walkthru-earth/stac-opensensor/%s/{first}/registry"
        want = (f"[file]({base % 'blob'}/scales.json) [folder]({base % 'tree'}) [part]({base % 'blob'}/scales.json#a) "
                "[page](#top) [web](https://example.org/a)\n")
        require((root / gate.STAC / "PROFILE.md").read_text() == want, "PROFILE.md links are wrong")
        at_first = snapshot(root)
        changed, text = run(root, repo, first)
        require(not changed and "nothing changed" in text and snapshot(root) == at_first, "a second run changes files")
        print("PASS update moves every copy, and a second run changes nothing")

        # A new commit with another scale, script and board template.
        path = repo / "registry/scales.json"
        scales = json.loads(path.read_text())
        scales["scales"]["who-2021-pm25"]["test"] = True
        path.write_text(json.dumps(scales))
        (repo / "scripts/canonical.mjs").write_text("// second\n")
        board = "m5stack-cores3"
        footer = json.loads((repo / f"footers/{board}.json").read_text())
        template = repo / f"templates/{board}/{footer['dictionary']['sha256']}.json"
        footer["dictionary"]["sha256"] = "a" * 64
        (repo / f"footers/{board}.json").write_text(json.dumps(footer))
        template.rename(template.with_name("a" * 64 + ".json"))
        second = commit_all(repo)
        (repo / "registry/properties.json").write_text("edited, not committed")

        changed, text = run(root, repo, second)
        only_cases_left()
        require("desc WOULD MOVE" in text and board in text, "a changed scale gives no desc warning")
        require("edited" not in (root / gate.STAC / "registry/properties.json").read_text(),
                "the update reads the working tree")
        generator = (root / FIXTURES / "generate_cases.mjs").read_text()
        require("a" * 64 in generator and updater.sha256(b"// second\n") in generator,
                "generate_cases.mjs names the old template or script")
        require(any(line.startswith("removed ") for line in changed), "the old template stays")
        print("PASS update warns about desc, moves a template and reads only the commit")

        _, text = run(root, repo, first)
        require(snapshot(root) == at_first, "a move forward and back is not byte equal")
        print("PASS update forward and back gives the same bytes")

        refused(root, repo, first[:12], "is not a full commit id")
        refused(root, repo, "main", "is not a full commit id")
        refused(root, repo, "0" * 40, "has no commit")
        refused(root, Path(temporary) / "repo/tools", first, "is not a git checkout")
        refused(root, repo, first, "npm ci", skip_cases=False)
        (repo / "registry/properties.json").unlink()
        refused(root, repo, commit_all(repo), "has no file registry/properties.json")
        git(repo, "reset", "-q", "--hard", first)
        (repo / "PROFILE.md").write_text("[gone](docs/gone.md)\n")
        refused(root, repo, commit_all(repo), "PROFILE.md links to docs/gone.md")


def main() -> None:
    found = gate.problems(gate.ROOT)
    require(not found, "\n".join(found))
    check_mutations()
    check_update()
    print("contract-copies-test: passed")


if __name__ == "__main__":
    main()
