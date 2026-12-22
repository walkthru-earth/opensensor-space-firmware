// stream_window() against a plain byte by byte copy, at every block size and
// window that can go wrong at a block or a row edge.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <span>
#include <vector>

#include "epaper_ui/frame_stream.h"

namespace epd = opensensor::epd;

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__,          \
                   #condition);                                                \
      std::exit(1);                                                            \
    }                                                                          \
  } while (false)

namespace {

struct Sent {
  std::vector<std::uint8_t> bytes;
  std::vector<std::size_t> sizes;
};

std::expected<void, epd::Error> run(std::span<const std::uint8_t> frame,
                                    std::size_t stride, epd::Rect window,
                                    std::size_t block_bytes,
                                    std::size_t fail_at, Sent &sent) {
  std::vector<std::uint8_t> block(block_bytes);
  return epd::stream_window(
      frame, stride, window, block,
      [](std::span<const std::uint8_t> from, std::span<std::uint8_t> to) {
        CHECK(from.size() == to.size() && !from.empty());
        std::ranges::transform(from, to.begin(), [](std::uint8_t byte) {
          return static_cast<std::uint8_t>(byte ^ 0x5A);
        });
      },
      [&](std::span<const std::uint8_t> bytes)
          -> std::expected<void, epd::Error> {
        // Every transfer comes from the block, never from the frame.
        CHECK(bytes.data() == block.data());
        if (sent.sizes.size() == fail_at)
          return std::unexpected(epd::Error::Spi);
        sent.sizes.push_back(bytes.size());
        sent.bytes.insert(sent.bytes.end(), bytes.begin(), bytes.end());
        return {};
      });
}

void check(std::size_t stride, int height, epd::Rect w, std::size_t block) {
  std::vector<std::uint8_t> frame(stride * static_cast<std::size_t>(height));
  std::uint32_t state = 7;
  for (std::uint8_t &byte : frame) {
    state = state * 1664525U + 1013904223U;
    byte = static_cast<std::uint8_t>(state >> 24);
  }
  std::vector<std::uint8_t> want;
  for (int y = w.y; y < w.bottom(); ++y)
    for (int x = w.x / 8; x < w.right() / 8; ++x)
      want.push_back(
          static_cast<std::uint8_t>(frame[static_cast<std::size_t>(y) * stride +
                                          static_cast<std::size_t>(x)] ^
                                    0x5A));
  const std::size_t transfers = (want.size() + block - 1) / block;
  Sent sent;
  CHECK(run(frame, stride, w, block, SIZE_MAX, sent).has_value());
  CHECK(sent.bytes == want);
  CHECK(sent.sizes.size() == transfers);
  for (std::size_t i = 0; i + 1 < sent.sizes.size(); ++i)
    CHECK(sent.sizes[i] == block);
  // A failed transfer ends the frame there with its error.
  for (std::size_t i = 0; i < transfers; ++i) {
    Sent cut;
    const auto r = run(frame, stride, w, block, i, cut);
    CHECK(!r && r.error() == epd::Error::Spi);
    CHECK(cut.sizes.size() == i);
  }
}

} // namespace

int main() {
  // Whole frames one byte under, on and over one, two and three blocks.
  constexpr std::size_t kBlock = 64;
  for (const int height : {63, 64, 65, 127, 128, 129, 191, 192, 193})
    check(1, height, {.x = 0, .y = 0, .w = 8, .h = height}, kBlock);
  // The two panels as they are.
  check(50, 300, {.x = 0, .y = 0, .w = 400, .h = 300}, 4092);
  check(100, 480, {.x = 0, .y = 0, .w = 800, .h = 480}, 4096);
  // Every window of a small frame at every block size up to past the frame.
  for (std::size_t block = 1; block <= 26; ++block)
    for (int x = 0; x < 5; ++x)
      for (int w = 1; x + w <= 5; ++w)
        for (int y = 0; y < 5; ++y)
          for (int h = 1; y + h <= 5; ++h)
            check(5, 5, {.x = x * 8, .y = y, .w = w * 8, .h = h}, block);
  Sent none;
  const std::vector<std::uint8_t> frame(25);
  CHECK(run(frame, 5, {.x = 8, .y = 1, .w = 0, .h = 3}, 4, SIZE_MAX, none)
            .has_value());
  CHECK(run(frame, 5, {.x = 8, .y = 1, .w = 8, .h = 0}, 4, SIZE_MAX, none)
            .has_value());
  CHECK(none.sizes.empty());
  // No block is an error, not an endless loop.
  const auto r =
      run(frame, 5, {.x = 0, .y = 0, .w = 40, .h = 5}, 0, SIZE_MAX, none);
  CHECK(!r && r.error() == epd::Error::NoMemory && none.sizes.empty());
}
