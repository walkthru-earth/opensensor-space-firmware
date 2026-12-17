#pragma once

// The bounded JSON reader of the STAC builders, RFC 8259 with no heap. The
// Collection builder reads the template and owner values with it, and the
// Markdown renderer reads the Collection. Internal to this component.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace opensensor::stac::json_read {

inline constexpr std::size_t kNone = std::string_view::npos;
// Deepest nesting of one input value. A column member sits five levels down
// in the Collection, and json::Writer allows 32.
inline constexpr std::size_t kMaxDepth = 24;
// Deepest nesting of a whole document json::Writer wrote, such as a
// Collection, and of any value inside one that one_value() checked.
inline constexpr std::size_t kMaxDocumentDepth = 32;

constexpr bool blank(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
constexpr bool hex_digit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}
constexpr bool lower_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
inline std::size_t skip_blank(std::string_view t, std::size_t i) {
  while (i < t.size() && blank(t[i]))
    ++i;
  return i;
}

// Past the closing quote of the string that opens at t[i] (section 7).
inline std::size_t string_end(std::string_view t, std::size_t i) {
  if (i >= t.size() || t[i] != '"')
    return kNone;
  for (++i; i < t.size(); ++i) {
    if (static_cast<unsigned char>(t[i]) < 0x20)
      return kNone;
    if (t[i] == '"')
      return i + 1;
    if (t[i] != '\\')
      continue;
    if (++i == t.size())
      return kNone;
    switch (t[i]) {
    case '"':
    case '\\':
    case '/':
    case 'b':
    case 'f':
    case 'n':
    case 'r':
    case 't':
      break;
    case 'u':
      if (t.size() - i < 5 ||
          !std::ranges::all_of(t.substr(i + 1, 4), hex_digit))
        return kNone;
      i += 4;
      break;
    default:
      return kNone;
    }
  }
  return kNone;
}

inline std::size_t digits_end(std::string_view t, std::size_t i) {
  while (i < t.size() && t[i] >= '0' && t[i] <= '9')
    ++i;
  return i;
}

// Past the number that starts at t[i] (section 6).
inline std::size_t number_end(std::string_view t, std::size_t i) {
  if (i < t.size() && t[i] == '-')
    ++i;
  // At least one digit, and a leading zero stands alone.
  const auto integer = digits_end(t, i);
  if (integer == i || (integer - i > 1 && t.substr(i).starts_with('0')))
    return kNone;
  i = integer;
  if (i < t.size() && t[i] == '.') {
    const auto end = digits_end(t, i + 1);
    if (end == i + 1)
      return kNone;
    i = end;
  }
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    ++i;
    if (i < t.size() && (t[i] == '+' || t[i] == '-'))
      ++i;
    const auto end = digits_end(t, i);
    if (end == i)
      return kNone;
    i = end;
  }
  return i;
}

inline std::size_t scalar_end(std::string_view t, std::size_t i) {
  const auto literal = [&](std::string_view word) {
    return t.substr(i).starts_with(word) ? i + word.size() : kNone;
  };
  switch (t[i]) {
  case '"':
    return string_end(t, i);
  case 't':
    return literal("true");
  case 'f':
    return literal("false");
  case 'n':
    return literal("null");
  default:
    return number_end(t, i);
  }
}

// Past the one JSON value that starts at t[i], or kNone. Iterative, so a
// deep document costs no stack. A key with an escape is refused, so the key
// text between the quotes is the key and json::Writer::key() writes it back
// unchanged. Values keep their escapes.
inline std::size_t value_end(std::string_view t, std::size_t i,
                             std::size_t max_depth) {
  enum class Want : std::uint8_t {
    Value,
    ValueOrEnd,
    Key,
    KeyOrEnd,
    Colon,
    Next
  };
  std::uint32_t arrays = 0; // bit d is set when depth d is an array
  std::size_t depth = 0;
  Want want = Want::Value;
  while (true) {
    i = skip_blank(t, i);
    if (i >= t.size())
      return kNone;
    const char c = t[i];
    const bool in_array = depth != 0 && ((arrays >> (depth - 1)) & 1U) != 0;
    switch (want) {
    case Want::ValueOrEnd:
      if (c == ']')
        break;
      [[fallthrough]];
    case Want::Value:
      if (c == '{' || c == '[') {
        if (depth == max_depth)
          return kNone;
        if (c == '[')
          arrays |= 1U << depth;
        else
          arrays &= ~(1U << depth);
        ++depth;
        ++i;
        want = c == '[' ? Want::ValueOrEnd : Want::KeyOrEnd;
        continue;
      }
      i = scalar_end(t, i);
      if (i == kNone || depth == 0)
        return i;
      want = Want::Next;
      continue;
    case Want::KeyOrEnd:
      if (c == '}')
        break;
      [[fallthrough]];
    case Want::Key: {
      const auto end = string_end(t, i);
      if (end == kNone || t.substr(i, end - i).contains('\\'))
        return kNone;
      i = end;
      want = Want::Colon;
      continue;
    }
    case Want::Colon:
      if (c != ':')
        return kNone;
      ++i;
      want = Want::Value;
      continue;
    case Want::Next:
      if (c == ',') {
        ++i;
        want = in_array ? Want::Value : Want::Key;
        continue;
      }
      if (c != (in_array ? ']' : '}'))
        return kNone;
      break;
    }
    // The bracket that closes the innermost container.
    --depth;
    ++i;
    if (depth == 0)
      return i;
    want = Want::Next;
  }
}

// The value of text that holds exactly one JSON value, without the blanks
// around it. Empty when it is not one value.
inline std::string_view one_value(std::string_view text,
                                  std::size_t max_depth = kMaxDepth) {
  const auto start = skip_blank(text, 0);
  if (start >= text.size())
    return {};
  const auto end = value_end(text, start, max_depth);
  if (end == kNone || skip_blank(text, end) != text.size())
    return {};
  return text.substr(start, end - start);
}

// The text of a string value with no escapes, which is then the string
// itself. Template names and ids never need an escape.
inline std::optional<std::string_view> plain_string(std::string_view value) {
  if (value.size() < 2 || value.front() != '"' ||
      value.find('\\') != std::string_view::npos)
    return std::nullopt;
  return value.substr(1, value.size() - 2);
}

struct Member {
  std::string_view key; // the text between the quotes
  std::string_view value;
};

// The members of an object or the elements of an array that one_value()
// already checked, so a step never meets bad JSON.
class Walk {
public:
  explicit Walk(std::string_view container)
      : text_(container), object_(container.starts_with('{')) {}
  std::optional<Member> next() {
    auto i = skip_blank(text_, at_);
    if (i < text_.size() && text_[i] == ',')
      i = skip_blank(text_, i + 1);
    if (i >= text_.size() || text_[i] == '}' || text_[i] == ']')
      return std::nullopt;
    Member member{};
    if (object_) {
      const auto key_end = string_end(text_, i);
      if (key_end == kNone)
        return std::nullopt;
      member.key = text_.substr(i + 1, key_end - i - 2);
      i = skip_blank(text_, skip_blank(text_, key_end) + 1);
    }
    const auto end = value_end(text_, i, kMaxDocumentDepth);
    if (end == kNone)
      return std::nullopt;
    member.value = text_.substr(i, end - i);
    at_ = end;
    return member;
  }

private:
  std::string_view text_;
  bool object_;
  std::size_t at_ = 1;
};

// The last member named `key`, as JSON.parse keeps it.
inline std::optional<std::string_view> member(std::string_view object,
                                              std::string_view key) {
  std::optional<std::string_view> found;
  for (Walk walk(object); const auto m = walk.next();) {
    if (m->key == key)
      found = m->value;
  }
  return found;
}

inline bool is_object(std::string_view value) { return value.starts_with('{'); }
inline bool is_array(std::string_view value) { return value.starts_with('['); }
inline bool non_empty_array(std::string_view value) {
  return is_array(value) && Walk(value).next().has_value();
}

// True when no object in a checked JSON value names one key twice.
// JSON.parse keeps the last of two equal keys, while copy() would write both.
// Keys hold no escape (value_end()), so equal text is an equal key.
inline bool unique_keys(std::string_view value) {
  bool inside = false;
  bool escaped = false;
  for (std::size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    if (inside) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        inside = false;
      continue;
    }
    if (c == '"') {
      inside = true;
      continue;
    }
    if (c != '{')
      continue;
    const auto end = value_end(value, i, kMaxDocumentDepth);
    if (end == kNone)
      return false;
    const auto object = value.substr(i, end - i);
    std::size_t index = 0;
    for (Walk outer(object); const auto a = outer.next(); ++index) {
      Walk inner(object);
      for (std::size_t k = 0; k < index; ++k) {
        const auto b = inner.next();
        if (b && b->key == a->key)
          return false;
      }
    }
  }
  return true;
}

// A JSON number whose text is the one JavaScript String(n) gives, so the
// description fallback quotes it as canonical.mjs does. No sign, exponent or
// trailing zero in a fraction, and at most 15 digits, where the text and the
// double agree.
inline bool js_number_text(std::string_view text) {
  if (text.empty() || number_end(text, 0) != text.size() || text.size() > 16 ||
      text.front() == '-' || text.find_first_of("eE") != std::string_view::npos)
    return false;
  return !text.contains('.') || text.back() != '0';
}

} // namespace opensensor::stac::json_read
