#pragma once

#include "data_file_name.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor {
namespace sync {
inline void put_u16(std::uint8_t *out, std::uint16_t value) {
  out[0] = value & 0xff;
  out[1] = value >> 8;
}
inline void put_u32(std::uint8_t *out, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out[i] = (value >> (8 * i)) & 0xff;
}
inline void put_i64(std::uint8_t *out, std::int64_t value) {
  const auto bits = static_cast<std::uint64_t>(value);
  for (unsigned i = 0; i < 8; ++i)
    out[i] = (bits >> (8 * i)) & 0xff;
}
inline std::uint16_t get_u16(const std::uint8_t *in) {
  return static_cast<std::uint16_t>(in[0] | (in[1] << 8));
}
inline std::uint32_t get_u32(const std::uint8_t *in) {
  return std::uint32_t(in[0]) | (std::uint32_t(in[1]) << 8) |
         (std::uint32_t(in[2]) << 16) | (std::uint32_t(in[3]) << 24);
}
inline std::int64_t get_i64(const std::uint8_t *in) {
  std::uint64_t bits = 0;
  for (unsigned i = 0; i < 8; ++i)
    bits |= std::uint64_t(in[i]) << (8 * i);
  return static_cast<std::int64_t>(bits);
}

// Relative finalized-file names accepted by the sync protocol. Mount roots
// and legacy routing belong to the archive owner, not this validator.
inline bool safe_parquet_name(const char *name, std::size_t max_length = 384) {
  if (!name)
    return false;
  const std::size_t length = std::strlen(name);
  if (length < 9 || length > max_length || name[0] == '/' ||
      std::strcmp(name + length - 8, ".parquet") != 0)
    return false;
  for (std::size_t i = 0; i < length; ++i)
    if (!((name[i] >= '0' && name[i] <= '9') ||
          (name[i] >= 'a' && name[i] <= 'z') || name[i] == '-' ||
          name[i] == '.' || name[i] == '_' || name[i] == '=' || name[i] == '/'))
      return false;
  return std::strstr(name, "..") == nullptr &&
         std::strstr(name, "//") == nullptr;
}

namespace detail {
constexpr bool decimal(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) {
    return c >= '0' && c <= '9';
  });
}

// Takes "<key><count digits>/" off the front of rest.
constexpr bool take_field(std::string_view &rest, std::string_view key,
                          std::size_t count) {
  if (!rest.starts_with(key) || rest.size() < key.size() + count + 1 ||
      !decimal(rest.substr(key.size(), count)) ||
      rest[key.size() + count] != '/')
    return false;
  rest.remove_prefix(key.size() + count + 1);
  return true;
}
} // namespace detail

namespace detail {
// thing=<id>/year=YYYY/month=MM/day=DD/data_HHMM[_NN], without the suffix.
constexpr bool dated_stem(std::string_view stem) {
  constexpr std::string_view kThing = "thing=";
  if (!stem.starts_with(kThing))
    return false;
  auto rest = stem.substr(kThing.size());
  const auto slash = rest.find('/');
  if (slash == 0 || slash == std::string_view::npos)
    return false;
  rest.remove_prefix(slash + 1);
  return take_field(rest, "year=", 4) && take_field(rest, "month=", 2) &&
         take_field(rest, "day=", 2) && data_name::parse(rest).has_value();
}
} // namespace detail

inline constexpr std::string_view kParquetSuffix = ".parquet";
inline constexpr std::string_view kSidecarSuffix = ".json";

// The shape of a dated finalized name, the only kind with a STAC sidecar:
// thing=<id>/year=YYYY/month=MM/day=DD/data_HHMM[_NN].parquet. The file part
// is data_name::parse(). Any other name in a day folder, and every name in
// another folder, is never dated. The charset and traversal rules are
// safe_parquet_name's, see dated_parquet_name.
constexpr bool dated_parquet_shape(std::string_view name) {
  return name.ends_with(kParquetSuffix) &&
         detail::dated_stem(
             name.substr(0, name.size() - kParquetSuffix.size()));
}
// The same with ".json", the STAC sidecar of that file.
constexpr bool dated_sidecar_shape(std::string_view name) {
  return name.ends_with(kSidecarSuffix) &&
         detail::dated_stem(
             name.substr(0, name.size() - kSidecarSuffix.size()));
}

[[nodiscard]] inline bool dated_parquet_name(const char *name) {
  return safe_parquet_name(name) && dated_parquet_shape(name);
}

// The Parquet names LIST, OPEN and the serial get take: a dated name, or a
// dated name below "flash-conflict/", where copy back keeps a flash file whose
// name the card holds with other bytes. Every other file stays unlisted.
inline constexpr std::string_view kConflictFolder = "flash-conflict/";
[[nodiscard]] inline bool archive_parquet_name(const char *name) {
  if (!safe_parquet_name(name))
    return false;
  std::string_view dated{name};
  if (dated.starts_with(kConflictFolder))
    dated.remove_prefix(kConflictFolder.size());
  return dated_parquet_shape(dated);
}

// The STAC sidecar of a dated finalized Parquet file is "<stem>.json" beside
// "<stem>.parquet" (#142). LIST and OPEN serve it next to its Parquet (#143).
// The largest sidecar the logger writes, stac::kMaxItemBytes. A copy keeps
// this header free of the STAC component. os_logger.cpp and
// tools/test_stac_item.cpp check that the two agree.
inline constexpr std::uint32_t kMaxSidecarBytes = 435024;
// "{}", the smallest object.
inline constexpr std::uint32_t kMinSidecarBytes = 2;

enum class [[nodiscard]] SidecarNameError : std::uint8_t {
  NotSidecar, // not the sidecar of a dated finalized Parquet name
  TooLong,    // out cannot hold the name and its NUL
};

namespace detail {
inline std::expected<std::size_t, SidecarNameError>
swap_suffix(std::string_view name, std::string_view from, std::string_view to,
            std::span<char> out) {
  name.remove_suffix(from.size());
  const std::size_t length = name.size() + to.size();
  if (length >= out.size())
    return std::unexpected(SidecarNameError::TooLong);
  std::memcpy(out.data(), name.data(), name.size());
  std::memcpy(out.data() + name.size(), to.data(), to.size());
  out[length] = '\0';
  return length;
}
} // namespace detail

// Writes "<stem>.json" for a dated Parquet name into out, NUL terminated, and
// returns its length.
[[nodiscard]] inline std::expected<std::size_t, SidecarNameError>
parquet_sidecar_name(const char *parquet, std::span<char> out) {
  if (!dated_parquet_name(parquet))
    return std::unexpected(SidecarNameError::NotSidecar);
  return detail::swap_suffix(parquet, kParquetSuffix, kSidecarSuffix, out);
}

// Writes "<stem>.parquet" for a sidecar name into out, NUL terminated, and
// returns its length. Only "<stem>.json" whose "<stem>.parquet" is a dated
// finalized name passes, so never a ".json.partial", an unsynced, conflict,
// quarantine or legacy name, nor a traversal.
[[nodiscard]] inline std::expected<std::size_t, SidecarNameError>
sidecar_parquet_name(const char *sidecar, std::span<char> out,
                     std::size_t max_length = 384) {
  if (!sidecar)
    return std::unexpected(SidecarNameError::NotSidecar);
  const std::string_view name{sidecar};
  if (!name.ends_with(kSidecarSuffix) || name.size() <= kSidecarSuffix.size() ||
      name.size() - kSidecarSuffix.size() + kParquetSuffix.size() > max_length)
    return std::unexpected(SidecarNameError::NotSidecar);
  const auto length =
      detail::swap_suffix(name, kSidecarSuffix, kParquetSuffix, out);
  if (!length)
    return length;
  if (!safe_parquet_name(out.data(), max_length) ||
      !dated_parquet_shape({out.data(), *length}))
    return std::unexpected(SidecarNameError::NotSidecar);
  return length;
}

[[nodiscard]] inline bool safe_sidecar_name(const char *name) {
  char parquet[385];
  return sidecar_parquet_name(name, parquet).has_value();
}

// Structural completion of a sidecar, the counterpart of parquet_complete.
// The writer streams one canonical JSON object, "{" first and "}" last with
// no whitespace around it (tools/test_stac_item.cpp pins that), and renames
// it into place only once it is whole.
[[nodiscard]] constexpr bool
sidecar_complete(std::uint64_t size, std::uint8_t first, std::uint8_t last) {
  return size >= kMinSidecarBytes && size <= kMaxSidecarBytes && first == '{' &&
         last == '}';
}

// Structural completion only; reader conformance remains a separate test.
// `head` is the first four bytes, `tail` the final eight (footer size + PAR1).
inline bool parquet_complete(std::uint64_t size, const std::uint8_t *head,
                             const std::uint8_t *tail,
                             std::uint64_t max_size = 1048576) {
  if (!head || !tail || size < 12 || size > max_size)
    return false;
  const std::uint32_t footer = get_u32(tail);
  return std::memcmp(head, "PAR1", 4) == 0 &&
         std::memcmp(tail + 4, "PAR1", 4) == 0 && footer > 0 &&
         footer <= size - 12;
}
} // namespace sync
} // namespace opensensor
