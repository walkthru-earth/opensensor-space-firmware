#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c";
} // namespace contract
} // namespace telemetry
