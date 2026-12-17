#pragma once

// PM2.5 steps from the WHO global air quality guidelines of 2021, the 24 hour
// guideline of 15 µg/m³ and interim targets 4 to 1 at 25, 37.5, 50 and
// 75 µg/m³, table 0.1 of "WHO global air quality guidelines. Particulate
// matter (PM2.5 and PM10), ozone, nitrogen dioxide, sulfur dioxide and carbon
// monoxide", World Health Organization, 2021, ISBN 9789240034228.
// https://www.who.int/publications/i/item/9789240034228
// These are the steps of the who-2021-pm25 scale in the stac-opensensor scale
// registry (tools/stac_opensensor/registry/scales.json), which every board
// template copies into opensensor:scales and the app draws, so the panel and
// the app name the same step (decision 0003, open question 1). The bounds are
// for a 24 h mean (period P1D, the 99th percentile in the WHO table). The
// dashboard applies them to the live value as a guide and says so on the
// status page. The words are short forms of the scale labels, which are too
// wide for the hero pill.

#include "epaper_ui/strings.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace opensensor::ui {

enum class AirBand : std::uint8_t {
  Guideline,
  Target4,
  Target3,
  Target2,
  Target1,
  AboveTargets,
};

struct AirBandRow {
  float upper = 0.0F; // Inclusive upper bound in µg/m³ after rounding.
  AirBand band = AirBand::Guideline;
  Str word;
};

inline constexpr std::array<AirBandRow, 6> kPm25Bands{{
    {.upper = 15.0F, .band = AirBand::Guideline, .word = Str::BandGuideline},
    {.upper = 25.0F, .band = AirBand::Target4, .word = Str::BandTarget4},
    {.upper = 37.5F, .band = AirBand::Target3, .word = Str::BandTarget3},
    {.upper = 50.0F, .band = AirBand::Target2, .word = Str::BandTarget2},
    {.upper = 75.0F, .band = AirBand::Target1, .word = Str::BandTarget1},
    {.upper = INFINITY,
     .band = AirBand::AboveTargets,
     .word = Str::BandAboveTargets},
}};

// The row for a PM2.5 value. A value belongs to the first step whose upper
// bound it does not exceed, as in the app. Negative and NaN inputs never
// reach here, the caller only bands a Valid reading.
[[nodiscard]] inline const AirBandRow &pm25_band(float ugm3) {
  // Round to the one decimal the hero and LIVE show, so 15.04 that reads
  // 15.0 stays within the guideline. The multiply is in double, where a
  // float times 10 is exact, so 15.0499992 that the hero prints as 15.0 does
  // not round up to 15.05 first. Every bound is exact in binary.
  const double tenths = std::round(static_cast<double>(ugm3) * 10.0) / 10.0;
  const auto row = std::ranges::find_if(kPm25Bands, [&](const AirBandRow &b) {
    return tenths <= static_cast<double>(b.upper);
  });
  return row == kPm25Bands.end() ? kPm25Bands.back() : *row;
}

} // namespace opensensor::ui
