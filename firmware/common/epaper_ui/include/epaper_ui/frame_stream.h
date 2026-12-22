#pragma once

// Sends part of a frame through one small transfer block. The frame can sit
// in PSRAM and the block in internal DMA memory, so a driver keeps no whole
// frame in internal memory and the SPI driver allocates no copy of its own.
// Pure C++, the driver owns the block and the transfer.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include "epaper_ui/panel.h"

namespace opensensor::epd {

// Walks the rows of `window` in `frame`, `stride` bytes per frame row, and
// calls `send(span)` once for each full `block` and once for the rest. The
// rows are packed with no gap, so a transfer can hold the end of one row and
// the start of the next. `copy(from, to)` fills the block, both spans have
// the same size, and it is where a driver inverts. The window must lie in the
// frame with x and w multiples of 8. An empty one sends nothing. Stops at the
// first failed send and returns its error.
template <typename Copy, typename Send>
[[nodiscard]] std::expected<void, Error>
stream_window(std::span<const std::uint8_t> frame, std::size_t stride,
              const Rect &window, std::span<std::uint8_t> block, Copy copy,
              Send send) {
  if (block.empty())
    return std::unexpected(Error::NoMemory);
  const auto first = static_cast<std::size_t>(window.y) * stride +
                     static_cast<std::size_t>(window.x / 8);
  auto row_bytes = static_cast<std::size_t>(window.w / 8);
  auto rows = static_cast<std::size_t>(window.h);
  // Whole rows follow each other in the frame, so they are one long run.
  if (row_bytes == stride) {
    row_bytes *= rows;
    rows = 1;
  }
  std::size_t fill = 0;
  for (std::size_t y = 0; y < rows; ++y) {
    auto row = frame.subspan(first + y * stride, row_bytes);
    while (!row.empty()) {
      const std::size_t n = std::min(row.size(), block.size() - fill);
      copy(row.first(n), block.subspan(fill, n));
      row = row.subspan(n);
      fill += n;
      if (fill == block.size()) {
        if (auto r = send(std::span<const std::uint8_t>{block}); !r)
          return r;
        fill = 0;
      }
    }
  }
  if (fill == 0)
    return {};
  return send(std::span<const std::uint8_t>{block.first(fill)});
}

} // namespace opensensor::epd
