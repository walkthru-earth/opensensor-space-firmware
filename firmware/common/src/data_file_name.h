#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

// The two forms of a dated data file name, without its extension. Decision
// record 0007 and stac-opensensor PROFILE.md "File names" own the rule.
//
//   data_1300, data_1300_02            slot name, the 15 minute UTC slot and
//                                      the number of a further file, 02 to 99
//   data_1300_<boot>_<first>-<last>-<n> boot name, what every board wrote
//                                      before, and still writes when it cannot
//                                      prove that a slot name is free
//
// Every reader of a file name goes through parse(), so the logger, LIST, the
// Item, the uploader and the chart restore cannot disagree.
namespace opensensor::data_name {

inline constexpr std::uint32_t kSlotSeconds = 900;
inline constexpr std::uint32_t kSlotMinutes = kSlotSeconds / 60;
inline constexpr std::uint8_t kMaxNumber = 99;
inline constexpr std::string_view kPrefix = "data_";

enum class Form : std::uint8_t { Slot, Boot };

struct Name {
  Form form = Form::Slot;
  // UTC minute of the day HHMM stands for.
  std::uint16_t minute = 0;
  // 1 for data_HHMM, 2 to 99 for a further file, 0 for a boot name.
  std::uint8_t number = 0;
  // Boot names only, views into the text: 32 hex digits, then the first and
  // last row sequence and the file counter as decimal digits.
  std::string_view boot{};
  std::string_view first{};
  std::string_view last{};
  std::string_view counter{};
};

namespace detail {
constexpr bool digits(std::string_view text) {
  return !text.empty() &&
         std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}
constexpr bool hex(std::string_view text) {
  return std::ranges::all_of(text, [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}
constexpr unsigned two(std::string_view text) {
  return static_cast<unsigned>(text[0] - '0') * 10 +
         static_cast<unsigned>(text[1] - '0');
}
// Takes "<digits><end>" off the front of rest and returns the digits, empty
// when they are not there.
constexpr std::string_view take_number(std::string_view &rest, char end) {
  const auto at = rest.find(end);
  if (at == std::string_view::npos || !digits(rest.substr(0, at)))
    return {};
  const auto number = rest.substr(0, at);
  rest.remove_prefix(at + 1);
  return number;
}
} // namespace detail

// The parts of a dated name without its extension, nullopt for any other
// text. An open boot name `data_HHMM_<boot>_<first>-<n>.partial` is not a
// finished name and gives nullopt too.
[[nodiscard]] constexpr std::optional<Name> parse(std::string_view stem) {
  if (!stem.starts_with(kPrefix))
    return std::nullopt;
  auto rest = stem.substr(kPrefix.size());
  if (rest.size() < 4 || !detail::digits(rest.substr(0, 4)))
    return std::nullopt;
  const unsigned hour = detail::two(rest), minute = detail::two(rest.substr(2));
  if (hour > 23 || minute > 59)
    return std::nullopt;
  Name name;
  name.minute = static_cast<std::uint16_t>(hour * 60 + minute);
  rest.remove_prefix(4);
  if (rest.size() <= 3) {
    if (minute % kSlotMinutes != 0)
      return std::nullopt;
    name.number = 1;
    if (rest.empty())
      return name;
    if (rest.size() != 3 || rest[0] != '_' || !detail::digits(rest.substr(1)))
      return std::nullopt;
    name.number = static_cast<std::uint8_t>(detail::two(rest.substr(1)));
    if (name.number < 2)
      return std::nullopt;
    return name;
  }
  if (rest.size() < 1 + 32 + 1 || rest[0] != '_' || rest[33] != '_' ||
      !detail::hex(rest.substr(1, 32)))
    return std::nullopt;
  name.form = Form::Boot;
  name.boot = rest.substr(1, 32);
  rest.remove_prefix(34);
  name.first = detail::take_number(rest, '-');
  name.last = detail::take_number(rest, '-');
  name.counter = rest;
  if (name.first.empty() || name.last.empty() || !detail::digits(rest))
    return std::nullopt;
  return name;
}

[[nodiscard]] constexpr bool is_slot(std::string_view stem) {
  const auto name = parse(stem);
  return name && name->form == Form::Slot;
}

} // namespace opensensor::data_name
