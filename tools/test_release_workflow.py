"""Host test that pins the safety rules of .github/workflows/release.yml (#45).

actionlint and zizmor catch unpinned actions and template injection, but not a
widened job permission, persisted checkout credentials, a cache, a secrets
reference, a lost tag gate, a lost --draft or a weaker tag pattern. check()
reads the workflow and returns one finding per broken rule. main() proves the
real file is clean and that each mutation in MUTATIONS gives a finding, so a
rule that stops matching anything fails here too.

PyYAML is pinned in pixi.toml for this test.
"""

from __future__ import annotations

import fnmatch
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile

import yaml

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
DOCS = ROOT / "docs" / "shared" / "development.md"

# A release tag is Semantic Versioning that the firmware version parser
# (firmware/common/src/ota_transfer.cpp) reads as a tag. MAJOR, MINOR and PATCH
# stay under 10^9 so they fit its u32, and there is no build metadata since the
# tag is part of every asset name. A tag must not end like a git describe
# suffix or -dirty, which the parser would read as commits after a shorter tag
# or strip. LAN OTA orders boards by this version (#40).
_ID = r"(0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*)"
_CORE = r"(0|[1-9][0-9]{0,8})"
TAG_PATTERN = rf"^v{_CORE}\.{_CORE}\.{_CORE}(-{_ID}(\.{_ID})*)?$"
DESCRIBE_PATTERN = r"(-(0|[1-9][0-9]*)-g[0-9a-f]{4,64}|-dirty)$"
TAG_MESSAGE = "must be vMAJOR.MINOR.PATCH with an optional pre-release, see docs/shared/development.md#cutting-a-release"
RELEASE_IF = "github.event_name == 'push' && github.ref_type == 'tag'"
SHA_PIN = re.compile(r"^[^@\s]+@[0-9a-f]{40}$")
# Any secrets context inside an expression, such as secrets.X, secrets['X'] or
# toJSON(secrets).
SECRETS_EXPR = re.compile(r"\$\{\{[^}]*\bsecrets\b")
# The one REST call the workflow may make, the guard's read of every release.
# releases/latest skips drafts, so a narrower read would miss an earlier draft.
GUARD_API = 'tags="$(gh api --paginate "repos/${GITHUB_REPOSITORY}/releases" --jq \'.[].tag_name\')"'
TAG_CHECK = re.compile(r'^if \[\[ ! "\$\{([A-Z_]+)\}" =~ (\S+) \]\] \|\| \[\[ "\$\{\1\}" =~ (\S+) \]\]; then$')
# The commit time, so __DATE__ and __TIME__ in the app description come from
# the commit and not from the runner clock.
EPOCH = 'SOURCE_DATE_EPOCH="$(git log -1 --format=%ct HEAD)"'
IDENTITY = re.compile(r'^pixi run release-identity --board "\$\{BOARD\}" --app "\$\{APP\}" --build "\$\{build\}" \\$')
FIRST_FLASH = ['pixi run first-flash-image make --board "${BOARD}" --build "${build}" \\',
               '--out "dist/${stem}.first-flash.hex"']
IDENTITY_TAG = re.compile(r'^jq -e --arg tag "\$\{TAG\}" \'\.app_version == \$tag\' "\$\{file\}" >/dev/null \|\| \{$')
# The whole gh release create call. A flag has a short form too, such as -p for
# --prerelease, so the call is compared as a whole and not searched for flags.
CREATE = ['gh release create "${TAG}" dist/* \\', '--repo "${GITHUB_REPOSITORY}" \\', "--draft \\", "--verify-tag \\",
          '"${prerelease[@]}" \\', '--title "${TAG}" \\', '--notes "${notes}"']
PERMISSIONS = {
    "build": {"contents": "read"},
    "assemble": {},
    "release": {"contents": "write", "id-token": "write", "attestations": "write"},
}


def steps(job: dict) -> list[dict]:
    return job.get("steps") or []


def uses(step: dict) -> str:
    return str(step.get("uses", "")).split("@", 1)[0]


def if_blocks(run: str, opener: re.Pattern[str]) -> list[list[str]]:
    """The stripped `then` branch lines of every `if` whose first line matches
    opener. An `else` or `elif` branch is left out, so an `exit 1` there cannot
    pass for the failure exit. Lines before the opener are skipped, so the
    opener may sit inside an outer if, as the tag check in release.yml does.
    The block ends at the first `fi` after the opener, so an if nested inside
    the `then` branch would end it early."""
    blocks, body, in_then = [], None, False
    for line in (raw.strip() for raw in run.splitlines()):
        if body is None:
            if opener.match(line):
                body, in_then = [], True
        elif line == "fi":
            blocks.append(body)
            body = None
        elif line == "else" or line.startswith("elif "):
            in_then = False
        elif in_then:
            body.append(line)
    if body is not None:
        blocks.append(body)
    return blocks


def epoch_before(run: str, command: str) -> bool:
    """SOURCE_DATE_EPOCH is set and exported before the first line holding command."""
    lines = [line.strip() for line in run.splitlines()]
    at = next((i for i, line in enumerate(lines) if command in line), None)
    if at is None:
        return False
    head = lines[:at]
    return EPOCH in head and "export SOURCE_DATE_EPOCH" in head[head.index(EPOCH):]


def check_identity(build: dict, release: dict) -> list[str]:
    """Each image is checked against the tag before staging, and the release
    job refuses an identity file that names another version."""
    found = []
    by_name = {step.get("name"): str(step.get("run", "")) for step in steps(build)}
    if not epoch_before(by_name.get("Build", ""), 'pixi run "${task[@]}"'):
        found.append(f"the Build step must export {EPOCH} before the board build")
    stage = by_name.get("Stage release files", "")
    if not epoch_before(stage, "sbom-create --format"):
        found.append(f"the Stage step must export {EPOCH} before sbom-create")
    lines = [line.strip() for line in stage.splitlines()]
    calls = [i for i, line in enumerate(lines) if "release-identity" in line]
    if len(calls) != 1 or not IDENTITY.match(lines[calls[0]]) or calls[0] + 1 >= len(lines) or \
            lines[calls[0] + 1] != '--expect-version "${expect}" --out "dist/${stem}.identity.json"':
        found.append("the Stage step must run release-identity once on the board build with the expected version")
    elif not any(line.startswith("cp ") and ".bin" in line for line in lines[calls[0]:]):
        found.append("the Stage step must check the identity before it copies the image")
    # The first flash image comes from the checked build and is made once.
    images = [i for i, line in enumerate(lines) if "first-flash-image" in line]
    if len(images) != 1 or (calls and images[0] < calls[0]) or lines[images[0]:images[0] + 2] != FIRST_FLASH:
        found.append("the Stage step must make the first flash image once, from the board build, after the identity check")
    tag_then = if_blocks(stage, TAG_CHECK)
    branch = stage.split('label="${REF_NAME}"', 1)
    if len(branch) != 2 or branch[1].split("else", 1)[0].strip() != 'expect="${REF_NAME}"':
        found.append("a tag build must expect the tag as the app version")
    if not tag_then:
        found.append("the Stage step lost its tag check")
    notes = next((str(step.get("run", "")) for step in steps(release) if step.get("name") == "Create draft release"), "")
    note_lines = [line.strip() for line in notes.splitlines()]
    hits = [i for i, line in enumerate(note_lines) if IDENTITY_TAG.match(line)]
    if len(hits) != 1 or "exit 1" not in note_lines[hits[0]:hits[0] + 4] or \
            'identities=(dist/*.identity.json)' not in note_lines:
        found.append("the release job must fail when an identity file does not name the tag")
    empty = if_blocks(notes, re.compile(r'^if \(\( \$\{#identities\[@\]\} == 0 \)\); then$'))
    if len(empty) != 1 or "exit 1" not in empty[0]:
        found.append("the release job must fail when no identity file was staged")
    return found


def check(text: str) -> list[str]:
    """Every broken rule in the workflow text, empty when all hold."""
    found = []
    if "secrets." in text or "secrets[" in text or SECRETS_EXPR.search(text):
        found.append("the workflow references secrets, it must only use github.token")
    try:
        doc = yaml.safe_load(text)
    except yaml.YAMLError as error:
        return [*found, f"not valid YAML, {error}"]
    # PyYAML reads the bare key `on` as True.
    triggers = doc.get("on", doc.get(True))
    if not isinstance(triggers, dict) or set(triggers) != {"push", "workflow_dispatch"}:
        found.append("triggers must be exactly push and workflow_dispatch")
    elif triggers["push"] != {"tags": ["v*"]}:
        found.append("push must trigger on v* tags only")
    if doc.get("permissions") != {}:
        found.append("top level permissions must be {}")
    jobs = doc.get("jobs") or {}
    if set(jobs) != set(PERMISSIONS):
        found.append(f"jobs must be exactly {sorted(PERMISSIONS)}")
    for name, want in PERMISSIONS.items():
        job = jobs.get(name) or {}
        if job.get("permissions") != want:
            found.append(f"job {name} permissions must be {want}")
    for name, job in jobs.items():
        for step in steps(job):
            ref = str(step.get("uses", ""))
            if ref and not SHA_PIN.match(ref):
                found.append(f"job {name} uses {ref} without a full commit SHA")
            if uses(step) == "actions/checkout" and (step.get("with") or {}).get("persist-credentials") is not False:
                found.append(f"job {name} checkout must set persist-credentials false")
            if uses(step) == "prefix-dev/setup-pixi":
                options = step.get("with") or {}
                if options.get("cache") is not False or "cache-write" in options:
                    found.append(f"job {name} setup-pixi must set cache false")
            if uses(step).startswith("actions/cache"):
                found.append(f"job {name} uses {uses(step)}, release builds take no cache")
    release = jobs.get("release") or {}
    if release.get("if") != RELEASE_IF:
        found.append(f"job release must run only if {RELEASE_IF}")
    for name, job in jobs.items():
        if name != "release" and "if" in job:
            found.append(f"job {name} must not be skipped")

    run = {name: "\n".join(str(step.get("run", "")) for step in steps(job)) for name, job in jobs.items()}
    for name in ("build", "release"):
        patterns = re.findall(r'=~ (\S+) \]\]', run.get(name, ""))
        if patterns != [TAG_PATTERN, DESCRIBE_PATTERN]:
            found.append(f"job {name} must check the tag once against {TAG_PATTERN} and {DESCRIBE_PATTERN}, "
                         f"found {patterns}")
        # The check fails the job only while its own block exits 1.
        blocks = if_blocks(run.get(name, ""), TAG_CHECK)
        if len(blocks) != 1 or "exit 1" not in blocks[0]:
            found.append(f"job {name} tag check must exit 1 when the tag does not match")
    create = [line for line in run.get("release", "").splitlines() if "gh release" in line]
    if len(create) != 1 or "gh release create" not in create[0]:
        found.append("job release must call gh release only to create")
    release_run = run.get("release", "")
    for flag in ("--draft", "--verify-tag"):
        if not re.search(rf"^\s*{flag} \\$", release_run, re.M):
            found.append(f"gh release create must pass {flag}")
    # An unmarked v0.1.0-rc.1 would show as the latest release once published.
    # A marked v0.1.0 would never show as it. So the mark starts empty, is set in
    # the one block and is used once, and no other line touches it.
    blocks = if_blocks(release_run, re.compile(r'^if \[\[ "\$\{TAG\}" == \*-\* \]\]; then$'))
    marks = [line.strip() for line in release_run.splitlines() if "prerelease" in line]
    if blocks != [["prerelease=(--prerelease)"]] or \
            marks != ["prerelease=()", "prerelease=(--prerelease)", '"${prerelease[@]}" \\']:
        found.append("gh release create must mark a pre-release tag, and no other, with --prerelease")
    lines = [line.strip() for line in release_run.splitlines()]
    at = next((i for i, line in enumerate(lines) if line.startswith("gh release create")), len(lines))
    if lines[at:] != CREATE:
        found.append(f"gh release create must be the last command and exactly {CREATE}")
    if "--draft=false" in text or "--latest" in text or re.search(r"\bdraft\W{0,3}false", text):
        found.append("the workflow must never publish")
    # gh api and curl could patch or publish a release behind gh release.
    api = [line.strip() for line in text.splitlines() if "gh api" in line or "curl" in line]
    if api != [GUARD_API]:
        found.append(f"the only REST call must be the guard read {GUARD_API}, found {api}")
    order = [step.get("name", uses(step)) for step in steps(release)]
    wanted = ["Refuse an existing release", "Attest build provenance", "Create draft release"]
    if [step for step in order if step in wanted] != wanted:
        found.append(f"job release must run {wanted} in that order")
    guard = next((step for step in steps(release) if step.get("name") == wanted[0]), {})
    # Its own block must exit 1. The tag check in the same step exits 1 too,
    # so a search of the whole step would hide a lost guard exit.
    blocks = if_blocks(str(guard.get("run", "")), re.compile(r'^if grep -Fxq -- "\$\{TAG\}" <<<"\$\{tags\}"; then$'))
    if len(blocks) != 1 or "exit 1" not in blocks[0]:
        found.append("the existing release guard must fail when the tag has a release")

    found += check_identity(jobs.get("build") or {}, release)

    # The board artifacts and the joined artifact must not share a pattern.
    uploaded = {name: [str((step.get("with") or {}).get("name", "")) for step in steps(job)
                       if uses(step) == "actions/upload-artifact"] for name, job in jobs.items()}
    pattern = next((str(step["with"].get("pattern")) for step in steps(jobs.get("assemble") or {})
                    if uses(step) == "actions/download-artifact" and "pattern" in (step.get("with") or {})), "")
    boards = [n.replace("${{ matrix.name }}", "cores3") for n in uploaded.get("build", [])]
    if not pattern or not boards or not all(fnmatch.fnmatchcase(n, pattern) for n in boards):
        found.append("the assemble download pattern must match every board artifact")
    if any(fnmatch.fnmatchcase(n, pattern) for n in uploaded.get("assemble", [])):
        found.append(f"the assemble download pattern {pattern} also matches the joined artifact")
    return found


GOOD_TAGS = ("v1.2.0", "v0.0.1-rc.1", "v0.1.0-rc.1", "v1.2.1-rc.1", "v0.0.0", "v999999999.999999999.0",
             "v1.0.0-alpha.beta.1", "v1.0.0-0.3.7", "v1.0.0-x-y-z--", "v1.0.0-rc-gold", "v1.0.0-gabcd",
             "v1.0.0-3-gabc", "v1.0.0-3-gABCD", "v1.0.0-03-gabcd", "v1.0.0-dirty.1")
BAD_TAGS = ("v", "1.2.0", "v1/2", "v1 2", "v1;rm", "v1$(x)", "../v1", "v1\n", "v1.2.0\n", "v2_beta", "v1.2",
            "v1.2.0.0", "v01.2.0", "v1.02.0", "v1.2.00", "v1.2.0-", "v1.2.0-01", "v1.2.0-rc..1", "v1.2.0-rc.",
            "v1.2.0+build", "v1.2.0-rc+1", "v1000000000.0.0", "V1.2.0", "v1.2.0-3-gabc1234",
            "v1.2.0-0-gabcd", "v1.2.0-rc-3-gabcd", "v1.2.0-rc.1-12-g0a1b2c3", "v1.2.0-dirty",
            "v1.2.0-rc.1-dirty", "v1.2.0_x")


def tag_ok(tag: str) -> bool:
    return re.fullmatch(TAG_PATTERN, tag) is not None and re.search(DESCRIBE_PATTERN, tag) is None


def check_tag_pattern() -> None:
    """The rule takes every good tag and refuses every bad one, in Python and in
    bash running the workflow's own check line from each job."""
    for good in GOOD_TAGS:
        assert tag_ok(good), good
    for bad in BAD_TAGS:
        assert not tag_ok(bad), bad
    doc = yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))
    for name in ("build", "release"):
        run = "\n".join(str(step.get("run", "")) for step in steps(doc["jobs"][name]))
        lines = [line.strip() for line in run.splitlines() if TAG_CHECK.match(line.strip())]
        assert len(lines) == 1, (name, lines)
        var = TAG_CHECK.match(lines[0]).group(1)
        script = f'{lines[0]}\n  exit 1\nfi\nexit 0\n'
        for tag in (*GOOD_TAGS, *BAD_TAGS):
            result = subprocess.run(["bash", "-c", script], env=dict(os.environ, **{var: tag}),
                                    capture_output=True, text=True, timeout=10, check=False)
            assert result.returncode == (0 if tag in GOOD_TAGS else 1), (name, tag, result.stderr)


# Each break must change the file and give at least one finding.
MUTATIONS = [
    ("build gets contents write", "    permissions:\n      contents: read\n",
     "    permissions:\n      contents: write\n"),
    ("checkout keeps credentials", "persist-credentials: false", "persist-credentials: true"),
    ("setup-pixi cache on", "cache: false", "cache: true"),
    ("secrets token", "GH_TOKEN: ${{ github.token }}\n          TAG",
     "GH_TOKEN: ${{ secrets.RELEASE_PAT }}\n          TAG"),
    ("release gate removed", f"    if: {RELEASE_IF}\n", ""),
    ("release gate widened", f"    if: {RELEASE_IF}\n", "    if: github.ref_type == 'tag'\n"),
    ("draft removed", "            --draft \\\n", ""),
    ("verify-tag removed", "            --verify-tag \\\n", ""),
    ("pre-release mark removed", '            "${prerelease[@]}" \\\n', ""),
    ("pre-release mark on no tag", '"${TAG}" == *-* ]]', '"${TAG}" == "" ]]'),
    ("pre-release mark on every tag", '            "${prerelease[@]}" \\\n',
     '            "${prerelease[@]}" \\\n            --prerelease \\\n'),
    ("pre-release mark from the start", "          prerelease=()\n", "          prerelease=(--prerelease)\n"),
    ("pre-release mark emptied after the block", "            prerelease=(--prerelease)\n          fi\n",
     "            prerelease=(--prerelease)\n          fi\n          prerelease=()\n"),
    ("pre-release mark set again after the block", "            prerelease=(--prerelease)\n          fi\n",
     "            prerelease=(--prerelease)\n          fi\n          prerelease+=(--prerelease)\n"),
    ("pre-release mark on every tag, short flag", '            "${prerelease[@]}" \\\n',
     '            "${prerelease[@]}" \\\n            -p \\\n'),
    ("pre-release mark on every tag, short flag on the first line", 'gh release create "${TAG}" dist/* \\\n',
     'gh release create -p "${TAG}" dist/* \\\n'),
    ("pre-release mark on every tag, joined short flags", "            --draft \\\n",
     "            --draft \\\n            -dp \\\n"),
    ("tag regex weakened", f'=~ {TAG_PATTERN} ]]', '=~ ^v ]]'),
    ("tag regex back to any text", f'=~ {TAG_PATTERN} ]]', '=~ ^v[0-9A-Za-z._-]+$ ]]'),
    ("build describe check dropped", f' || [[ "${{REF_NAME}}" =~ {DESCRIBE_PATTERN} ]]', ""),
    ("release describe check dropped", f' || [[ "${{TAG}}" =~ {DESCRIBE_PATTERN} ]]', ""),
    ("describe check without -dirty", DESCRIBE_PATTERN, r"-(0|[1-9][0-9]*)-g[0-9a-f]{4,64}$"),
    ("publish added", '--notes "${notes}"', '--notes "${notes}"\n          gh release edit "${TAG}" --draft=false'),
    ("guard removed", 'if grep -Fxq -- "${TAG}" <<<"${tags}"; then', 'if false; then'),
    ("guard exit lost", 'then re-run."\n            exit 1', 'then re-run."\n            true'),
    ("guard reads only the latest release", '"repos/${GITHUB_REPOSITORY}/releases" --jq',
     '"repos/${GITHUB_REPOSITORY}/releases/latest" --jq'),
    ("build tag check exit lost", f'{TAG_MESSAGE}"\n              exit 1',
     f'{TAG_MESSAGE}"\n              true'),
    ("release tag check exit lost", f'{TAG_MESSAGE}"\n            exit 1',
     f'{TAG_MESSAGE}"\n            true'),
    ("guard exit moved to else", 'then re-run."\n            exit 1', 'then re-run."\n            else\n            exit 1'),
    ("release tag check exit moved to else", f'{TAG_MESSAGE}"\n            exit 1',
     f'{TAG_MESSAGE}"\n            else\n            exit 1'),
    ("all secrets as JSON", "GH_TOKEN: ${{ github.token }}\n          TAG",
     "GH_TOKEN: ${{ github.token }}\n          ALL: ${{ toJSON(secrets) }}\n          TAG"),
    ("publish through the REST API", '--notes "${notes}"',
     '--notes "${notes}"\n          gh api -X PATCH "repos/${GITHUB_REPOSITORY}/releases/1" -F draft=false'),
    ("publish through curl", '--notes "${notes}"',
     '--notes "${notes}"\n          curl -X PATCH -d \'{"draft":false}\' "https://api.github.com/x"'),
    ("artifact pattern overlaps", "pattern: board-*", "pattern: '*'"),
    ("action unpinned", "actions/attest-build-provenance@4d101475d8b20a2381f78447822ac1eab6504dd8",
     "actions/attest-build-provenance@v4"),
    ("pull_request_target", "  workflow_dispatch:\n", "  workflow_dispatch:\n  pull_request_target:\n"),
    ("top level write-all", "\npermissions: {}\n", "\npermissions: write-all\n"),
    ("cache action", "      - name: Install pinned ESP-IDF\n",
     "      - uses: actions/cache/restore@55cc8345863c7cc4c66a329aec7e433d2d1c52a9\n"
     "        with:\n          path: ~/.espressif\n          key: k\n"
     "      - name: Install pinned ESP-IDF\n"),
    ("build epoch lost", '          SOURCE_DATE_EPOCH="$(git log -1 --format=%ct HEAD)"\n          export SOURCE_DATE_EPOCH\n'
     '          read -r -a task', "          read -r -a task"),
    ("build epoch not exported", '          export SOURCE_DATE_EPOCH\n          read -r -a task', "          read -r -a task"),
    ("sbom epoch lost", '          SOURCE_DATE_EPOCH="$(git log -1 --format=%ct HEAD)"\n          export SOURCE_DATE_EPOCH\n'
     '          pixi run idf -C', "          pixi run idf -C"),
    ("build epoch from the clock", 'SOURCE_DATE_EPOCH="$(git log -1 --format=%ct HEAD)"\n          export SOURCE_DATE_EPOCH\n'
     '          read -r -a task', 'SOURCE_DATE_EPOCH="$(date +%s)"\n          export SOURCE_DATE_EPOCH\n          read -r -a task'),
    ("identity check removed", '            pixi run release-identity --board "${BOARD}" --app "${APP}" --build "${build}" \\\n'
     '              --expect-version "${expect}" --out "dist/${stem}.identity.json"\n', "            true\n"),
    ("identity check expects nothing", '--expect-version "${expect}"', '--expect-version "${label}"'),
    ("tag build expects describe", '            expect="${REF_NAME}"\n', '            expect="$(git describe --always --tags)"\n'),
    ("identity after copy", '          cp "${build}/${APP}.bin" "dist/${stem}.bin"\n', ""),
    ("first flash image lost", FIRST_FLASH[0], 'true \\'),
    ("first flash image from another build", FIRST_FLASH[0], FIRST_FLASH[0].replace("${build}", "${PROJECT}/build/other")),
    ("first flash image without its own name", FIRST_FLASH[1], '--out "dist/${stem}.bin"'),
    ("release skips the tag check", ".app_version == $tag", ".app_version != null"),
    ("release ignores a wrong tag", 'does not name ${TAG}"\n              exit 1', 'does not name ${TAG}"\n              true'),
    ("release accepts no identity", 'no identity file in the release files"\n            exit 1',
     'no identity file in the release files"\n            true'),
]


# A fake gh that fails `run list` FAKE_FAILS times, then succeeds with empty
# output FAKE_EMPTY times, as `--jq '.[0].databaseId // empty'` does before the
# run shows up, then prints FAKE_ID. It passes `run watch`. Each call appends
# one line to FAKE_LOG.
FAKE_GH = """#!/usr/bin/env bash
echo "$*" >> "${FAKE_LOG}"
if [[ "$1 $2" == "run watch" ]]; then exit 0; fi
calls="$(grep -c '^run list' "${FAKE_LOG}")"
if (( calls <= FAKE_FAILS )); then exit 1; fi
if (( calls <= FAKE_FAILS + FAKE_EMPTY )); then exit 0; fi
echo "${FAKE_ID}"
"""


def wait_snippet() -> str:
    """The shell block of step 2 in the docs Cutting a release steps."""
    docs = DOCS.read_text(encoding="utf-8")
    step = docs.split("2. Wait for the Release workflow", 1)[1]
    return step.split("```sh\n", 1)[1].split("```", 1)[0]


def check_wait_loop() -> None:
    """The docs wait loop gives up after its cap even when gh keeps failing,
    and watches the run once gh finds it (#45)."""
    snippet = wait_snippet()
    assert "until " not in snippet and "while true" not in snippet, snippet
    with tempfile.TemporaryDirectory() as raw:
        bin_dir = Path(raw)
        fake_sleep = '#!/usr/bin/env bash\necho "sleep $*" >> "${FAKE_LOG}"\n'
        for name, body in (("gh", FAKE_GH), ("sleep", fake_sleep)):
            (bin_dir / name).write_text(body)
            (bin_dir / name).chmod(0o755 | stat.S_IXUSR)
        # (gh failures, empty successes, polls, exit code). Both failure
        # modes give up after 30 polls, and a hit after either one is watched.
        cases = ((1000, 0, 30, 1), (0, 1000, 30, 1), (3, 0, 4, 0), (0, 3, 4, 0), (2, 2, 5, 0))
        for fails, empty, polls, want_rc in cases:
            log = bin_dir / f"log-{fails}-{empty}"
            env = dict(os.environ, PATH=f"{bin_dir}{os.pathsep}{os.environ['PATH']}", FAKE_LOG=str(log),
                       FAKE_FAILS=str(fails), FAKE_EMPTY=str(empty), FAKE_ID="4242")
            result = subprocess.run(["bash", "-c", snippet], env=env, capture_output=True, text=True,
                                    timeout=30, check=False)
            assert result.returncode == want_rc, (fails, empty, result.returncode, result.stderr)
            calls = ["run list" if call.startswith("run list ") else call for call in log.read_text().splitlines()]
            # Each poll but the last is followed by one sleep. A hit is watched
            # once, and a miss is reported and never watched.
            want = []
            for poll in range(polls):
                want.append("run list")
                if poll < polls - 1:
                    want.append("sleep 10")
            if not want_rc:
                want.append("run watch 4242 --exit-status")
            assert calls == want, (fails, empty, calls)
            assert ("after 5 minutes" in result.stderr) == bool(want_rc), result.stderr

def main() -> int:
    text = WORKFLOW.read_text(encoding="utf-8")
    clean = check(text)
    assert not clean, clean
    check_tag_pattern()
    check_wait_loop()
    for name, old, new in MUTATIONS:
        assert old in text, f"mutation {name} no longer applies, update it"
        found = check(text.replace(old, new))
        assert found, f"mutation {name} was not caught"
    print(f"release workflow tests passed, {len(MUTATIONS)} mutations caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
