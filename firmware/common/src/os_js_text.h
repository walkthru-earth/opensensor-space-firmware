#pragma once

// The ECMAScript text rules the board shares with stac-opensensor
// canonical.mjs. The Thing Collection builder (stac/) and the upload gate and
// up.commit check (upload/) both ask same_provider_name() whether the host
// provider is the owner, so the page 11 collection reason, the up.source_url
// refusal and the Collection's via link follow one rule (#287). The upload
// component does not depend on stac, so the rule lives here. Pure, no heap.

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

namespace opensensor::js {

// One UTF-8 code point and its length, read at t[i]. The caller keeps
// i < t.size(). A byte that starts no valid sequence, or a sequence cut by
// the end of t, is its own code point U+FFFD, which is never a space.
// decode() is lenient. It accepts overlong forms and surrogates, so E0 80 A0
// reads as U+0020 and counts as a space. That is safe for today's callers.
// owner.provider and up.host_name are stored only after check_text() in
// runtime/src/device_config.cpp refuses overlong forms, surrogates and C0
// controls, both at most 64 bytes, and the Collection builder gets those
// same stored names. A caller with unchecked bytes must check them first.
struct CodePoint {
  char32_t value;
  std::size_t size;
};

constexpr CodePoint decode(std::string_view t, std::size_t i) {
  const auto byte = [&](std::size_t k) {
    return static_cast<unsigned char>(t[i + k]);
  };
  const unsigned lead = byte(0);
  const auto tail = [&](std::size_t count, char32_t value) -> CodePoint {
    if (t.size() - i <= count)
      return {.value = 0xFFFD, .size = 1};
    for (std::size_t k = 1; k <= count; ++k) {
      if ((byte(k) & 0xC0U) != 0x80U)
        return {.value = 0xFFFD, .size = 1};
      value = (value << 6) | (byte(k) & 0x3FU);
    }
    return {.value = value, .size = count + 1};
  };
  if (lead < 0x80)
    return {.value = lead, .size = 1};
  if (lead >= 0xC2 && lead <= 0xDF)
    return tail(1, lead & 0x1FU);
  if (lead >= 0xE0 && lead <= 0xEF)
    return tail(2, lead & 0x0FU);
  if (lead >= 0xF0 && lead <= 0xF4)
    return tail(3, lead & 0x07U);
  return {.value = 0xFFFD, .size = 1};
}

namespace detail {
// A name cut inside a three byte sequence, with no byte after it, so a
// decode() that reads past the end is no constant expression and the build
// fails (#288 review).
inline constexpr std::array<char, 3> kCutName = {'a', '\xE3', '\x80'};
} // namespace detail
static_assert(
    decode({detail::kCutName.data(), detail::kCutName.size()}, 1).value ==
        0xFFFD &&
    decode({detail::kCutName.data(), detail::kCutName.size()}, 1).size == 1);

// ECMAScript WhiteSpace and LineTerminator, what String.prototype.trim()
// drops and what \s matches. Unicode 15 Zs plus TAB, VT, FF, ZWNBSP, LF, CR,
// LS and PS. U+180E has been Cf since Unicode 6.3, so it is no space.
constexpr bool is_space(char32_t c) {
  switch (c) {
  case 0x09:
  case 0x0A:
  case 0x0B:
  case 0x0C:
  case 0x0D:
  case 0x20:
  case 0xA0:
  case 0x1680:
  case 0x2028:
  case 0x2029:
  case 0x202F:
  case 0x205F:
  case 0x3000:
  case 0xFEFF:
    return true;
  default:
    return c >= 0x2000 && c <= 0x200A;
  }
}

// text.trim() in JavaScript.
constexpr std::string_view trim(std::string_view text) {
  std::size_t first = text.size();
  std::size_t last = 0;
  for (std::size_t i = 0; i < text.size();) {
    const auto point = decode(text, i);
    if (!is_space(point.value)) {
      first = std::min(first, i);
      last = i + point.size;
    }
    i += point.size;
  }
  return first < last ? text.substr(first, last - first) : std::string_view{};
}
static_assert(trim({detail::kCutName.data(), detail::kCutName.size()}).size() ==
              detail::kCutName.size());

// canonical.mjs nameKey equality, both names trimmed as JavaScript trims
// and ASCII letters case folded. Bytes past ASCII must match exactly, where
// JavaScript toLowerCase() would also fold letters such as U+00C9 and
// U+00E9. Such a host and producer pair is then a mirror here and not in
// canonical.mjs, so a board asks for a source_url it does not strictly need.
constexpr bool same_provider_name(std::string_view a, std::string_view b) {
  a = trim(a);
  b = trim(b);
  const auto fold = [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  };
  return a.size() == b.size() && std::ranges::equal(a, b, {}, fold, fold);
}

} // namespace opensensor::js
