#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "158c62c61074d1d1cd48622792f693b94f24255b8c3ae8d52e5ac0f9ad923c63";
} // namespace contract
} // namespace telemetry
