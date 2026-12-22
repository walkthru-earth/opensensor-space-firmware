#pragma once

// The real low of free internal DMA memory (#297). heap_caps keeps one
// minimum per heap region, and heap_caps_get_minimum_free_size adds them up.
// Those minimums need not happen together, so that sum reads too low. This
// adds up the free bytes of every region after each allocation instead, and
// keeps the lowest total with the largest free block read just after it.

#include <cstdint>

namespace opensensor::heap {

struct DmaLow {
  // Both 0 before arm_dma_low().
  std::uint32_t free = 0;
  // The largest free DMA block, read just after `free`. The other core may
  // allocate or free in between, so the two are no exact pair.
  std::uint32_t largest = 0;
};

// Pure. The caller holds the lock around both calls.
class LowMark {
public:
  // Whether a total is a new low, so `largest` is worth a heap walk.
  [[nodiscard]] constexpr bool lower(std::uint32_t free) const {
    return !set_ || free < low_.free;
  }
  // Keeps the pair only when it still is a new low.
  constexpr void take(DmaLow seen) {
    if (!lower(seen.free))
      return;
    low_ = seen;
    set_ = true;
  }
  [[nodiscard]] constexpr DmaLow get() const { return low_; }

private:
  DmaLow low_{};
  bool set_ = false;
};

// Takes the first reading and follows every later allocation of internal
// memory through esp_heap_trace_alloc_hook. Needs CONFIG_HEAP_USE_HOOKS, else
// dma_low() stays 0. Call once at boot, before the radios start. An
// allocation in an interrupt is not read, the next one in a task is.
void arm_dma_low();

// Any task.
[[nodiscard]] DmaLow dma_low();

} // namespace opensensor::heap
