#pragma once

#include <esp_err.h>
#include <esp_vfs_fat.h>

#include <cstdint>
#include <expected>

namespace opensensor::storage {

// Why a capacity query gave no bytes. Every caller treats both the same way
// today, the values only say which check failed.
enum class [[nodiscard]] FatCapacityError : std::uint8_t {
  QueryFailed,      // esp_vfs_fat_info did not return ESP_OK
  FreeExceedsTotal, // the volume reported more free bytes than it holds
};

struct FatCapacity {
  std::uint64_t total_bytes = 0;
  std::uint64_t free_bytes = 0;

  // Never wraps, fat_capacity returns only free_bytes <= total_bytes.
  [[nodiscard]] constexpr std::uint64_t used_bytes() const {
    return total_bytes - free_bytes;
  }
};

// Total and free bytes of the FAT volume mounted at `base` (for example "/sd"
// or the internal flash mount point). This is the one esp_vfs_fat_info query
// and free <= total sanity check that the card and flash volume callers share.
// FatFs keeps the free cluster count current as files grow, a remount re-reads
// it after an external edit. The caller serializes access to the volume and
// owns what an error means, such as reporting 0 bytes.
[[nodiscard]] inline std::expected<FatCapacity, FatCapacityError>
fat_capacity(const char *base) {
  FatCapacity capacity{};
  if (esp_vfs_fat_info(base, &capacity.total_bytes, &capacity.free_bytes) !=
      ESP_OK)
    return std::unexpected(FatCapacityError::QueryFailed);
  if (capacity.free_bytes > capacity.total_bytes)
    return std::unexpected(FatCapacityError::FreeExceedsTotal);
  return capacity;
}

} // namespace opensensor::storage
