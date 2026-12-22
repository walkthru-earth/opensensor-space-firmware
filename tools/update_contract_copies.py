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
   checkout. --skip-cases leaves the case files as they are, and
   contract-copies-test then fails until a run without it.
4. The hashes in tools/contract_copies.json and tools/fixtures/stac/SHA256SUMS.

Everything is built first and written last, so a refusal changes nothing. A
second run with the same commit changes nothing, which also proves that every
copy still equals the commit. It needs no network.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import check_contract_copies as gate

FIXTURES = "tools/fixtures/stac"
SCALES = "tools/stac_opensensor/registry/scales.json"
TEMPLATES = "docs/shared/templates"
UPSTREAM_FOLDERS = ("examples", "fixtures", "footers", "json-schema", "registry")
# Each generator, the script it runs and the file it writes. The third reads
# what the second wrote.
GENERATORS = (("generate_cases.mjs", "canonical.mjs", "cases.json"),
              ("generate_collection_cases.mjs", "canonical.mjs", "collection_cases.json"),
              ("generate_markdown_cases.mjs", "portolan.mjs", "markdown_cases.json"))
CASES = tuple(f"{FIXTURES}/{case}" for _, _, case in GENERATORS)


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
        if self.git("cat-file", "-e", f"{commit}^{{commit}}") is None:
            raise Refused(f"{checkout} has no commit {commit}, run git fetch there first")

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
        return data


def absolute_links(text: str, upstream: Upstream, repo: str) -> str:
    """Relative Markdown links as links to the commit. Page anchors stay."""
    def link(match: re.Match) -> str:
        href = match[1]
        if href.startswith(("https://", "http://", "#")):
            return match[0]
        kind = upstream.kind(href.split("#")[0])
        if kind not in ("blob", "tree"):
            raise Refused(f"PROFILE.md links to {href}, which commit {upstream.commit} does not have")
        return f"]({repo}/{kind}/{upstream.commit}/{href})"
    return re.sub(r"\]\(([^)\s]+)\)", link, text)


def generate(root: Path, upstream: Upstream, new: dict[str, bytes | None]) -> None:
    """Adds the three case files, built by the scripts of the commit."""
    modules = upstream.checkout / "node_modules"
    if shutil.which("node") is None or not modules.is_dir():
        raise Refused(f"the case files need Node, and `npm ci` in {upstream.checkout}. "
                      "Use --skip-cases to leave them for later")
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

    for name, entry in source["files"].items():
        data = upstream.read(entry["from"])
        if entry.get("links_rewritten"):
            data = absolute_links(data.decode(), upstream, repo).encode()
        new[f"{gate.STAC}/{name}"] = data
        entry["sha256"] = sha256(data)

    for folder in UPSTREAM_FOLDERS:
        for path in sorted((root / FIXTURES / folder).rglob("*")):
            if path.is_file() and path.name != ".DS_Store":
                name = path.relative_to(root / FIXTURES).as_posix()
                new[f"{FIXTURES}/{name}"] = upstream.read(name)

    # A template is named after the dictionary digest its board footer holds.
    renamed = {}
    for path in sorted((root / FIXTURES / "templates").glob("*/*.json")):
        board = path.parent.name
        digest = json.loads(new[f"{FIXTURES}/footers/{board}.json"])["dictionary"]["sha256"]
        if digest != path.stem:
            new[path.relative_to(root).as_posix()] = None
            renamed[path.stem] = digest
        new[f"{FIXTURES}/templates/{board}/{digest}.json"] = upstream.read(f"templates/{board}/{digest}.json")

    scripts = {script: upstream.read(f"scripts/{script}") if upstream.kind(f"scripts/{script}") else None
               for script in ("canonical.mjs", "portolan.mjs")}
    for name in source["named_in"]:
        if name in CASES:
            continue
        text = (root / name).read_text().replace(old, commit).replace(old[:8], commit[:8])
        for before, after in renamed.items():
            text = text.replace(before, after)
        for script, data in scripts.items():
            if data is not None:
                constant = script.removesuffix(".mjs").upper() + "_SHA256"
                text = re.sub(rf'({constant} =\s*")[0-9a-f]{{64}}"', rf'\g<1>{sha256(data)}"', text)
        new[name] = text.encode()

    if not skip_cases:
        generate(root, upstream, new)
    source["commit"] = commit
    new[gate.MANIFEST.as_posix()] = (json.dumps(manifest, indent=2) + "\n").encode()

    kept = {p.relative_to(root).as_posix(): p for p in (root / FIXTURES).rglob("*")
            if p.is_file() and p.name != ".DS_Store"}
    names = sorted({n for n in {*kept, *new} if n.startswith(f"{FIXTURES}/") and new.get(n, b"") is not None}
                   - {f"{FIXTURES}/README.md", f"{FIXTURES}/SHA256SUMS"})
    new[f"{FIXTURES}/SHA256SUMS"] = "".join(
        f"{sha256(new[n] if n in new else kept[n].read_bytes())}  {n.removeprefix(f'{FIXTURES}/')}\n"
        for n in names).encode()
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


def update(root: Path, checkout: Path, commit: str, skip_cases: bool = False) -> list[str]:
    """Runs the update and returns one line per changed file."""
    new = plan(root, Upstream(checkout, commit), skip_cases)
    changed = []
    for name, data in sorted(new.items()):
        path = root / name
        before = path.read_bytes() if path.is_file() else None
        if before != data:
            changed.append(f"{'removed' if data is None else 'added' if before is None else 'changed'} {name}")
    boards = moved_desc(root, new)
    for name, data in new.items():
        if data is None:
            (root / name).unlink(missing_ok=True)
        elif not (root / name).is_file() or (root / name).read_bytes() != data:
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_bytes(data)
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
