"""Build and run the LAN OTA transfer rule tests on the host."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
from host_cxx import CXX_STD

# The device glue must route its stale owner decisions through the pure
# helpers the C++ test covers, so dropping a call cannot pass unseen.
GLUE_CALLS = (
    re.compile(r"const auto generation = rules::owner_generation\(owner, ble::kMaxLanClients,\s*lan::connection_generation\);"),
    re.compile(r"const auto keep =\s*rules::stale_action\(progress, owner, generation, now_us,\s*owner_seen_us\);"),
    re.compile(r"owner_seen_us = rules::touch_seen\(upload\.progress\(\), upload\.owner\(\), owner,\s*now_us, owner_seen_us\);"),
    re.compile(r"return rules::lan_owner\(request\.peer, request\.link_generation\);"),
    re.compile(r"if \(rules::release_due\(progress, owner, generation\)\) \{\s*if \(upload\.release_staged\(owner\)\)"),
    re.compile(r"if \(rules::progress_due\(offset, offset \+ count, size\)\)\s*report_progress\(d\);"),
    re.compile(r"\.progress = \[\]\(void \*context\) \{ report_progress\(of\(context\)\); \},"),
    re.compile(r"device\.replies = &replies;\s*const auto result = upload\.handle\(\{request\.bytes, request\.length\}, owner\);\s*device\.replies = nullptr;"),
    # The version rule reads the running app and the slot through ESP-IDF.
    re.compile(r"version_length = strnlen\(app->version, sizeof\(app->version\)\);\s*std::memcpy\(version, app->version, version_length\);"),
    re.compile(r"\.project_name = \{project, length\},\s*\.version = \{version, version_length\}\}"),
    re.compile(r"esp_ota_get_partition_description\(d\.slot, &staged_desc\) != ESP_OK\)\s*return std::unexpected\(rules::SinkError::Failed\);"),
    re.compile(r"std::memcpy\(version\.data\(\), staged_desc\.version, version\.size\(\)\);\s*return version;"),
    re.compile(r"const bool rule_on = upload\.version_rule\(\) == rules::VersionRule::On;"),
    re.compile(r"if \(!rule_on\)\s*oslog\.printf\(\"OTA VERSION rule=off reason=running-untagged\\n\"\);"),
)

# Version rule mutants of ota_transfer.cpp. Each must make the C++ test fail,
# so the downgrade refusal and Semantic Versioning order cannot regress unseen.
VERSION_MUTANTS = {
    "downgrade accepted": (
        "  if (compare_versions(*image, *running) < 0)\n    return std::unexpected(Error::Downgrade);\n", ""),
    "equal version refused": (
        "compare_versions(*image, *running) < 0", "compare_versions(*image, *running) <= 0"),
    "first chunk version unchecked": (
        "  return check_version(staged);\n}", "  static_cast<void>(check_version(staged));\n  return {};\n}"),
    "slot version unchecked": (
        "  if (const auto version = check_version(*staged); !version)\n"
        "    return std::unexpected(fail(version.error()));\n", ""),
    "untagged running build refuses": (
        "  if (!running)\n    return {};\n", "  if (!running)\n    return std::unexpected(Error::Version);\n"),
    "rule reported on for an untagged build": (
        "             ? VersionRule::On\n             : VersionRule::OffRunningUntagged;",
        "             ? VersionRule::On\n             : VersionRule::On;"),
    "first -g taken as the hash": ('const auto g = text.rfind("-g");', 'const auto g = text.find("-g");'),
    "commit count ignored": ("  return a.commits <=> b.commits;", "  return std::strong_ordering::equal;"),
    "commit count dropped": ("    commits = *count;\n", ""),
    "dirty mark kept": ('  if (text.ends_with("-dirty"))\n    text.remove_suffix(6);\n', ""),
    "any letter in the hash": (
        "return is_digit(c) || (c >= 'a' && c <= 'f');", "return is_digit(c) || (c >= 'a' && c <= 'z');"),
    "three digit hash": ("constexpr std::size_t kMinHash = 4;", "constexpr std::size_t kMinHash = 3;"),
    "count with a leading zero": (
        "  if (!all_digits(count) || (count.size() > 1 && count[0] == '0'))\n    return std::nullopt;",
        "  if (!all_digits(count))\n    return std::nullopt;"),
    "count overflow wraps": (
        "    if (!count)\n      return std::unexpected(count.error());\n    commits = *count;",
        "    commits = count.value_or(0);"),
    "unparsable image accepted": (
        "  if (!image)\n    return std::unexpected(Error::Version);\n", "  if (!image)\n    return {};\n"),
    "pre-release above release": (
        "return a_release ? std::strong_ordering::greater\n                     : std::strong_ordering::less;",
        "return a_release ? std::strong_ordering::less\n                     : std::strong_ordering::greater;"),
    "release equal to pre-release": (
        "  if (a_release && b_release)\n    return std::strong_ordering::equal;\n"
        "  if (a_release || b_release)\n",
        "  if (a_release || b_release)\n    return std::strong_ordering::equal;\n  if (false)\n"),
    "numeric identifiers as text": (
        "    if (a.size() != b.size())\n      return a.size() <=> b.size();\n", ""),
    "numeric above alphanumeric": (
        "return a_number ? std::strong_ordering::less\n                    : std::strong_ordering::greater;",
        "return a_number ? std::strong_ordering::greater\n                    : std::strong_ordering::less;"),
    "longer pre-release lower": (
        "return left_done ? std::strong_ordering::less\n                       : std::strong_ordering::greater;",
        "return left_done ? std::strong_ordering::greater\n                       : std::strong_ordering::less;"),
    "prefix pre-release equal": (
        "    if (left_done && right_done)\n      return std::strong_ordering::equal;\n"
        "    if (left_done || right_done)\n",
        "    if (left_done || right_done)\n      return std::strong_ordering::equal;\n    if (false)\n"),
    "no overflow check": (
        "    if (value > (UINT32_MAX - digit) / 10)\n      return std::unexpected(VersionError::Overflow);\n", ""),
    "leading zero in core": (
        "  if (!all_digits(text) || (text.size() > 1 && text[0] == '0'))", "  if (!all_digits(text))"),
    "leading zero rule swapped": (
        "(!leading_zero_ok && all_digits(id)", "(leading_zero_ok && all_digits(id)"),
    "empty identifier accepted": ("if (id.empty() || !std::all_of", "if (!std::all_of"),
    "unterminated field accepted": (
        "  if (end == field.end())\n    return std::unexpected(VersionError::Unterminated);\n", ""),
    "build metadata unchecked": (
        "    if (!valid_identifiers(text.substr(plus + 1), true))\n      return std::unexpected(VersionError::Syntax);\n", ""),
}


# Block and line comments, so a call that is commented out does not count.
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)


def missing_calls(source: str) -> list[str]:
    code = COMMENTS.sub("", source)
    return [call.pattern for call in GLUE_CALLS if not call.search(code)]


def check_glue(root: Path) -> None:
    text = (root / "firmware/common/connectivity/src/ota_lan.cpp").read_text(encoding="utf-8")
    missing = missing_calls(text)
    if missing:
        raise SystemExit(f"ota_lan.cpp no longer calls the tested OTA helpers, {missing}")
    # Each call commented out, or deleted, must be reported.
    for call in GLUE_CALLS:
        found = call.search(text)
        assert found, call.pattern
        start, end = found.span()
        for replacement in (f"/* {found.group(0)} */", "// " + found.group(0).replace("\n", "\n// "), ""):
            assert call.pattern in missing_calls(text[:start] + replacement + text[end:]), call.pattern


def check_version_mutants(root: Path, directory: Path, base: list[str]) -> None:
    """Every version rule mutant compiles and fails the C++ test."""
    source = (root / "firmware/common/src/ota_transfer.cpp").read_text(encoding="utf-8")
    test_object = directory / "test.o"
    subprocess.run([*base, "-c", str(root / "tools/test_ota_transfer.cpp"), "-o", str(test_object)], check=True)
    for name, (old, new) in VERSION_MUTANTS.items():
        assert source.count(old) == 1, f"version mutant does not apply: {name}"
        mutant = directory / "ota_transfer.cpp"
        mutant.write_text(source.replace(old, new), encoding="utf-8")
        executable = directory / "mutant"
        subprocess.run([*base, str(mutant), str(test_object), "-o", str(executable)], check=True)
        result = subprocess.run([str(executable)], capture_output=True, text=True)
        if result.returncode == 0:
            raise SystemExit(f"version mutant survived the OTA test: {name}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    check_glue(root)
    with tempfile.TemporaryDirectory(prefix="os-ota-transfer-") as directory:
        executable = Path(directory) / "ota-transfer-test"
        command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
                   "-I", str(root / "firmware/common/src"),
                   str(root / "tools/test_ota_transfer.cpp"),
                   str(root / "firmware/common/src/ota_transfer.cpp"),
                   "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
        # Mutants build without sanitizers, a failed CHECK is enough.
        check_version_mutants(root, Path(directory), [
            "clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
            "-I", str(root / "firmware/common/src")])
    print("OTA begin size and slot cap, contiguous chunks, header chip and "
          "project match, version rule (Semantic Versioning order, downgrade "
          f"refused, {len(VERSION_MUTANTS)} mutants caught), "
          "SHA-256 before activate, abort on mismatch, "
          "ownership, staged image release, OTA_END progress, stale owner "
          "glue and STATE frame passed")


if __name__ == "__main__":
    main()
