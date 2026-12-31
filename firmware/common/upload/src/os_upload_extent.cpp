#include "os_upload_extent.h"

#include "os_upload_text.h"

#include <utc_clock.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace opensensor::upload {
namespace {

constexpr std::uint8_t kSeenBbox = 1;
constexpr std::uint8_t kSeenStart = 2;
constexpr std::uint8_t kSeenEnd = 4;

bool literal_char(char c) {
  return text::is_alnum(c) || c == '+' || c == '-' || c == '.';
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::int64_t digits(std::string_view text, std::size_t at, std::size_t n) {
  return text::parse_digits(text.substr(at, n));
}

} // namespace

std::expected<std::int64_t, ExtentError> parse_item_time(std::string_view t) {
  constexpr auto bad = std::unexpected(ExtentError::BadValue);
  if (t.size() < 20 || t.size() > 27 || t[4] != '-' || t[7] != '-' ||
      t[10] != 'T' || t[13] != ':' || t[16] != ':' || t.back() != 'Z')
    return bad;
  const std::int64_t year = digits(t, 0, 4);
  const std::int64_t month = digits(t, 5, 2);
  const std::int64_t day = digits(t, 8, 2);
  const std::int64_t hour = digits(t, 11, 2);
  const std::int64_t minute = digits(t, 14, 2);
  const std::int64_t second = digits(t, 17, 2);
  if (year < 1970 || year > 2099 || month < 1 || month > 12 || day < 1 ||
      hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 ||
      second > 59)
    return bad;
  const std::int64_t days =
      utc::days_from_civil(static_cast<int>(year), static_cast<unsigned>(month),
                           static_cast<unsigned>(day));
  // A day past the end of its month rolls over, so refuse it.
  const text::Civil back = text::civil_from_days(days);
  if (back.day != day || back.month != month)
    return bad;
  std::int64_t micros = 0;
  const std::string_view rest = t.substr(19, t.size() - 20);
  if (!rest.empty()) {
    if (rest.size() < 2 || rest.front() != '.')
      return bad;
    const std::string_view fraction = rest.substr(1);
    const std::int64_t value = text::parse_digits(fraction);
    if (value < 0)
      return bad;
    micros = value;
    for (std::size_t i = fraction.size(); i < 6; ++i)
      micros *= 10;
  }
  return ((days * 24 + hour) * 60 + minute) * 60'000'000 + second * 1'000'000 +
         micros;
}

void ExtentScan::fail(ExtentError error) {
  if (!failed_) {
    failed_ = true;
    error_ = error;
  }
}

void ExtentScan::feed(std::span<const std::uint8_t> chunk) {
  for (const std::uint8_t b : chunk) {
    if (failed_)
      return;
    byte(static_cast<char>(b));
  }
}

void ExtentScan::open(bool object) {
  if (done_ || (depth_ == 0 && !object) || (depth_ > 0 && expect_key_)) {
    fail(ExtentError::Malformed);
    return;
  }
  if (depth_ == 1 && !object && key1_ == Key::Bbox) {
    if ((seen_ & kSeenBbox) != 0) {
      fail(ExtentError::Missing);
      return;
    }
    seen_ |= kSeenBbox;
    numbers_ = 0;
  }
  if (depth_ < kMaxDepth) {
    if (object)
      objects_ |= 1U << depth_;
    else
      objects_ &= ~(1U << depth_);
  } else {
    // Deeper levels never hold a field the extent needs. Their kind is not
    // tracked, so a brace mismatch there is not caught.
  }
  if (depth_ == 1)
    key2_ = Key::Other;
  ++depth_;
  expect_key_ = object;
}

void ExtentScan::close(bool object) {
  if (depth_ == 0 || done_) {
    fail(ExtentError::Malformed);
    return;
  }
  const std::size_t level = depth_ - 1;
  if (level < kMaxDepth && (((objects_ >> level) & 1U) != 0) != object) {
    fail(ExtentError::Malformed);
    return;
  }
  if (level == 1 && !object && key1_ == Key::Bbox && numbers_ != 4) {
    fail(ExtentError::BadValue);
    return;
  }
  --depth_;
  expect_key_ = false;
  if (depth_ == 0)
    done_ = true;
}

void ExtentScan::token_text(std::string_view text, bool quoted) {
  if (depth_ == 0 || done_) {
    fail(ExtentError::Malformed);
    return;
  }
  const std::size_t level = depth_ - 1;
  const bool in_object = level < kMaxDepth && ((objects_ >> level) & 1U) != 0;
  if (in_object && expect_key_) {
    if (!quoted) {
      fail(ExtentError::Malformed);
      return;
    }
    expect_key_ = false;
    Key key = Key::Other;
    if (level == 0) {
      if (text == "bbox")
        key = Key::Bbox;
      else if (text == "properties")
        key = Key::Properties;
      key1_ = key;
    } else if (level == 1 && key1_ == Key::Properties) {
      if (text == "start_datetime")
        key = Key::Start;
      else if (text == "end_datetime")
        key = Key::End;
      else if (text == "opensensor:mobility")
        key = Key::Mobility;
      key2_ = key;
    }
    return;
  }
  if (in_object && level == 1 && key1_ == Key::Properties &&
      (key2_ == Key::Start || key2_ == Key::End)) {
    const std::uint8_t bit = key2_ == Key::Start ? kSeenStart : kSeenEnd;
    if ((seen_ & bit) != 0) {
      fail(ExtentError::Missing);
      return;
    }
    seen_ |= bit;
    const auto time = quoted && !text_long_
                          ? parse_item_time(text)
                          : std::expected<std::int64_t, ExtentError>(
                                std::unexpected(ExtentError::BadValue));
    if (!time) {
      fail(ExtentError::BadValue);
      return;
    }
    (key2_ == Key::Start ? extent_.start_us : extent_.end_us) = *time;
    key2_ = Key::Other;
    return;
  }
  if (in_object && level == 1 && key1_ == Key::Properties &&
      key2_ == Key::Mobility) {
    if (quoted && !text_long_ && text == "moving")
      mobility_ = ItemMobility::Moving;
    else if (quoted && !text_long_ && text == "fixed")
      mobility_ = ItemMobility::Fixed;
    key2_ = Key::Other;
    return;
  }
  if (!in_object && level == 1 && key1_ == Key::Bbox) {
    if (quoted || text_long_ || numbers_ >= 4) {
      fail(ExtentError::BadValue);
      return;
    }
    std::array<char, kMaxText + 1> number{};
    std::copy(text.begin(), text.end(), number.begin());
    char *end = nullptr;
    const double value = std::strtod(number.data(), &end);
    if (end != number.data() + text.size() || !std::isfinite(value)) {
      fail(ExtentError::BadValue);
      return;
    }
    extent_.bbox[numbers_++] = value;
  }
}

void ExtentScan::byte(char c) {
  if (in_string_) {
    if (escape_) {
      escape_ = false;
      // An escaped byte is never part of a time or a number.
      text_long_ = true;
      return;
    }
    if (c == '\\') {
      escape_ = true;
      return;
    }
    if (c == '"') {
      in_string_ = false;
      token_text({text_.data(), text_size_}, true);
      return;
    }
    if (text_size_ < text_.size())
      text_[text_size_++] = c;
    else
      text_long_ = true;
    return;
  }
  if (in_literal_) {
    if (literal_char(c)) {
      if (text_size_ < text_.size())
        text_[text_size_++] = c;
      else
        text_long_ = true;
      return;
    }
    in_literal_ = false;
    token_text({text_.data(), text_size_}, false);
    if (failed_)
      return;
  }
  if (space(c))
    return;
  text_size_ = 0;
  text_long_ = false;
  switch (c) {
  case '"':
    in_string_ = true;
    return;
  case '{':
    open(true);
    return;
  case '[':
    open(false);
    return;
  case '}':
    close(true);
    return;
  case ']':
    close(false);
    return;
  case ':':
    return;
  case ',':
    if (depth_ > 0 && depth_ - 1 < kMaxDepth &&
        ((objects_ >> (depth_ - 1)) & 1U) != 0)
      expect_key_ = true;
    return;
  default:
    if (text::is_digit(c) || c == '-' || c == 't' || c == 'f' || c == 'n') {
      in_literal_ = true;
      text_[text_size_++] = c;
      return;
    }
    fail(ExtentError::Malformed);
  }
}

std::expected<ItemExtent, ExtentError> ExtentScan::finish() {
  if (in_literal_) {
    in_literal_ = false;
    token_text({text_.data(), text_size_}, false);
  }
  if (failed_)
    return std::unexpected(error_);
  if (!done_ || in_string_)
    return std::unexpected(ExtentError::Malformed);
  if (seen_ != (kSeenBbox | kSeenStart | kSeenEnd))
    return std::unexpected(ExtentError::Missing);
  const auto &b = extent_.bbox;
  // West may exceed east for a box across the antimeridian (STAC).
  if (extent_.end_us < extent_.start_us || b[0] < -180 || b[0] > 180 ||
      b[2] < -180 || b[2] > 180 || b[1] < -90 || b[1] > 90 || b[3] < -90 ||
      b[3] > 90 || b[1] > b[3])
    return std::unexpected(ExtentError::BadValue);
  return extent_;
}

} // namespace opensensor::upload
