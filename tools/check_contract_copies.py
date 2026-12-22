"""Check the copies of outside contracts against tools/contract_copies.json.

That file names each copy, the repository and commit it came from and its
SHA-256, so an old copy is easy to see. problems() reports

1. a copy that is missing, has other bytes or has no entry,
2. a link in a rewritten copy that names another commit,
3. a file under `named_in` that does not name the commit,
4. a file under `same_as` whose bytes differ from the copy.

It reads only this checkout and uses no network, so it cannot tell whether the
commit is the newest one or whether the bytes really came from it.

Usage: python tools/check_contract_copies.py [--write]

--write stores the SHA-256 of the present files. Set the commit by hand.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = Path("tools/contract_copies.json")


def load(root: Path) -> dict:
    return json.loads((root / MANIFEST).read_text())


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def problems(root: Path) -> list[str]:
    found: list[str] = []
    for source in load(root)["sources"]:
        folder, repo, commit = root / source["folder"], source["repo"], source["commit"]
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            found.append(f"{repo} commit {commit} is not 40 hex")
        # Finder writes .DS_Store on macOS. It is never tracked.
        present = {p.relative_to(folder).as_posix() for p in folder.rglob("*")
                   if p.is_file() and p.name != ".DS_Store"}
        for name in sorted(present ^ set(source["files"])):
            found.append(f"{source['folder']}/{name} is " + ("not listed" if name in present else "missing"))
        for name in sorted(present & set(source["files"])):
            entry, path = source["files"][name], folder / name
            where = f"{source['folder']}/{name}"
            if digest(path) != entry["sha256"]:
                found.append(f"{where} is {digest(path)}, listed as {entry['sha256']}")
            if entry.get("links_rewritten"):
                linked = set(re.findall(re.escape(repo) + r"/(?:blob|tree)/([^/)]+)", path.read_text()))
                if linked != {commit}:
                    found.append(f"{where} links to {sorted(linked)}, not only to {commit}")
            for other in entry.get("same_as", []):
                if not (root / other).is_file() or digest(root / other) != digest(path):
                    found.append(f"{other} differs from {where}")
        for name in source["named_in"]:
            if commit not in (root / name).read_text():
                found.append(f"{name} does not name {repo} commit {commit}")
    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--write", action="store_true")
    if parser.parse_args().write:
        manifest = load(ROOT)
        for source in manifest["sources"]:
            for name, entry in source["files"].items():
                entry["sha256"] = digest(ROOT / source["folder"] / name)
        (ROOT / MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n")
    for source in load(ROOT)["sources"]:
        print(f"{source['repo']} {source['commit']}")
        for name, entry in source["files"].items():
            print(f"  {entry['sha256']}  {source['folder']}/{name}")
    if found := problems(ROOT):
        raise SystemExit("\n".join(["contract copies differ from tools/contract_copies.json", *found]))


if __name__ == "__main__":
    main()
