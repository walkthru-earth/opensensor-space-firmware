#pragma once

// The extent of one File Item sidecar, read while the upload task hashes it
// (#145). The ledger line of the sidecar keeps it, and the storage worker
// folds it into the NVS extent summary, so the Thing Collection extent never
// shrinks when a card is swapped. Streams the Item in chunks of any size with
// fixed memory, because a sidecar can be far larger than any buffer
// (sync::kMaxSidecarBytes).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

// start_datetime and end_datetime as int64 microseconds since the epoch and
// the bbox west, south, east, north. Compared as numbers, never as text.
struct ItemExtent {
  std::int64_t start_us = 0;
  std::int64_t end_us = 0;
  std::array<double, 4> bbox{};
};

// `opensensor:mobility` of the Item, the same word as in the footer of its
// file.
enum class ItemMobility : std::uint8_t { Fixed, Moving };

enum class [[nodiscard]] ExtentError : std::uint8_t {
  // Not one JSON object, or a token the Item writer never makes.
  Malformed,
  // bbox, start_datetime or end_datetime is missing, or named twice.
  Missing,
  // A time that is not "YYYY-MM-DDTHH:MM:SS[.f]Z" from 1970 to 2099, an
  // end before its start, or a bbox that is not four finite numbers on the
  // globe with south <= north. West may exceed east across the antimeridian.
  BadValue,
};

// "YYYY-MM-DDTHH:MM:SS[.ffffff]Z", 0 to 6 fraction digits, the form
// stac::rfc3339 writes, to microseconds. 1970 to 2099.
[[nodiscard]] std::expected<std::int64_t, ExtentError>
parse_item_time(std::string_view text);

class ExtentScan {
public:
  void feed(std::span<const std::uint8_t> chunk);
  // Call once at the end of the body.
  [[nodiscard]] std::expected<ItemExtent, ExtentError> finish();
  // Empty when the Item does not say it, or says a word that is not one of the
  // two. That is no ExtentError.
  [[nodiscard]] std::optional<ItemMobility> mobility() const {
    return mobility_;
  }

private:
  static constexpr std::size_t kMaxDepth = 16;
  static constexpr std::size_t kMaxText = 40;

  enum class Key : std::uint8_t {
    Other,
    Bbox,
    Properties,
    Start,
    End,
    Mobility,
  };

  void byte(char c);
  void token_text(std::string_view text, bool quoted);
  void open(bool object);
  void close(bool object);
  void fail(ExtentError error);

  // Container kinds, bit i set when level i is an object.
  std::uint32_t objects_ = 0;
  std::size_t depth_ = 0;
  bool expect_key_ = false;
  Key key1_ = Key::Other;
  Key key2_ = Key::Other;
  bool in_string_ = false;
  bool escape_ = false;
  bool in_literal_ = false;
  bool done_ = false;
  std::array<char, kMaxText> text_{};
  std::size_t text_size_ = 0;
  bool text_long_ = false;

  std::uint8_t seen_ = 0;
  std::uint8_t numbers_ = 0;
  std::optional<ItemMobility> mobility_{};
  ItemExtent extent_{};
  bool failed_ = false;
  ExtentError error_ = ExtentError::Malformed;
};

} // namespace opensensor::upload
