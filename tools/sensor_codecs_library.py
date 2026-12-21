"""Host build of the pinned embedded-sensor-codecs library for tools/test_*.

The board builds fetch walkthru-earth/embedded-sensor-codecs through the IDF
component manager, as firmware/common/sensors/idf_component.yml asks, and
record the resolved commit in each board dependencies.lock. Host tests compile
the same commit. The library is cloned once at its release tag into the user
cache and checked against every lock, the same way tools/h3_library.py does
for H3, so a host test never builds a different codec than the boards link.
Before a release the manifest may name a full 40 hex commit in place of a
tag. That commit is fetched on its own and must be the one the locks hold.
When the manifest later names a tag at that commit, the tag is fetched into
the same cache folder.

`python tools/sensor_codecs_library.py` prints the checkout path after the
checks.
"""

from __future__ import annotations

import fcntl
import os
from pathlib import Path
import re
import shutil
import subprocess

import h3_library

URL = "https://github.com/walkthru-earth/embedded-sensor-codecs.git"
NAME = "walkthru-earth/embedded-sensor-codecs"
MANIFEST = "firmware/common/sensors/idf_component.yml"
# The library sources a host test links. The rest is header only.
SOURCES = ("src/pms_frame.cpp",)


def pinned_tag(root: Path) -> str:
    """The git ref in the sensors component manifest, a tag or a full commit."""
    match = re.search(r'^\s+version:\s+"([^"]+)"\s*$',
                      (root / MANIFEST).read_text(), re.MULTILINE)
    if match is None:
        raise ValueError(f"{MANIFEST} names no version for {NAME}")
    return match.group(1)


def locked_commit(root: Path) -> str:
    """The one commit every board lock resolved the library to.

    Every app builds firmware/common/sensors, so every lock that
    h3_library.lock_files() lists must name the library."""
    commits = set()
    for relative in h3_library.lock_files(root):
        text = (root / relative).read_text()
        block = re.search(rf"^  {re.escape(NAME)}:\n((?:    .*\n)+)", text,
                          re.MULTILINE)
        if block is None:
            raise ValueError(f"{relative} does not lock {NAME}")
        body = block.group(1)
        if f"      git: {URL}\n" not in body or "      type: git\n" not in body:
            raise ValueError(f"{relative} locks {NAME} from another source")
        version = re.search(r"^    version: ([0-9a-f]{40})$", body, re.MULTILINE)
        if version is None:
            raise ValueError(f"{relative} locks {NAME} without a commit")
        commits.add(version.group(1))
    if len(commits) != 1:
        raise ValueError(f"board locks disagree on {NAME}: {sorted(commits)}")
    return commits.pop()


def checkout(root: Path) -> Path:
    """A verified clone of the pinned library, made once per commit."""
    cache = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
    return fetch(pinned_tag(root), locked_commit(root), cache / "opensensor-space-firmware/embedded-sensor-codecs")


def fetch(tag: str, commit: str, folder: Path, url: str = URL) -> Path:
    """The clone of `commit` under `folder`, checked to be what `tag` names.

    `tag` is a release tag or a full 40 hex commit. A folder made while the
    manifest named a commit holds no tags, so a later tag at that same commit
    is fetched into it before the check. A new clone is checked in its partial
    folder and only then renamed to `commit`, so a manifest that disagrees with
    the locks, as happens mid repin, never leaves a folder named for one commit
    that holds another. A reused folder whose HEAD is not its name is removed
    and cloned again.
    """
    target = folder / commit
    folder.mkdir(parents=True, exist_ok=True)
    # Host tests started together on an empty cache would otherwise clone into
    # the same partial folder. The lock is held from the check to the rename.
    with (folder / f"{commit}.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if (target / ".git").is_dir() and head_commit(target) != commit:
            shutil.rmtree(target)
        if not (target / ".git").is_dir():
            partial = target.with_name(f"{commit}.partial")
            shutil.rmtree(partial, ignore_errors=True)
            if re.fullmatch(r"[0-9a-f]{40}", tag):
                # git clone --branch takes no commit, so fetch the one commit.
                subprocess.run(["git", "init", "--quiet", str(partial)], check=True)
                subprocess.run(["git", "-C", str(partial), "fetch", "--quiet", "--depth", "1", url, tag],
                               check=True)
                subprocess.run(["git", "-C", str(partial), "-c", "advice.detachedHead=false", "checkout",
                                "--quiet", "FETCH_HEAD"], check=True)
            else:
                subprocess.run(["git", "-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1",
                                "--branch", tag, url, str(partial)], check=True)
            head = head_commit(partial)
            if head != commit:
                shutil.rmtree(partial)
                raise ValueError(f"{NAME} {tag} is {head}, the board locks say {commit}")
            partial.rename(target)
        tagged = tag_commit(target, tag)
        if tagged is None:
            subprocess.run(["git", "-C", str(target), "fetch", "--quiet", "--depth", "1", url,
                            f"refs/tags/{tag}:refs/tags/{tag}"], check=True)
            tagged = tag_commit(target, tag)
        if tagged != commit:
            raise ValueError(f"{NAME} tag {tag} is {tagged}, the board locks say {commit}")
    dirty = subprocess.run(["git", "-C", str(target), "status", "--porcelain"],
                           check=True, capture_output=True, text=True).stdout
    if dirty:
        raise ValueError(f"{target} has local changes")
    return target


def head_commit(clone: Path) -> str | None:
    """The commit checked out in `clone`, or None when git cannot read it."""
    found = subprocess.run(["git", "-C", str(clone), "rev-parse", "--verify", "--quiet", "HEAD"],
                           capture_output=True, text=True)
    return found.stdout.strip() if found.returncode == 0 else None


def tag_commit(target: Path, ref: str) -> str | None:
    """The commit `ref` names in the clone, or None when the clone lacks it."""
    found = subprocess.run(["git", "-C", str(target), "rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}"],
                           capture_output=True, text=True)
    return found.stdout.strip() if found.returncode == 0 else None


def include_flags(root: Path) -> list[str]:
    """The -I flag for <embedded_sensor_codecs/...>."""
    return ["-I", str(checkout(root) / "include")]


def sources(root: Path) -> list[str]:
    """The library sources a host test that parses PMS frames links."""
    library = checkout(root)
    return [str(library / name) for name in SOURCES]


if __name__ == "__main__":
    print(checkout(Path(__file__).resolve().parent.parent))
