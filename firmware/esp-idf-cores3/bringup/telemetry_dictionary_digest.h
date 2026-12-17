#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc, checked by build.sh and host contract tests.
// It hashes raw bytes, so any edit to that file, comments and whitespace
// included, moves the digest and needs a new LIVE fixture and a phone release.
constexpr const char *kDictionarySha256 =
    "336d7e6c887e32ec5f6c8daf707883a3da584868dae01a9ce310f8745fe50309";
} // namespace contract
} // namespace telemetry
