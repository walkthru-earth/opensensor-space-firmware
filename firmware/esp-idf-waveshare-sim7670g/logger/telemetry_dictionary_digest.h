#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "c99e8c9551568c4e98dd47663b98cec4f3b25c856aa94b5d8dd878bd6a655d40";
} // namespace contract
} // namespace telemetry
