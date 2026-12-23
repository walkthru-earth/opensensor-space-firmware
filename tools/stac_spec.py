"""The pinned stac-opensensor checkout with its npm packages, for host tools.

The commit is the one in tools/contract_copies.json, so a tool that runs the
scripts of the spec always runs the version the contract copies came from.
It is fetched once per commit into the user cache, and `npm ci` installs the
packages of its own package-lock.json there, checked by their hashes and
without install scripts. Later runs need no network.

`python tools/stac_spec.py` prints the checkout path after the checks.
"""

from __future__ import annotations

import fcntl
import os
from pathlib import Path
import shutil
import subprocess
import sys

import check_contract_copies as copies

ROOT = Path(__file__).resolve().parent.parent
REPO = "https://github.com/walkthru-earth/stac-opensensor"


def pinned_commit(root: Path) -> str:
    return next(s["commit"] for s in copies.load(root)["sources"] if s["repo"] == REPO)


def git(folder: Path, *arguments: str) -> str:
    return subprocess.run(["git", "-C", str(folder), *arguments], check=True,
                          stdout=subprocess.PIPE, text=True).stdout.strip()


def checkout(root: Path = ROOT) -> Path:
    """A verified checkout of the pinned commit, made once."""
    commit = pinned_commit(root)
    cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    target = cache / "opensensor-space-firmware/stac-opensensor" / commit
    target.parent.mkdir(parents=True, exist_ok=True)
    # Two runs on an empty cache wait for each other, as in h3_library.py.
    with (target.parent / f"{commit}.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not target.is_dir():
            partial = target.with_name(f"{commit}.partial")
            shutil.rmtree(partial, ignore_errors=True)
            partial.mkdir()
            git(partial, "init", "--quiet")
            git(partial, "fetch", "--quiet", "--depth", "1", REPO, commit)
            git(partial, "-c", "advice.detachedHead=false", "checkout", "--quiet", "FETCH_HEAD")
            # The scripts need dev packages, which npm leaves out when NODE_ENV is production.
            subprocess.run(["npm", "ci", "--include=dev", "--ignore-scripts", "--no-audit", "--no-fund",
                            "--loglevel=error"], cwd=partial, check=True, stdout=sys.stderr)
            partial.rename(target)
    head = git(target, "rev-parse", "HEAD")
    if head != commit:
        raise ValueError(f"{target} is at {head}, tools/contract_copies.json says {commit}")
    if git(target, "status", "--porcelain"):
        raise ValueError(f"{target} has local changes. Move that folder away and run again")
    return target


if __name__ == "__main__":
    print(checkout())
