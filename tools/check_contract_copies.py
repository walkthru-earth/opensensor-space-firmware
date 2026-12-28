"""Check the copies of outside contracts against tools/contract_copies.json.

That file names each copy, the repository and commit it came from and its
SHA-256, so an old copy is easy to see. problems() reports

1. a copy that is missing, has other bytes or has no entry,
2. a link in a rewritten copy that names another commit,
3. a file under `named_in` that names the commit fewer or more times than its
   number there, so one mention left behind is found,
4. a file under `same_as` whose bytes differ from the copy,
5. a STAC fixture or case file whose bytes differ from its SHA256SUMS line.

It reads only this checkout and uses no network, so it cannot tell whether the
commit is the newest one or whether the bytes really came from it. A run of
tools/update_contract_copies.py with the current commit proves the second for
stac-opensensor.

Usage: python tools/check_contract_copies.py
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = Path("tools/contract_copies.json")
STAC = "tools/stac_opensensor"
# Copies of a stac-opensensor draft that is not merged yet. Empty in a release.
DRAFT = "tools/stac_opensensor_draft"
FIXTURES = "tools/fixtures/stac"
# Folders that hold only copies. Every file below them needs an entry.
FOLDERS = (STAC, DRAFT, "tools/geoparquet")


def load(root: Path) -> dict:
    return json.loads((root / MANIFEST).read_text())


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fixture_sums(root: Path) -> dict[str, str]:
    """The SHA-256 of each file SHA256SUMS lists, by name."""
    lines = (root / FIXTURES / "SHA256SUMS").read_text().splitlines()
    return {name: digest for digest, name in (line.split("  ", 1) for line in lines)}


def mentions(text: str, commit: str) -> int:
    """How often a text names the commit, in full or by its first 8 digits."""
    return len(re.findall(rf"(?<![0-9a-f])(?:{commit}|{commit[:8]})(?![0-9a-f])", text))


def problems(root: Path) -> list[str]:
    sources = load(root)["sources"]
    listed = {f"{source['folder']}/{name}" for source in sources for name in source["files"]}
    # Finder writes .DS_Store on macOS. It is never tracked.
    present = {p.relative_to(root).as_posix() for folder in FOLDERS for p in (root / folder).rglob("*")
               if p.is_file() and p.name != ".DS_Store"}
    found = [f"{name} is " + ("not listed" if name in present else "missing") for name in sorted(present ^ listed)]
    for name, want in fixture_sums(root).items():
        path = root / FIXTURES / name
        if not path.is_file() or digest(path) != want:
            found.append(f"{FIXTURES}/{name} does not match its line in SHA256SUMS")
    for source in sources:
        repo, commit = source["repo"], source["commit"]
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            found.append(f"{repo} commit {commit} is not 40 hex")
            continue
        for name, entry in source["files"].items():
            where = f"{source['folder']}/{name}"
            path = root / where
            if not path.is_file():
                continue
            if digest(path) != entry["sha256"]:
                found.append(f"{where} is {digest(path)}, listed as {entry['sha256']}")
            if entry.get("links_rewritten"):
                linked = set(re.findall(re.escape(repo) + r"/(?:blob|tree)/([^/)]+)", path.read_text()))
                if linked != {commit}:
                    found.append(f"{where} links to {sorted(linked)}, not only to {commit}")
            for other in entry.get("same_as", []):
                if not (root / other).is_file() or digest(root / other) != digest(path):
                    found.append(f"{other} differs from {where}")
        for name, want in source["named_in"].items():
            count = mentions((root / name).read_text(), commit)
            if count != want:
                found.append(f"{name} names {repo} commit {commit[:8]} {count} times, listed as {want}")
    return found


def main() -> None:
    for source in load(ROOT)["sources"]:
        print(f"{source['repo']} {source['commit']}")
        for name, entry in source["files"].items():
            print(f"  {entry['sha256']}  {source['folder']}/{name}")
    if found := problems(ROOT):
        raise SystemExit("\n".join(["contract copies differ from tools/contract_copies.json", *found]))


if __name__ == "__main__":
    main()
