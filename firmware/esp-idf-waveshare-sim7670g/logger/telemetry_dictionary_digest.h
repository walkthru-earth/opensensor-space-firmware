#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "b872d333e2f680b18069dcb0c308d5595f62bf7146a4c7739317551f6ed0e5d8";
} // namespace contract
} // namespace telemetry
