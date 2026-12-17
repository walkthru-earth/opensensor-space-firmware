#pragma once

namespace telemetry {
namespace contract {
// SHA-256 of telemetry_fields.inc; build and host tests verify exact bytes.
constexpr const char *kDictionarySha256 =
    "c0d0e077186369e6bb68ec598748a538f3d781012cb101ff1d73423ebdd19243";
} // namespace contract
} // namespace telemetry
