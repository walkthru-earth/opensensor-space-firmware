#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

// The name of a dated data file, without its extension. Decision record 0007
// and stac-opensensor PROFILE.md "File names" own the rule.
//
//   data_1300      the 15 minute UTC slot that starts at 13:00
//   data_1300_02   a further file of that slot, 02 to 99
//
// Every reader of a file name goes through parse(), so the logger, LIST, the
// Item, the uploader and the chart restore cannot disagree. Any other name in
// a day folder is not a data file of this firmware. It is left alone.
namespace opensensor::data_name {

inline constexpr std::uint32_t kSlotSeconds = 900;
inline constexpr std::uint32_t kSlotMinutes = kSlotSeconds / 60;
inline constexpr std::uint8_t kMaxNumber = 99;
// A board that cannot prove which numbers of a slot are used takes a random
// free one of these. The rest up to kMaxNumber is for the files after it.
inline constexpr std::uint8_t kRandomFirst = 10;
inline constexpr std::uint8_t kRandomLast = 89;
inline constexpr std::string_view kPrefix = "data_";

struct Name {
  // UTC minute of the day HHMM stands for.
  std::uint16_t minute = 0;
  // 1 for data_HHMM, 2 to 99 for a further file.
  std::uint8_t number = 1;
};

namespace detail {
constexpr bool digits(std::string_view text) {
  return !text.empty() &&
         std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}
constexpr unsigned two(std::string_view text) {
  return static_cast<unsigned>(text[0] - '0') * 10 +
         static_cast<unsigned>(text[1] - '0');
}
} // namespace detail

// The parts of a dated name without its extension, nullopt for any other text.
[[nodiscard]] constexpr std::optional<Name> parse(std::string_view stem) {
  if (!stem.starts_with(kPrefix))
    return std::nullopt;
  const auto rest = stem.substr(kPrefix.size());
  if ((rest.size() != 4 && rest.size() != 7) ||
      !detail::digits(rest.substr(0, 4)))
    return std::nullopt;
  const unsigned hour = detail::two(rest), minute = detail::two(rest.substr(2));
  if (hour > 23 || minute > 59 || minute % kSlotMinutes != 0)
    return std::nullopt;
  Name name;
  name.minute = static_cast<std::uint16_t>(hour * 60 + minute);
  if (rest.size() == 4)
    return name;
  if (rest[4] != '_' || !detail::digits(rest.substr(5)))
    return std::nullopt;
  name.number = static_cast<std::uint8_t>(detail::two(rest.substr(5)));
  if (name.number < 2)
    return std::nullopt;
  return name;
}

} // namespace opensensor::data_name
