#pragma once

// One data line of the serial file export, `parquet get` (#258 L1). The
// worker writes it with opensensor::console::write, never through oslog, so
// archive bytes stay out of the log ring and LOG_TAIL. The format is the one
// tools/parquet_device.py reads, `PARQUET DATA offset=<u32> hex=<hex>\n`,
// lower case hex, no NUL. Pure C++23, host tests compile it as is.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace oslogger::serial_export {

// Bytes of file data one line carries.
inline constexpr std::size_t kBlockBytes = 256;
inline constexpr std::string_view kDataPrefix = "PARQUET DATA offset=";
inline constexpr std::string_view kHexKey = " hex=";
// The longest line, a ten digit offset and a full block, newline included.
inline constexpr std::size_t kLineBytes =
    kDataPrefix.size() + 10 + kHexKey.size() + 2 * kBlockBytes + 1;

// Writes the line for `block` read at `offset` into `out` and returns its
// length, newline included. Zero when the block is empty or larger than
// kBlockBytes, or when `out` is too small, so a short line is never sent.
[[nodiscard]] constexpr std::size_t
data_line(std::uint32_t offset, std::span<const std::uint8_t> block,
          std::span<char> out) {
  if (block.empty() || block.size() > kBlockBytes)
    return 0;
  std::array<char, 10> digits{};
  std::size_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + offset % 10);
    offset /= 10;
  } while (offset);
  const std::size_t length =
      kDataPrefix.size() + count + kHexKey.size() + 2 * block.size() + 1;
  if (length > out.size())
    return 0;
  std::size_t at = 0;
  for (const char c : kDataPrefix)
    out[at++] = c;
  while (count)
    out[at++] = digits[--count];
  for (const char c : kHexKey)
    out[at++] = c;
  constexpr std::string_view kHex = "0123456789abcdef";
  for (const std::uint8_t byte : block) {
    out[at++] = kHex[byte >> 4];
    out[at++] = kHex[byte & 15];
  }
  out[at++] = '\n';
  return at;
}

} // namespace oslogger::serial_export
