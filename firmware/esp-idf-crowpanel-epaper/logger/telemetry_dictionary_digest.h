#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "4d346d345f8035bdf6e51f88e28e182223ef916e125bb33f7febc8e03907ed12";
} // namespace contract
} // namespace telemetry
