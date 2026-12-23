#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc, checked by build.sh and host contract tests.
// It hashes raw bytes, so any edit to that file, comments and whitespace
// included, moves the digest and needs a new LIVE fixture and a phone release.
constexpr const char *kDictionarySha256 =
    "66a8ddb5c75809db24018273705fbe1a53899818fcebce878d7846e235c80fa6";
} // namespace contract
} // namespace telemetry
