#pragma once

// Splits a flash read into pieces that fit an internal buffer (#297). Pure,
// flash_read.cpp holds the device side.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace opensensor::storage {

// Reads `out.size()` bytes from `address` through `buffer`. `read(address,
// span)` returns 0 for success. Stops at the first error and returns it.
template <typename Read>
[[nodiscard]] int read_through(std::span<std::uint8_t> buffer,
                               std::size_t address, std::span<std::uint8_t> out,
                               Read &&read) {
  while (!out.empty()) {
    const auto piece = buffer.first(std::min(buffer.size(), out.size()));
    if (const int error = read(address, piece); error != 0)
      return error;
    std::memcpy(out.data(), piece.data(), piece.size());
    address += piece.size();
    out = out.subspan(piece.size());
  }
  return 0;
}

} // namespace opensensor::storage
