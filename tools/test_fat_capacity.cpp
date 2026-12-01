#include "../firmware/common/src/fat_capacity.h"

#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
namespace st = opensensor::storage;

std::expected<st::FatCapacity, st::FatCapacityError>
query(esp_err_t result, std::uint64_t total, std::uint64_t free) {
  fat_host_fake::result = result;
  fat_host_fake::total_bytes = total;
  fat_host_fake::free_bytes = free;
  return st::fat_capacity("/sd");
}

void query_failure() {
  // A failed query is an error even when the out values look plausible.
  const auto capacity = query(ESP_ERR_INVALID_STATE, 1024, 512);
  assert(!capacity);
  assert(capacity.error() == st::FatCapacityError::QueryFailed);
}

void free_exceeds_total() {
  const auto capacity = query(ESP_OK, 1024, 1025);
  assert(!capacity);
  assert(capacity.error() == st::FatCapacityError::FreeExceedsTotal);
}

void empty_volume() {
  // free == total is a valid empty volume with 0 bytes used.
  const auto capacity = query(ESP_OK, 4063232, 4063232);
  assert(capacity);
  assert(capacity->total_bytes == 4063232);
  assert(capacity->free_bytes == 4063232);
  assert(capacity->used_bytes() == 0);
}

void normal() {
  constexpr std::uint64_t kTotal = 31'914'983'424; // a 32 GB card
  constexpr std::uint64_t kFree = 30'000'000'000;
  const auto capacity = query(ESP_OK, kTotal, kFree);
  assert(capacity);
  assert(capacity->total_bytes == kTotal);
  assert(capacity->free_bytes == kFree);
  assert(capacity->used_bytes() == kTotal - kFree);
}

void one_query_for_the_given_path() {
  fat_host_fake::calls = 0;
  const auto capacity = st::fat_capacity("/flash");
  assert(capacity);
  assert(fat_host_fake::calls == 1);
  assert(std::strcmp(fat_host_fake::last_base, "/flash") == 0);
}
} // namespace

int main() {
  query_failure();
  free_exceeds_total();
  empty_volume();
  normal();
  one_query_for_the_given_path();
  return 0;
}
