"""Tie every firmware component version to its manifest pin.

Each registry component pinned with an exact `==X` in an idf_component.yml
must resolve to X in every board dependencies.lock that holds it, be named X
by any dependencies.env variable that records it, and have a
THIRD_PARTY_NOTICES.md row that says X. The embedded-h3-location and
embedded-sensor-codecs rows must name the manifest tag and the commit the
locks resolved. A manifest may pin a full 40 hex commit instead of a tag
while a library release is not out yet. Then the locks must resolve that
commit, and its row names the commit alone with the version `unreleased`. The vendored LZ4 row must
match LZ4_VERSION in every dependencies.env. mDNS must be in every lock,
because every app links firmware/common/connectivity. Every dependencies.env
line must be blank, a `#` comment or a plain `NAME=value`, so no pin hides
behind an `export` prefix or a trailing comment. Every component row in
THIRD_PARTY_NOTICES.md must name a component some lock still holds.

The codecs host clone is tested too, against a local repository. A cache
folder made while the manifest named a commit must still verify once the
manifest names a tag at that commit, and a tag at another commit must fail.

The check runs on a dict of file texts, so the self test can mutate one value
at a time and prove each mutation fails. Run with `pixi run
component-pins-test`.
"""

from __future__ import annotations

from pathlib import Path
import re
import subprocess
import sys
import tempfile

import h3_library
import sensor_codecs_library

ROOT = Path(__file__).resolve().parents[1]
NOTICES = "THIRD_PARTY_NOTICES.md"
H3 = h3_library.NAME
CODECS = sensor_codecs_library.NAME
# Walkthru.Earth libraries fetched from GitHub at a tag, or at a full commit
# before a release, to the manifest that names it. Their locks hold the
# commit, not a version.
GIT = {
    H3: "firmware/common/location/idf_component.yml",
    CODECS: "firmware/common/sensors/idf_component.yml",
}
# dependencies.env variable for each registry component that has one.
ENV_NAMES = {
    "M5UNIFIED_VERSION": "m5stack/m5unified",
    "M5GFX_VERSION": "m5stack/m5gfx",
    "LED_STRIP_VERSION": "espressif/led_strip",
}
# Components every app must lock, whatever its board.
EVERY_LOCK = ("espressif/mdns", H3, CODECS)
# A manifest git ref that is a commit, not a tag.
COMMIT_REF = re.compile(r"[0-9a-f]{40}")
# The notices version of a component pinned to a commit.
UNRELEASED = "unreleased"
# The only dependencies.env line shape besides blanks and `#` comments. The
# shell sources the file, so an `export` prefix, quotes, spaces or a trailing
# comment would still set the variable while this check skipped it.
ENV_LINE = re.compile(r"([A-Z][A-Z0-9_]*)=([^\s'\"#$`\\]+)")


def manifests(root: Path) -> list[str]:
    """Every idf_component.yml we own under firmware/."""
    found = []
    for path in sorted((root / "firmware").rglob("idf_component.yml")):
        relative = path.relative_to(root)
        if {"managed_components", "build"} & set(relative.parts):
            continue
        found.append(relative.as_posix())
    return found


def env_files(root: Path) -> list[str]:
    return sorted(path.relative_to(root).as_posix()
                  for path in (root / "firmware").glob("*/dependencies.env"))


def load(root: Path) -> tuple[dict[str, str], list[str], list[str], list[str]]:
    locks = h3_library.lock_files(root)
    mans = manifests(root)
    envs = env_files(root)
    texts = {name: (root / name).read_text(encoding="utf-8")
             for name in [*locks, *mans, *envs, NOTICES]}
    return texts, locks, mans, envs


def lock_entries(text: str) -> dict[str, str]:
    """Component name to the version line of its block in a dependencies.lock."""
    entries = {}
    for match in re.finditer(r"^  (\S+):\n((?:    .*\n)+)", text, re.MULTILINE):
        version = re.search(r"^    version: (\S+)$", match.group(2), re.MULTILINE)
        if version is not None:
            entries[match.group(1)] = version.group(1)
    return entries


def notice_rows(text: str) -> dict[str, list[str]]:
    """Backticked `namespace/name` at the start of a table row to its version cells."""
    rows: dict[str, list[str]] = {}
    for match in re.finditer(r"^\| `([\w.-]+/[\w.-]+)`[^|]*\| ([^|]+?) \|", text, re.MULTILINE):
        rows.setdefault(match.group(1), []).append(match.group(2))
    return rows


def check(texts: dict[str, str], locks: list[str], mans: list[str], envs: list[str]) -> list[str]:
    errors: list[str] = []
    pins: dict[str, str] = {}
    for name in mans:
        for component, version in re.findall(r'^\s+([\w.-]+/[\w.-]+):\s*"==([^"]+)"\s*$',
                                             texts[name], re.MULTILINE):
            if pins.get(component, version) != version:
                errors.append(f"{component} pinned to both {pins[component]} and {version}")
            pins[component] = version
    tags: dict[str, str] = {}
    for component, manifest in GIT.items():
        tag = re.search(r'^\s+version:\s+"([^"]+)"\s*$', texts[manifest], re.MULTILINE)
        if tag is None:
            errors.append(f"{component} manifest names no tag")
            return errors
        tags[component] = tag.group(1)

    commits: dict[str, set[str]] = {component: set() for component in GIT}
    locked: set[str] = set()
    for name in locks:
        entries = lock_entries(texts[name])
        for component in EVERY_LOCK:
            if component not in entries:
                errors.append(f"{name} does not lock {component}")
        for component, version in entries.items():
            if component == "idf":
                continue
            locked.add(component)
            if component in GIT:
                commits[component].add(version)
            elif component not in pins:
                errors.append(f"{name} locks {component} {version} with no exact manifest pin")
            elif version != pins[component]:
                errors.append(f"{name} locks {component} {version}, the manifest pins {pins[component]}")
    for component in pins:
        if component not in locked:
            errors.append(f"no board lock holds {component}")
    for component, found in commits.items():
        if len(found) != 1:
            errors.append(f"board locks disagree on the {component} commit: {sorted(found)}")
        elif COMMIT_REF.fullmatch(tags[component]) and found != {tags[component]}:
            errors.append(f"{component} manifest pins commit {tags[component]}, the locks hold {sorted(found)}")

    lz4 = set()
    for name in envs:
        assignments = []
        for number, line in enumerate(texts[name].splitlines(), start=1):
            if not line.strip() or line.startswith("#"):
                continue
            assignment = ENV_LINE.fullmatch(line)
            if assignment is None:
                errors.append(f"{name}:{number} is not a plain NAME=value line: {line!r}")
            else:
                assignments.append(assignment.groups())
        for variable, value in assignments:
            if not variable.endswith("_VERSION"):
                continue
            if variable == "LZ4_VERSION":
                lz4.add(value)
            elif variable not in ENV_NAMES:
                errors.append(f"{name} {variable} maps to no known component")
            elif value != pins.get(ENV_NAMES[variable]):
                errors.append(f"{name} {variable}={value}, the manifest pins "
                              f"{pins.get(ENV_NAMES[variable])}")

    rows = notice_rows(texts[NOTICES])
    for component in sorted(set(rows) - locked):
        errors.append(f"{NOTICES} has a row for {component}, which no board lock holds")
    for component in sorted(locked):
        found = rows.get(component, [])
        if len(found) != 1:
            errors.append(f"{NOTICES} has {len(found)} rows for {component}")
            continue
        if component in GIT:
            tag = tags[component]
            commit = next(iter(commits[component])) if len(commits[component]) == 1 else None
            line = re.search(rf"^\| `{re.escape(component)}`[^\n]*$", texts[NOTICES], re.MULTILINE)
            if COMMIT_REF.fullmatch(tag):
                expected = UNRELEASED
                if "tag `" in line.group(0):
                    errors.append(f"{NOTICES} {component} row names a tag, the manifest pins commit {tag}")
            else:
                expected = tag.removeprefix("v")
                if f"tag `{tag}`" not in line.group(0):
                    errors.append(f"{NOTICES} {component} row names another tag than {tag}")
            if commit is not None and f"commit `{commit}`" not in line.group(0):
                errors.append(f"{NOTICES} {component} row names another commit than {commit}")
        else:
            expected = pins.get(component)
        if found[0] != expected:
            errors.append(f"{NOTICES} says {component} {found[0]}, the pin is {expected}")
    lz4_row = re.search(r"^\| LZ4 library \|[^|]*\| ([^|]+?) \|", texts[NOTICES], re.MULTILINE)
    if len(lz4) != 1:
        errors.append(f"dependencies.env files disagree on LZ4_VERSION: {sorted(lz4)}")
    elif lz4_row is None or lz4_row.group(1) != next(iter(lz4)):
        errors.append(f"{NOTICES} LZ4 row does not say {next(iter(lz4))}")
    return errors


def replace_once(text: str, old: str, new: str) -> str:
    if text.count(old) < 1:
        raise AssertionError(f"mutation target missing: {old!r}")
    return text.replace(old, new, 1)


def self_test(texts: dict[str, str], locks: list[str], mans: list[str], envs: list[str]) -> int:
    """Each mutation changes one value and must fail the check."""
    mdns = re.search(r'espressif/mdns:\s*"==([^"]+)"',
                     texts["firmware/common/connectivity/idf_component.yml"]).group(1)
    m5 = re.search(r"^M5UNIFIED_VERSION=(\S+)$",
                   texts["firmware/esp-idf-cores3/dependencies.env"], re.MULTILINE).group(1)
    cores3_lock = "firmware/esp-idf-cores3/dependencies.lock"
    diagnostic_lock = next(name for name in locks if "/diagnostic/" in name)
    mdns_block = re.compile(r"(^  espressif/mdns:\n(?:    .*\n)*?    version: )(\S+)$", re.MULTILINE)
    m5gfx_block = re.compile(r"(^  m5stack/m5gfx:\n(?:    .*\n)*?    version: )(\S+)$", re.MULTILINE)

    def sub_lock(pattern: re.Pattern[str], value: str):
        return lambda text: pattern.sub(lambda m: m.group(1) + value, text, count=1)

    mutations = [
        ("mdns notices row", NOTICES,
         lambda t: replace_once(t, f"| `espressif/mdns` | {mdns} |", "| `espressif/mdns` | 1.15.1 |")),
        ("mdns notices row removed", NOTICES,
         lambda t: re.sub(r"^\| `espressif/mdns`.*\n", "", t, count=1, flags=re.MULTILINE)),
        ("m5gfx notices row", NOTICES,
         lambda t: re.sub(r"(^\| `m5stack/m5gfx` \| )\S+", r"\g<1>0.3.0", t, count=1, flags=re.MULTILINE)),
        ("h3 notices tag", NOTICES, lambda t: t.replace("tag `v", "tag `w", 1)),
        ("h3 notices commit", NOTICES,
         lambda t: re.sub(r"(embedded-h3-location` \(git, tag `[^`]+`, commit `)[0-9a-f]", r"\g<1>z", t, count=1)),
        # A tag pin gets a wrong tag. A commit pin gets a tag it does not have.
        ("codecs notices tag", NOTICES,
         lambda t: re.sub(r"(embedded-sensor-codecs` \(git, )(?:tag `v|(?=commit `))",
                          lambda m: m.group(1) + ("tag `w" if m.group(0).endswith("v") else "tag `v9.9.9`, "),
                          t, count=1)),
        ("codecs notices commit", NOTICES,
         lambda t: re.sub(r"(embedded-sensor-codecs` \(git, (?:tag `[^`]+`, )?commit `)[0-9a-f]", r"\g<1>z", t,
                          count=1)),
        # A tag the notices row does not name, or a commit no lock holds.
        ("codecs manifest ref", GIT[CODECS],
         lambda t: re.sub(r'^(\s+version:\s+")(.)', lambda m: m.group(1) + ("w" if m.group(2) == "v" else
                          "0" if m.group(2) != "0" else "1"), t, count=1, flags=re.MULTILINE)),
        ("codecs commit in the diagnostic lock", diagnostic_lock,
         lambda t: re.sub(r"(^  walkthru-earth/embedded-sensor-codecs:\n(?:    .*\n)*?    version: )[0-9a-f]",
                          r"\g<1>0", t, count=1, flags=re.MULTILINE)),
        ("codecs missing from the CoreS3 lock", cores3_lock,
         lambda t: t.replace("  walkthru-earth/embedded-sensor-codecs:\n", "  walkthru-earth/embedded-sensor-codecz:\n", 1)),
        ("lz4 notices row", NOTICES,
         lambda t: re.sub(r"(^\| LZ4 library \|[^|]*\| )\S+", r"\g<1>9.9.9", t, count=1, flags=re.MULTILINE)),
        ("mdns in the CoreS3 lock", cores3_lock, sub_lock(mdns_block, "1.15.1")),
        ("mdns in the diagnostic lock", diagnostic_lock, sub_lock(mdns_block, "1.15.1")),
        ("mdns missing from the diagnostic lock", diagnostic_lock,
         lambda t: t.replace("  espressif/mdns:\n", "  espressif/mdnz:\n", 1)),
        ("m5gfx in the CoreS3 lock", cores3_lock, sub_lock(m5gfx_block, "0.3.0")),
        ("mdns manifest pin", "firmware/common/connectivity/idf_component.yml",
         lambda t: replace_once(t, f'"=={mdns}"', '"==1.15.1"')),
        ("M5Unified in dependencies.env", "firmware/esp-idf-cores3/dependencies.env",
         lambda t: replace_once(t, f"M5UNIFIED_VERSION={m5}", "M5UNIFIED_VERSION=0.3.0")),
        ("led_strip in dependencies.env", "firmware/esp-idf-waveshare-sim7670g/dependencies.env",
         lambda t: re.sub(r"^LED_STRIP_VERSION=\S+", "LED_STRIP_VERSION=3.1.0", t, count=1, flags=re.MULTILINE)),
        ("LZ4 in one dependencies.env", "firmware/esp-idf-cores3/dependencies.env",
         lambda t: re.sub(r"^LZ4_VERSION=\S+", "LZ4_VERSION=1.11.1", t, count=1, flags=re.MULTILINE)),
        ("export prefix in dependencies.env", "firmware/esp-idf-cores3/dependencies.env",
         lambda t: replace_once(t, f"M5UNIFIED_VERSION={m5}", f"export M5UNIFIED_VERSION={m5}")),
        ("trailing comment in dependencies.env", "firmware/esp-idf-cores3/dependencies.env",
         lambda t: replace_once(t, f"M5UNIFIED_VERSION={m5}", f"M5UNIFIED_VERSION={m5} # pinned")),
        ("spaced assignment in dependencies.env", "firmware/esp-idf-cores3/dependencies.env",
         lambda t: replace_once(t, f"M5UNIFIED_VERSION={m5}", f"M5UNIFIED_VERSION = {m5}")),
        ("notices row for a component no lock holds", NOTICES,
         lambda t: replace_once(t, "| `espressif/led_strip` |",
                                "| `espressif/esp_tinyusb` | 1.7.6 | CoreS3 | Apache-2.0 | Copyright Espressif |\n"
                                "| `espressif/led_strip` |")),
    ]
    missed = 0
    for label, name, mutate in mutations:
        changed = dict(texts)
        changed[name] = mutate(texts[name])
        if changed[name] == texts[name]:
            print(f"FAIL mutation {label} changed nothing in {name}")
            missed += 1
        elif not check(changed, locks, mans, envs):
            print(f"FAIL mutation {label} in {name} passed the check")
            missed += 1
        else:
            print(f"component pin mutation caught: {label}")
    return missed


def cache_reuse_test() -> int:
    """1 when the codecs cache keeps or trusts a clone of the wrong commit.

    Runs against a local repository with two commits, so it needs no network.
    """
    with tempfile.TemporaryDirectory() as scratch:
        base = Path(scratch)
        upstream = base / "upstream"

        def git(*args: str, where: Path = upstream) -> str:
            return subprocess.run(["git", "-C", str(where), *args], check=True,
                                  capture_output=True, text=True).stdout.strip()

        subprocess.run(["git", "init", "--quiet", str(upstream)], check=True)
        git("config", "uploadpack.allowAnySHA1InWant", "true")
        # A global commit.gpgSign or tag.gpgSign would make the fixture commit
        # and tag ask for a key. The repository config overrides both.
        for key, value in (("user.name", "t"), ("user.email", "t@t"), ("commit.gpgSign", "false"),
                           ("tag.gpgSign", "false")):
            git("config", key, value)
        for step in ("one", "two"):
            (upstream / "f").write_text(step)
            git("add", "f")
            git("commit", "--quiet", "-m", step)
            if step == "one":
                first = git("rev-parse", "HEAD")
        release = git("rev-parse", "HEAD")
        url = upstream.as_uri()

        # A commit clone verifies a later tag at the same commit.
        cache = base / "cache"
        sensor_codecs_library.fetch(release, release, cache, url)
        git("tag", "v9.9.9", release)
        git("tag", "v9.9.8", first)
        try:
            sensor_codecs_library.fetch("v9.9.9", release, cache, url)
        except (ValueError, subprocess.CalledProcessError) as error:
            print(f"FAIL a tag at the cached commit does not verify: {error}")
            return 1
        try:
            sensor_codecs_library.fetch("v9.9.8", release, cache, url)
        except ValueError:
            print("component pin mutation caught: codecs cached tag at another commit")
        else:
            print("FAIL a tag at another commit verified against the cached clone")
            return 1

        # Mid repin the manifest names one commit and the locks another. The
        # failed fetch must leave no folder, so the next run after the pins
        # agree clones again. Checked for a commit pin and for a tag pin.
        for label, wrong, right in (("commit", first, release), ("tag", "v9.9.8", "v9.9.9")):
            cache = base / f"cache-{label}"
            try:
                sensor_codecs_library.fetch(wrong, release, cache, url)
            except ValueError:
                print(f"component pin mutation caught: codecs {label} pin against other locks")
            else:
                print(f"FAIL a {label} pin at another commit fetched")
                return 1
            left = sorted(path.name for path in cache.iterdir() if path.suffix != ".lock")
            if left:
                print(f"FAIL a failed {label} fetch left {left} in the cache")
                return 1
            try:
                target = sensor_codecs_library.fetch(right, release, cache, url)
            except (ValueError, subprocess.CalledProcessError) as error:
                print(f"FAIL a {label} pin did not fetch once the pins agree: {error}")
                return 1
            if git("rev-parse", "HEAD", where=target) != release:
                print(f"FAIL the {label} pin fetched another commit")
                return 1

        # A folder an older helper left named for one commit but holding
        # another is removed and cloned again, never trusted.
        cache = base / "cache-stale"
        stale = cache / release
        subprocess.run(["git", "clone", "--quiet", url, str(stale)], check=True)
        git("-c", "advice.detachedHead=false", "checkout", "--quiet", first, where=stale)
        try:
            target = sensor_codecs_library.fetch(release, release, cache, url)
        except (ValueError, subprocess.CalledProcessError) as error:
            print(f"FAIL a stale cache folder was trusted: {error}")
            return 1
        if git("rev-parse", "HEAD", where=target) != release:
            print("FAIL a stale cache folder was kept")
            return 1
    print("codecs cache reuse: a commit clone verifies a later tag, a failed fetch leaves no folder, "
          "a stale folder is cloned again")
    return 0


def main() -> int:
    texts, locks, mans, envs = load(ROOT)
    errors = check(texts, locks, mans, envs)
    for error in errors:
        print(f"FAIL {error}")
    if errors:
        return 1
    if self_test(texts, locks, mans, envs):
        return 1
    if cache_reuse_test():
        return 1
    print(f"PASS component pins agree across {len(mans)} manifests, {len(locks)} locks, "
          f"{len(envs)} dependencies.env files and {NOTICES}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
