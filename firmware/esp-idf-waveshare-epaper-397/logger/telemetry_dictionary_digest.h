#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "ebe7a1c200fb2e94d94df6dd6bb1bde8a6633fa6efe34b48e2d833de8bb727db";
} // namespace contract
} // namespace telemetry
