#pragma once

// The remembered PUT (decision record 0007). A store that answers 412 already
// holds the name. That is our own retry only when it may hold the bytes we
// sent, so the engine remembers the last PUT the store may have taken, by
// object name, size, CRC-32 and ledger id. A 412 must match all four. NVS
// `osup/put` keeps it over a restart, the storage worker reads and writes it.
//
// Pure, so the format is a host test. Little endian
//   "OSP1" | ledger u32 | crc32 u32 | bytes u32 | object u32 | CRC-32 u32
// `object` packs the name, from bit 30 down: File Item 1, year from 2000
// 7, month 4, day 5, slot of the day 7, number 7. The Thing is the own one. The
// CRC covers all before it and then the Thing id, so an entry of another Thing
// reads as damaged. 24 bytes are one NVS data entry, 3 with its two headers.

#include "os_upload_policy.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor::upload {

struct SentPut {
  std::array<char, kMaxArchiveName> name{};
  std::uint16_t size = 0;
  std::uint64_t bytes = 0;
  std::uint32_t crc32 = 0;
  // The destination, ledger_id() in os_upload_target.h.
  std::uint32_t ledger = 0;

  [[nodiscard]] std::string_view view() const { return {name.data(), size}; }
  // False when `object` does not fit.
  [[nodiscard]] bool set(std::string_view object, std::uint64_t object_bytes,
                         std::uint32_t object_crc32, std::uint32_t destination);
  [[nodiscard]] bool matches(std::string_view object,
                             std::uint64_t object_bytes,
                             std::uint32_t object_crc32,
                             std::uint32_t destination) const {
    return view() == object && bytes == object_bytes && crc32 == object_crc32 &&
           ledger == destination;
  }
};

inline constexpr std::size_t kSentPutBytes = 6 * 4;

enum class [[nodiscard]] SentPutError : std::uint8_t {
  // A name the uploader never sends, a year past 2127 or 4 GiB and more.
  Unfit,
  // Not this format, a bad CRC, another Thing or no name of a data file.
  Damaged,
};

[[nodiscard]] std::expected<void, SentPutError>
encode_sent_put(const SentPut &put, std::span<std::uint8_t, kSentPutBytes> out);

// `own_thing` is the Thing id, without "thing=".
[[nodiscard]] std::expected<void, SentPutError>
decode_sent_put(std::span<const std::uint8_t> data, std::string_view own_thing,
                SentPut &out);

} // namespace opensensor::upload
