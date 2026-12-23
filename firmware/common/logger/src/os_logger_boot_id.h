#pragma once

// The random id of a boot, once as text and once as a column (decision record
// 0008). The footer firmware.boot_id and the file name have all 128 bits, 32
// lowercase hex digits. The column boot_id has the first 64 of them as a
// signed number, so a reader can join a row to its footer.

#include <array>
#include <cstddef>
#include <cstdint>

namespace oslogger {
struct BootId {
  std::uint64_t high = 0;
  std::uint64_t low = 0;

  // The column. A top bit that is set gives a negative number.
  [[nodiscard]] constexpr std::int64_t column() const {
    return static_cast<std::int64_t>(high);
  }
  // The text and a NUL. Its first 16 digits are column() as unsigned hex.
  [[nodiscard]] constexpr std::array<char, 33> text() const {
    std::array<char, 33> out{};
    for (std::size_t i = 0; i < 32; ++i) {
      const auto word = i < 16 ? high : low;
      out[i] = "0123456789abcdef"[(word >> (60 - 4 * (i % 16))) & 0xF];
    }
    return out;
  }
};
} // namespace oslogger
