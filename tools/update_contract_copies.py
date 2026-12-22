"""Move every stac-opensensor copy in this repository to another commit.

Usage: pixi run contract-copies-update <stac-opensensor checkout> <40 hex commit> [--skip-cases]

It reads files from the commit with git, never from the working tree of the
checkout, and changes four things.

1. The copies listed in tools/contract_copies.json. Relative links in
   PROFILE.md become links to the commit.
2. The commit in every file under `named_in`, and the SHA-256 of canonical.mjs
   and portolan.mjs where a script pins it.
3. The STAC test fixtures in tools/fixtures/stac, their templates and the three
   generated case files. The generators need Node and `npm ci` in the
   checkout, and they run its npm packages and the scripts of the commit with
   your rights. --skip-cases runs no such code and leaves the case files and
   their hashes as they are, so contract-copies-test fails until a run without
   it. It is refused when the commit does not move.
4. The hashes in tools/contract_copies.json and tools/fixtures/stac/SHA256SUMS.

The commit must be on main of the official repository, as last fetched into the
checkout. The command itself uses no network.

Everything is built first and written last, so a refusal changes nothing. After
a stop in the middle, the same command finishes the update. A second run with
the same commit changes nothing, which also proves that every copy still equals
the commit.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

import check_contract_copies as gate

FIXTURES = gate.FIXTURES
SCALES = "tools/stac_opensensor/registry/scales.json"
TEMPLATES = "docs/shared/templates"
UPSTREAM_FOLDERS = ("examples", "fixtures", "footers", "json-schema", "registry")
# Each generator, the script it runs and the file it writes. The third reads
# what the second wrote.
GENERATORS = (("generate_cases.mjs", "canonical.mjs", "cases.json"),
              ("generate_collection_cases.mjs", "canonical.mjs", "collection_cases.json"),
              ("generate_markdown_cases.mjs", "portolan.mjs", "markdown_cases.json"))
# The end of the name of a file that is not completely written yet.
PART = ".contract-copies-update"
CASES = tuple(f"{FIXTURES}/{case}" for _, _, case in GENERATORS)


# The official repository, over HTTPS or SSH.
OFFICIAL = re.compile(r"(?:https://(?:[^/@]+@)?github\.com/|git@github\.com:|ssh://git@github\.com/)"
                      r"walkthru-earth/stac-opensensor(?:\.git)?/?")


class Refused(Exception):
    """The update cannot run. Nothing was written."""


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class Upstream:
    """One commit of a local stac-opensensor checkout."""

    def __init__(self, checkout: Path, commit: str) -> None:
        self.checkout, self.commit = checkout, commit
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            raise Refused(f"{commit} is not a full commit id, which has 40 lower case hex digits")
        if self.git("rev-parse", "--git-dir") is None:
            raise Refused(f"{checkout} is not a git checkout")
        fetch = shlex.join(["git", "-C", str(checkout), "fetch"])
        if self.git("cat-file", "-e", f"{commit}^{{commit}}") is None:
            raise Refused(f"{checkout} has no commit {commit}. Run `{fetch} origin` and try again")
        official = [name for name in (self.git("remote") or b"").decode().split()
                    if OFFICIAL.fullmatch((self.git("remote", "get-url", name) or b"").decode().strip())]
        if not official:
            raise Refused(f"no remote of {checkout} is walkthru-earth/stac-opensensor on GitHub. "
                          "Clone https://github.com/walkthru-earth/stac-opensensor and use that")
        if not any(self.git("merge-base", "--is-ancestor", commit, f"refs/remotes/{name}/main") is not None
                   for name in official):
            raise Refused(f"{commit} is not on main of walkthru-earth/stac-opensensor as last fetched. "
                          f"Run `{fetch} {official[0]}` and try again. A commit of a branch or a fork must be merged first")

    def git(self, *arguments: str) -> bytes | None:
        done = subprocess.run(["git", "-C", str(self.checkout), *arguments], capture_output=True, check=False)
        return done.stdout if done.returncode == 0 else None

    def kind(self, path: str) -> str | None:
        found = self.git("cat-file", "-t", f"{self.commit}:{path.rstrip('/')}")
        return found.decode().strip() if found else None

    def read(self, path: str) -> bytes:
        data = self.git("show", f"{self.commit}:{path}") if self.kind(path) == "blob" else None
        if data is None:
            raise Refused(f"commit {self.commit} has no file {path}")
        # Git stores a symlink as a blob that holds the target path.
        mode = (self.git("ls-tree", self.commit, "--", path) or b"").decode().split(" ")[0]
        if mode not in ("100644", "100755"):
            raise Refused(f"{path} in commit {self.commit} is not a normal file, its git mode is {mode}")
        return data

    def added_since(self, old: str) -> list[str]:
        """Files the commit has and `old` has not, in the folders with copies."""
        names = self.git("diff", "-z", "--no-renames", "--name-only", "--diff-filter=A", old, self.commit, "--",
                         *UPSTREAM_FOLDERS)
        return [name for name in (names or b"").decode().split("\0") if name]


def absolute_links(text: str, upstream: Upstream, repo: str) -> str:
    """Relative inline, reference and HTML links as links to the commit. Page
    anchors stay."""
    def link(match: re.Match) -> str:
        href = match[2]
        if re.match(r"[a-z]+:|#", href):
            return match[0]
        kind = upstream.kind(href.split("#")[0])
        if kind not in ("blob", "tree"):
            raise Refused(f"PROFILE.md links to {href}, which commit {upstream.commit} does not have")
        return f"{match[1]}{repo}/{kind}/{upstream.commit}/{href}"
    return re.sub(r'(?m)(\]\(|^\[[^\]\n]+\]:[ \t]*|(?:href|src)=")([^)\s"]+)', link, text)


def generate(root: Path, upstream: Upstream, new: dict[str, bytes | None]) -> None:
    """Adds the three case files, built by the scripts of the commit."""
    modules = upstream.checkout / "node_modules"
    if shutil.which("node") is None or not modules.is_dir():
        raise Refused(f"the case files need Node, and `npm ci` in {upstream.checkout}. "
                      "Use --skip-cases to leave them for later")
    if upstream.kind("node_modules"):
        raise Refused(f"commit {upstream.commit} holds node_modules, which must come from npm ci")
    with tempfile.TemporaryDirectory(prefix="os-contract-update-") as temporary:
        fixtures, source = Path(temporary) / "stac", Path(temporary) / "upstream"
        shutil.copytree(root / FIXTURES, fixtures)
        for name, data in new.items():
            if name.startswith(f"{FIXTURES}/"):
                path = fixtures / name.removeprefix(f"{FIXTURES}/")
                if data is None:
                    path.unlink(missing_ok=True)
                else:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(data)
        source.mkdir()
        archive = upstream.git("archive", upstream.commit)
        if archive is None:
            raise Refused(f"git archive of {upstream.commit} failed")
        subprocess.run(["tar", "-x", "-C", str(source)], input=archive, check=True)
        (source / "node_modules").symlink_to(modules.resolve())
        for generator, script, case in GENERATORS:
            done = subprocess.run(["node", str(fixtures / generator), str(source / "scripts" / script),
                                   str(fixtures)], capture_output=True, check=False)
            if done.returncode != 0:
                raise Refused(f"{generator} failed, so it may need a change for this commit\n"
                              + done.stderr.decode(errors="replace").strip())
            (fixtures / case).write_bytes(done.stdout)
            new[f"{FIXTURES}/{case}"] = done.stdout


def plan(root: Path, upstream: Upstream, skip_cases: bool) -> dict[str, bytes | None]:
    """The bytes of every file the update touches, None for one it removes."""
    manifest = gate.load(root)
    source = next(s for s in manifest["sources"] if s["folder"] == gate.STAC)
    old, commit, repo = source["commit"], upstream.commit, source["repo"]
    new: dict[str, bytes | None] = {}
    if skip_cases and commit == old:
        raise Refused("--skip-cases needs another commit. Run without it to check or repair this one")

    for name, entry in source["files"].items():
        data = upstream.read(entry["from"])
        if entry.get("links_rewritten"):
            data = absolute_links(data.decode(), upstream, repo).encode()
        new[f"{gate.STAC}/{name}"] = data
        entry["sha256"] = sha256(data)

    # SHA256SUMS says which fixtures there are, so a local file never gets in.
    sums = gate.fixture_sums(root)
    for name in sums:
        if name.startswith(tuple(f"{folder}/" for folder in UPSTREAM_FOLDERS)):
            new[f"{FIXTURES}/{name}"] = upstream.read(name)

    # A template is named after the dictionary digest its board footer holds.
    digests = {}
    for board in sorted({name.split("/")[1] for name in sums if name.startswith("templates/")}):
        digests[board] = digest = json.loads(new[f"{FIXTURES}/footers/{board}.json"])["dictionary"]["sha256"]
        target = f"templates/{board}/{digest}.json"
        data = upstream.read(target)
        # Only a listed template is ours to remove. The new one is not listed
        # yet when a stopped update already wrote it.
        for path in sorted((root / FIXTURES / "templates" / board).glob("*")):
            name = path.relative_to(root / FIXTURES).as_posix()
            if name in sums:
                new[f"{FIXTURES}/{name}"] = None
            elif not (path.name == ".DS_Store" or path.name.endswith(PART)
                      or (name == target and path.is_file() and path.read_bytes() == data)):
                raise Refused(f"{FIXTURES}/{name} is in the way and not a file of the update. "
                              "It was left alone. Move it out of the folder and try again")
        new[f"{FIXTURES}/{target}"] = data

    scripts = {script: upstream.read(f"scripts/{script}") if upstream.kind(f"scripts/{script}") else None
               for script in ("canonical.mjs", "portolan.mjs")}
    for name in source["named_in"]:
        if name in CASES:
            continue
        text = (root / name).read_text().replace(old, commit).replace(old[:8], commit[:8])
        for board, digest in digests.items():
            text = re.sub(rf"templates/{board}/[0-9a-f]{{64}}\.json", f"templates/{board}/{digest}.json", text)
        for script, data in scripts.items():
            if data is not None:
                constant = script.removesuffix(".mjs").upper() + "_SHA256"
                text = re.sub(rf'({constant} =\s*")[0-9a-f]{{64}}"', rf'\g<1>{sha256(data)}"', text)
        new[name] = text.encode()

    if not skip_cases:
        generate(root, upstream, new)
    # A skipped case file keeps its old hash, so a hand edit still fails.
    lines = {name: digest for name, digest in sums.items() if f"{FIXTURES}/{name}" in CASES}
    lines |= {name.removeprefix(f"{FIXTURES}/"): sha256(data) for name, data in new.items()
              if data is not None and name.startswith(f"{FIXTURES}/") and name != f"{FIXTURES}/README.md"}
    new[f"{FIXTURES}/SHA256SUMS"] = "".join(f"{lines[name]}  {name}\n" for name in sorted(lines)).encode()
    # Last, because it holds the old commit a second run after a stop looks for.
    source["commit"] = commit
    new[gate.MANIFEST.as_posix()] = (json.dumps(manifest, indent=2) + "\n").encode()
    return new


def moved_desc(root: Path, new: dict[str, bytes | None]) -> list[str]:
    """Boards whose published template holds a scale the new registry changes.
    A template takes nothing else from the copies, see plugin_contract.py
    template_scales(), so only these move desc."""
    scales = json.loads(new[SCALES])["scales"]
    out = []
    for path in sorted((root / TEMPLATES).glob("*/*.json")):
        used = json.loads(path.read_text()).get("opensensor:scales", {})
        changed = sorted(name for name, scale in used.items() if scales.get(name) != scale)
        if changed:
            out.append(f"{path.parent.name}, scale {', '.join(changed)}")
    return out


def write(path: Path, data: bytes | None) -> None:
    """One file, whole or not at all."""
    if data is None:
        path.unlink(missing_ok=True)
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_name(path.name + PART)
    part.unlink(missing_ok=True)
    try:
        part.write_bytes(data)
        if path.exists():
            shutil.copymode(path, part)
        part.replace(path)
    finally:
        part.unlink(missing_ok=True)


def update(root: Path, checkout: Path, commit: str, skip_cases: bool = False) -> list[str]:
    """Runs the update and returns one line per changed file."""
    upstream = Upstream(checkout, commit)
    old = next(s for s in gate.load(root)["sources"] if s["folder"] == gate.STAC)["commit"]
    if skip_cases:
        print("--skip-cases, no code from the checkout runs.")
    else:
        print(f"This runs npm packages from {checkout} and scripts of {commit} with your rights. "
              "Use only a commit from the official main.", flush=True)
    try:
        new = plan(root, upstream, skip_cases)
        boards = moved_desc(root, new)
    except (ValueError, KeyError, TypeError, AttributeError) as error:
        raise Refused(f"a file is not in the form this script reads, {error!r}") from error
    work: dict[str, str] = {}
    for name, data in new.items():
        path = root / name
        if any(p.is_symlink() for p in (path, *path.parents) if p != root and p.is_relative_to(root)):
            raise Refused(f"{name} in this repository is a symlink or below one")
        before = path.read_bytes() if path.is_file() else None
        if before != data:
            work[name] = "removed" if data is None else "added" if before is None else "changed"
    try:
        for name in work:
            write(root / name, new[name])
    except (OSError, KeyboardInterrupt):
        known = [name for name, what in work.items() if what != "added"]
        added = [name for name, what in work.items() if what == "added"]
        print("\nThe update stopped in the middle. Run the same command again to finish it. To go back instead, run\n"
              "these in this repository. They also drop your own uncommitted edits to these files.\n  "
              + shlex.join(["git", "restore", "--", *known])
              + ("\n  " + shlex.join(["git", "clean", "-f", "--", *added]) if added else "")
              + "\nThey cover this run only. If an earlier run stopped too, follow step 3 in tools/AGENTS.md.", flush=True)
        raise
    changed = [f"{what} {name}" for name, what in sorted(work.items())]
    copied = {name.removeprefix(f"{FIXTURES}/") for name in new} | {
        entry["from"] for source in gate.load(root)["sources"] for entry in source["files"].values()}
    if fresh := [name for name in upstream.added_since(old) if name not in copied]:
        print("New upstream files that are not copied. Add one to contract_copies.json or SHA256SUMS if you need it.\n  "
              + "\n  ".join(fresh))
    print("\n".join(changed) or "nothing changed, every copy already equals the commit")
    print("dict does not move. It is the SHA-256 of each board's telemetry_fields.inc, which holds no copy.")
    if boards:
        print("WARNING, desc WOULD MOVE for these boards once their templates are written again.\n  "
              + "\n  ".join(boards) + "\nAsk the owner before you go on, and read docs/shared/templates/README.md.")
    else:
        print("desc does not move. No scale a published template holds has changed.")
    if skip_cases:
        print("The case files were not generated. contract-copies-test fails until you run this without --skip-cases.")
    return changed


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkout", type=Path)
    parser.add_argument("commit")
    parser.add_argument("--skip-cases", action="store_true")
    arguments = parser.parse_args()
    try:
        update(gate.ROOT, arguments.checkout.resolve(), arguments.commit, arguments.skip_cases)
    except Refused as reason:
        raise SystemExit(f"nothing was written, {reason}") from None


if __name__ == "__main__":
    main()
