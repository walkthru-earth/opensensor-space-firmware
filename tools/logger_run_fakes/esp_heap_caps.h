#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
constexpr std::uint32_t MALLOC_CAP_DMA = 1U << 3, MALLOC_CAP_8BIT = 1U << 2,
                        MALLOC_CAP_SPIRAM = 1U << 10,
                        MALLOC_CAP_INTERNAL = 1U << 11;
// Different values, so the footer `health` shows which one it took.
constexpr std::size_t kFakeInternalMinimum = 41000, kFakePsramFree = 5200000;
inline void *heap_caps_malloc(std::size_t size, std::uint32_t) {
  return std::malloc(size);
}
inline void *heap_caps_calloc(std::size_t n, std::size_t size, std::uint32_t) {
  return std::calloc(n, size);
}
inline void *heap_caps_aligned_alloc(std::size_t, std::size_t size,
                                     std::uint32_t) {
  return std::malloc(size);
}
inline void *heap_caps_aligned_calloc(std::size_t, std::size_t n,
                                      std::size_t size, std::uint32_t) {
  return std::calloc(n, size);
}
inline void heap_caps_free(void *pointer) { std::free(pointer); }
inline std::size_t heap_caps_get_free_size(std::uint32_t caps) {
  return caps & MALLOC_CAP_SPIRAM ? kFakePsramFree : 90000;
}
inline std::size_t heap_caps_get_minimum_free_size(std::uint32_t caps) {
  return caps & MALLOC_CAP_SPIRAM ? 5100000 : kFakeInternalMinimum;
}
inline std::size_t heap_caps_get_largest_free_block(std::uint32_t) {
  return 30000;
}
inline std::size_t heap_caps_get_total_size(std::uint32_t) { return 8000000; }
