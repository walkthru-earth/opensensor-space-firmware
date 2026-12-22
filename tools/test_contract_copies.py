"""Host gate for the copies of outside contracts (tools/contract_copies.json).

The checkout must pass, and each broken copy of it must fail with its own
message. Then update_contract_copies.py runs on a scratch copy against a small
upstream repository made from the copies. It has no Node and no network, so
a stand in writes the case files. Run with `pixi run contract-copies-test`.
"""

from __future__ import annotations

import contextlib
import io
import json
from pathlib import Path
import re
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
        "a case file edited by hand": (append(updater.CASES[1]), "does not match its line in SHA256SUMS"),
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


def commit_all(repo: Path, merged: bool = True) -> str:
    """A new commit, on the fetched main of the remote when merged."""
    git(repo, "add", "-A")
    git(repo, "commit", "-qm", "test")
    commit = git(repo, "rev-parse", "HEAD")
    if merged:
        git(repo, "update-ref", "refs/remotes/origin/main", commit)
    return commit


def stand_in_cases(root: Path, repo: updater.Upstream, new: dict[str, bytes | None]) -> None:
    """What the Node generators do for the check, the commit in each case file."""
    for name in updater.CASES:
        text = (root / name).read_text()
        new[name] = re.sub(r"(stac-opensensor )[0-9a-f]{40}", rf"\g<1>{repo.commit}", text).encode()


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
        "[page](#top) [web](https://example.org/a) [title](registry \"t\") <a href=\"registry\">h</a>\n"
        "[ref]: registry\n")
    (repo / "scripts").mkdir()
    for script in ("canonical.mjs", "portolan.mjs"):
        (repo / "scripts" / script).write_text("// first\n")
    git(repo, "init", "-q")
    git(repo, "remote", "add", "origin", "https://github.com/walkthru-earth/stac-opensensor.git")
    return repo


def snapshot(root: Path) -> dict[str, bytes]:
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def run(root: Path, repo: Path, commit: str, skip_cases: bool = False) -> tuple[list[str], str]:
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        changed = updater.update(root, repo, commit, skip_cases)
    return changed, out.getvalue()


def refused(root: Path, repo: Path, commit: str, message: str, skip_cases: bool = False) -> None:
    before = snapshot(root)
    try:
        run(root, repo, commit, skip_cases)
    except updater.Refused as reason:
        require(message in str(reason), f"refused for another reason, {reason}")
        require(snapshot(root) == before, f"a refusal wrote files, {message}")
        print(f"PASS update refuses, {message}")
        return
    raise SystemExit(f"contract-copies-test: the update accepts it, {message}")


def stopped_updates(root: Path, repo: Path, commit: str) -> None:
    """A stop before each write, then the same command again."""
    start, real = snapshot(root), updater.write
    run(root, repo, commit)
    want = snapshot(root)

    def reset() -> None:
        for name in snapshot(root).keys() - start.keys():
            (root / name).unlink()
        for name, data in start.items():
            (root / name).write_bytes(data)

    step = 0
    while True:
        reset()
        left = step

        def stop(path: Path, data: bytes | None) -> None:
            nonlocal left
            if left == 0:
                if data is not None:
                    path.with_name(path.name + updater.PART).write_bytes(b"half")
                raise KeyboardInterrupt
            left -= 1
            real(path, data)

        updater.write = stop
        out = io.StringIO()
        try:
            with contextlib.redirect_stdout(out):
                updater.update(root, repo, commit)
        except KeyboardInterrupt:
            require("git restore -- " in out.getvalue(), "a stop does not say how to go back")
        else:
            break
        finally:
            updater.write = real
        run(root, repo, commit)
        require(snapshot(root) == want, f"a second run does not repair a stop at write {step}")
        step += 1
    require(step > 20, f"only {step} writes were stopped")
    reset()
    print(f"PASS update repairs a stop at each of {step} writes")


def check_update() -> None:
    with tempfile.TemporaryDirectory(prefix="os-contract-update-") as temporary:
        root, repo = scratch(Path(temporary)), upstream(Path(temporary))
        first = commit_all(repo)
        refused(root, repo, first, "npm ci")
        generate, updater.generate = updater.generate, stand_in_cases

        run(root, repo, first)
        require(not gate.problems(root), f"the check fails after an update, {gate.problems(root)}")
        base = f"https://github.com/walkthru-earth/stac-opensensor/%s/{first}/registry"
        blob, tree = base % "blob", base % "tree"
        want = (f"[file]({blob}/scales.json) [folder]({tree}) [part]({blob}/scales.json#a) "
                f"[page](#top) [web](https://example.org/a) [title]({tree} \"t\") <a href=\"{tree}\">h</a>\n"
                f"[ref]: {tree}\n")
        require((root / gate.STAC / "PROFILE.md").read_text() == want, "PROFILE.md links are wrong")
        at_first = snapshot(root)
        changed, text = run(root, repo, first)
        require(not changed and "nothing changed" in text and snapshot(root) == at_first, "a second run changes files")
        require(text.startswith("This runs npm packages"), "the first line does not say that it runs code")
        print("PASS update moves every copy, and a second run changes nothing")

        # A new commit with another scale, script, board template and fixture.
        path = repo / "registry/scales.json"
        scales = json.loads(path.read_text())
        scales["scales"]["who-2021-pm25"]["test"] = True
        path.write_text(json.dumps(scales))
        (repo / "scripts/canonical.mjs").write_text("// second\n")
        (repo / "fixtures/new.json").write_text("{}")
        board = "m5stack-cores3"
        footer = json.loads((repo / f"footers/{board}.json").read_text())
        template = repo / f"templates/{board}/{footer['dictionary']['sha256']}.json"
        footer["dictionary"]["sha256"] = "a" * 64
        (repo / f"footers/{board}.json").write_text(json.dumps(footer))
        template.rename(template.with_name("a" * 64 + ".json"))
        second = commit_all(repo)
        (repo / "registry/properties.json").write_text("edited, not committed")

        stopped_updates(root, repo, second)
        note = root / FIXTURES / "note.txt"
        note.write_text("local")
        changed, text = run(root, repo, second)
        note.unlink()
        require(not gate.problems(root), f"the check fails after a move, {gate.problems(root)}")
        require("note.txt" not in (root / FIXTURES / "SHA256SUMS").read_text(), "a local file gets into SHA256SUMS")
        require("not copied" in text and "fixtures/new.json" in text, "a new upstream file is not reported")
        require("desc WOULD MOVE" in text and board in text, "a changed scale gives no desc warning")
        require("edited" not in (root / gate.STAC / "registry/properties.json").read_text(),
                "the update reads the working tree")
        generator = (root / FIXTURES / "generate_cases.mjs").read_text()
        require("a" * 64 in generator and updater.sha256(b"// second\n") in generator,
                "generate_cases.mjs names the old template or script")
        require(any(line.startswith("removed ") for line in changed), "the old template stays")
        print("PASS update warns about desc, moves a template and reads only the commit")

        # A file of a person in a template folder stays, whatever its name is.
        folder = root / FIXTURES / "templates" / board
        for name in ("mine.json", template.name):
            (folder / name).write_text("my own work")
            refused(root, repo, first, f"{board}/{name} is in the way")
            require((folder / name).read_text() == "my own work", f"the update changes {name}")
            (folder / name).unlink()

        # A stop between writing the part file and the rename leaves no part file.
        def no_rename(path: Path, target: Path) -> None:
            raise KeyboardInterrupt

        rename, Path.replace = Path.replace, no_rename
        try:
            updater.write(folder / "stopped.json", b"half")
        except KeyboardInterrupt:
            require(not list(folder.glob("stopped.json*")), "a stop during a write leaves a part file")
        finally:
            Path.replace = rename
        print("PASS a stop during a write leaves no part file")

        # --skip-cases never gives a case file a new hash.
        sums = gate.fixture_sums(root)
        case = root / updater.CASES[1]
        good = case.read_bytes()
        case.write_bytes(good + b"\n")
        refused(root, repo, second, "--skip-cases needs another commit", skip_cases=True)
        run(root, repo, first, skip_cases=True)
        require(all(gate.fixture_sums(root)[Path(name).name] == sums[Path(name).name] for name in updater.CASES),
                "--skip-cases changes the hash of a case file")
        found = gate.problems(root)
        require(any(p.startswith(updater.CASES[1]) for p in found), "a hand edited case file passes after --skip-cases")
        require(any(p.startswith(updater.CASES[0]) for p in found), "old case files pass after --skip-cases")
        case.write_bytes(good)
        print("PASS --skip-cases keeps the old case hashes, and the check fails")

        run(root, repo, first)
        require(snapshot(root) == at_first, "a move forward and back is not byte equal")
        print("PASS update forward and back gives the same bytes")

        refused(root, repo, first[:12], "is not a full commit id")
        refused(root, repo, "main", "is not a full commit id")
        refused(root, repo, "0" * 40, "fetch origin")
        refused(root, Path(temporary) / "repo/tools", first, "is not a git checkout")
        for url in ("https://github.com/somebody/stac-opensensor", "https://example.org/walkthru-earth/stac-opensensor"):
            git(repo, "remote", "set-url", "origin", url)
            refused(root, repo, first, "no remote of")
        git(repo, "remote", "set-url", "origin", "git@github.com:walkthru-earth/stac-opensensor.git")

        def broken(message: str, name: str, edit) -> None:
            git(repo, "reset", "-q", "--hard", first)
            (repo / name).unlink(missing_ok=True)
            edit(repo / name)
            refused(root, repo, commit_all(repo), message)

        broken("has no file registry/properties.json", "registry/properties.json", lambda path: None)
        broken("its git mode is 120000", "registry/properties.json", lambda path: path.symlink_to("scales.json"))
        broken("PROFILE.md links to docs/gone.md", "PROFILE.md", lambda path: path.write_text("[gone](docs/gone.md)\n"))
        broken("not in the form", "footers/m5stack-cores3.json", lambda path: path.write_text("no JSON"))
        broken("not in the form", "registry/scales.json", lambda path: path.write_text("[]"))
        git(repo, "reset", "-q", "--hard", first)
        git(repo, "update-ref", "refs/remotes/origin/main", first)
        (repo / "PROFILE.md").write_text("[file](registry)\n")
        refused(root, repo, commit_all(repo, merged=False), "is not on main of")

        # A target in this repository that is a symlink is never written through.
        target = root / gate.STAC / "registry/properties.json"
        outside = Path(temporary) / "outside.json"
        shutil.move(target, outside)
        target.symlink_to(outside)
        refused(root, repo, first, "in this repository is a symlink")
        updater.generate = generate


def main() -> None:
    found = gate.problems(gate.ROOT)
    require(not found, "\n".join(found))
    check_mutations()
    check_update()
    print("contract-copies-test: passed")


if __name__ == "__main__":
    main()
