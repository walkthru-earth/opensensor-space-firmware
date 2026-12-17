"""Build and run the device uploader tests (#81) on the host."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import boards
from host_cxx import CXX_STD

SOURCES = (
    "os_upload_sigv4.cpp",
    "os_upload_sts.cpp",
    "os_upload_policy.cpp",
    "os_upload_target.cpp",
    "os_upload_request.cpp",
    "os_upload_ledger.cpp",
    "os_upload_session.cpp",
)

# Each load bearing guard, broken one at a time. The tests must fail on every
# mutant (upload round decision 11). (name, file, text that occurs once, new).
MUTATIONS = (
    ("allow http to any host", "os_upload_target.cpp",
     "(!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))",
     "(!target.allow_http_lan))"),
    ("allow http without the owner flag", "os_upload_target.cpp",
     "(!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))",
     "(!rfc1918_ipv4(r.endpoint.host)))"),
    ("transport sends http anywhere", "os_upload_target.cpp",
     "return scheme == Scheme::Https || rfc1918_ipv4(host);",
     "return scheme == Scheme::Https || !host.empty();"),
    ("accept a public octet range", "os_upload_target.cpp",
     "(a[0] == 172 && a[1] >= 16 && a[1] <= 31)", "(a[0] == 172)"),
    ("let source.coop use another host", "os_upload_target.cpp",
     "if (e->host != kSourceCoopHost || e->port != 0)", "if (false)"),
    ("send a token on an s3 target", "os_upload_request.cpp",
     "if (token == params.keys.session_token.empty())",
     "if (token && params.keys.session_token.empty())"),
    ("README and AGENTS.md create only", "os_upload_policy.h",
     "return kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar;",
     "return kind != ObjectKind::Collection;"),
    ("Collection create only", "os_upload_target.h",
     "return create_only(kind) ? target.precondition : Precondition::None;",
     "return create_only(kind) || kind == ObjectKind::Collection\n"
     "             ? target.precondition\n             : Precondition::None;"),
    ("Azure on any host", "os_upload_target.cpp",
     "if (!e->host.ends_with(kAzureBlobSuffix) || e->port != 0 ||",
     "if (e->port != 0 ||"),
    ("prefix segments start with anything", "os_upload_target.cpp",
     "      if (!text::is_alnum(c))\n        return false;\n      segment_start = false;",
     "      segment_start = false;"),
    ("If-None-Match on GCS", "os_upload_target.cpp",
     "    if (gcs)\n      return Precondition::GenerationMatchZero;\n", ""),
    ("unsigned port in Host", "os_upload_request.cpp",
     "  signed_host.put(host_view);\n  if (port_ != 0 && port_ != 80 && port_ != 443) {",
     "  signed_host.put(host_view);\n  if (false) {"),
    ("Collection with a create only SAS", "os_upload_request.cpp",
     "if (!create_only(params.kind) && !sas->overwrite)", "if (false)"),
    ("Azure 409 as a failure", "os_upload_request.cpp",
     'if (status == 409 && error_code == "BlobAlreadyExists")', "if (false)"),
    ("add the STS offset", "os_upload_sts.cpp",
     "second - offset_s;", "second + offset_s;"),
    ("STS throttling stops", "os_upload_policy.cpp",
     'if (throttling_code(code) || code == "IDPCommunicationError")\n    return Outcome::Transient;',
     'if (code == "IDPCommunicationError")\n    return Outcome::Transient;'),
)

# The footer thing.board slug in a board's telemetry_contract.h.
FOOTER_BOARD = re.compile(r'^constexpr const char \*kBoard = "([^"]*)";$', re.MULTILINE)


def footer_slugs(root: Path) -> list[str]:
    """Each board's footer slug, read from its contract and checked against board.json (#144)."""
    slugs = []
    for board in boards.boards(root):
        contract = root / board.app / "telemetry_contract.h"
        found = FOOTER_BOARD.findall(contract.read_text())
        if len(found) != 1:
            raise SystemExit(f"{contract}: expected one kBoard footer slug, found {len(found)}")
        if found[0] != board.slug:
            raise SystemExit(f"{contract}: kBoard {found[0]!r} is not the board.json slug {board.slug!r}")
        slugs.append(found[0])
    return slugs


# The transport refuses an unsafe header before esp_http_client sees it (#258).
HEADER_GUARD = re.compile(
    r"for \(const Header &header : request\.headers\) \{[\s\S]{0,400}?"
    r"if \(!text::header_safe\(header\.name, header\.value\) \|\|[\s\S]{0,300}?"
    r"esp_http_client_set_header\(client,[\s\S]{0,120}?"
    r"return fail\(TransportError::Body\);")


def check_header_guard(root: Path) -> None:
    relative = "firmware/common/upload/src/os_upload_device.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    if len(HEADER_GUARD.findall(source)) != 1:
        raise SystemExit(f"FAIL {relative}: every header must pass "
                         "text::header_safe() before esp_http_client_set_header")
    if source.count("esp_http_client_set_header(") != 1:
        raise SystemExit(f"FAIL {relative}: one guarded set_header call only")


def compile_flags(root: Path) -> list[str]:
    return ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-I", str(root / "firmware/common/src")]


def build(root: Path, tests: Path, upload: Path, executable: Path, sanitize: bool) -> None:
    command = [*compile_flags(root), str(tests),
               *(str(upload / source) for source in SOURCES), "-o", str(executable)]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    subprocess.run(command, check=True)


def mutation_proofs(root: Path, directory: Path, slugs: list[str]) -> None:
    """Each guard in MUTATIONS is load bearing, the tests fail without it."""
    upload = root / "firmware/common/upload/src"
    # Plain objects once. A .cpp mutant rebuilds only its own file, a header
    # mutant rebuilds everything that includes it.
    objects = directory / "objects"
    objects.mkdir()
    units = {"test_upload.cpp": root / "tools/test_upload.cpp",
             **{source: upload / source for source in SOURCES}}
    for name, source in units.items():
        subprocess.run([*compile_flags(root), "-c", str(source), "-o", str(objects / f"{name}.o")],
                       check=True)
    for index, (name, relative, old, new) in enumerate(MUTATIONS):
        # test_upload.cpp includes "../firmware/common/upload/src/...", so the
        # mutant keeps the same layout.
        mutant = directory / f"mutant-{index}"
        shutil.copytree(upload, mutant / "firmware/common/upload/src")
        (mutant / "tools").mkdir()
        shutil.copy(root / "tools/test_upload.cpp", mutant / "tools/test_upload.cpp")
        target = mutant / "firmware/common/upload/src" / relative
        text = target.read_text()
        if text.count(old) != 1:
            raise SystemExit(f"mutation '{name}' text is not in {relative} once")
        target.write_text(text.replace(old, new))
        executable = mutant / "upload-test"
        if relative.endswith(".h"):
            build(root, mutant / "tools/test_upload.cpp", mutant / "firmware/common/upload/src",
                  executable, False)
        else:
            changed = mutant / f"{relative}.o"
            subprocess.run([*compile_flags(root), "-c", str(target), "-o", str(changed)], check=True)
            linked = [str(changed if unit == relative else objects / f"{unit}.o") for unit in units]
            subprocess.run(["clang++", *linked, "-o", str(executable)], check=True)
        result = subprocess.run([str(executable), *slugs], capture_output=True, text=True)
        if result.returncode == 0:
            raise SystemExit(f"mutation '{name}' was not caught")
        failed = result.stderr.strip().splitlines()
        print(f"upload mutation caught: {name} ({failed[-1][-90:] if failed else 'abort'})")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--skip-mutations", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    upload = root / "firmware/common/upload/src"
    slugs = footer_slugs(root)
    check_header_guard(root)
    with tempfile.TemporaryDirectory(prefix="os-upload-") as directory:
        executable = Path(directory) / "upload-test"
        build(root, root / "tools/test_upload.cpp", upload, executable, args.sanitize)
        subprocess.run([str(executable), *slugs], check=True)
        if not args.skip_mutations:
            mutation_proofs(root, Path(directory), slugs)
    print("upload SigV4 vectors, STS body and parser, policy, admission, order, "
          "targets, requests, ledger and session passed, dev keys for "
          f"{len(slugs)} footer slugs"
          + ("" if args.skip_mutations else f", {len(MUTATIONS)} mutations caught"))


if __name__ == "__main__":
    main()
