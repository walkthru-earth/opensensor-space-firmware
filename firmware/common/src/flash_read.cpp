// wl_read without the temporary internal buffer (#297). FatFs keeps its
// sector windows in PSRAM (CONFIG_FATFS_ALLOC_PREFER_EXTRAM). For a
// destination outside internal RAM esp_flash_read takes a buffer of up to
// 16 KiB from the internal heap, a whole 4,096 byte sector here, or the
// largest free block when that is smaller (get_buffer_malloc in
// spi_flash_os_func_app.c at ESP-IDF 6.1.1). The first flash archive walk of
// a boot does that right after the radios start, at the low of internal
// memory. This reads through 512 static bytes instead.
//
// The linker sends every wl_read call here (--wrap in CMakeLists.txt). Its
// only caller in the image is the FatFs disk driver, diskio_wl.c.

#include "flash_read.h"

#include <esp_attr.h>
#include <esp_err.h>
#include <esp_memory_utils.h>
#include <wear_levelling.h>

#include <array>
#include <atomic>

namespace {

DRAM_ATTR constinit std::array<std::uint8_t, 512> buffer{};
// The FatFs volume lock already keeps readers apart. A second reader would
// take the ESP-IDF path rather than wait or share the buffer.
constinit std::atomic<bool> busy{false};

} // namespace

extern "C" {
esp_err_t __real_wl_read(wl_handle_t handle, std::size_t address, void *out,
                         std::size_t size);

esp_err_t __wrap_wl_read(wl_handle_t handle, std::size_t address, void *out,
                         std::size_t size) {
  if (esp_ptr_in_dram(out) || busy.exchange(true, std::memory_order_acquire))
    return __real_wl_read(handle, address, out, size);
  const esp_err_t result = opensensor::storage::read_through(
      buffer, address, {static_cast<std::uint8_t *>(out), size},
      [&](std::size_t from, std::span<std::uint8_t> piece) {
        return __real_wl_read(handle, from, piece.data(), piece.size());
      });
  busy.store(false, std::memory_order_release);
  return result;
}
}
