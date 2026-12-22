#include "heap_low.h"

#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <freertos/FreeRTOS.h>
#include <sdkconfig.h>

#include <atomic>

namespace opensensor::heap {
namespace {

constexpr std::uint32_t kDma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
constinit LowMark mark{};
constinit std::atomic<bool> armed{false};

// Reads field by field without a heap lock, so another core may allocate or
// free in between. The walk for the largest block runs only on a new low.
void observe() {
  const auto free = static_cast<std::uint32_t>(heap_caps_get_free_size(kDma));
  portENTER_CRITICAL(&lock);
  const bool lower = mark.lower(free);
  portEXIT_CRITICAL(&lock);
  if (!lower)
    return;
  const auto largest =
      static_cast<std::uint32_t>(heap_caps_get_largest_free_block(kDma));
  portENTER_CRITICAL(&lock);
  mark.take({.free = free, .largest = largest});
  portEXIT_CRITICAL(&lock);
}

} // namespace

void arm_dma_low() {
#if CONFIG_HEAP_USE_HOOKS
  observe();
  armed.store(true, std::memory_order_release);
#endif
}

DmaLow dma_low() {
  portENTER_CRITICAL(&lock);
  const DmaLow copy = mark.get();
  portEXIT_CRITICAL(&lock);
  return copy;
}

} // namespace opensensor::heap

#if CONFIG_HEAP_USE_HOOKS
// heap_caps_base.c calls this after every allocation, with no heap lock held.
// The declaration in esp_heap_caps.h puts it in IRAM, because an interrupt may
// allocate while the flash cache is off, and it returns before it calls
// anything in flash then. It takes no memory and logs nothing.
extern "C" void esp_heap_trace_alloc_hook(void *ptr, std::size_t,
                                          std::uint32_t) {
  if (xPortInIsrContext() || !esp_ptr_internal(ptr) ||
      !opensensor::heap::armed.load(std::memory_order_acquire))
    return;
  opensensor::heap::observe();
}
#endif
