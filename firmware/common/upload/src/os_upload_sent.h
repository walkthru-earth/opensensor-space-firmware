#pragma once

// The remembered PUT (decision record 0007). A store that answers 412 already
// holds the name. That is our own retry only when it may hold the bytes we
// sent, so the engine remembers the last PUT the store may have taken, by
// object name, size, CRC-32 and ledger id. A 412 must match all four. NVS
// `osup/put` keeps it over a restart, the storage worker reads and writes it.
//
// Pure, so the format is a host test. Little endian
//   "OSP1" | ledger u32 | crc32 u32 | bytes u64 | name size u16 | name |
//   CRC-32 of all before it u32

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

inline constexpr std::size_t kSentPutHeader = 4 + 4 + 4 + 8 + 2;
inline constexpr std::size_t kSentPutMax = kSentPutHeader + kMaxArchiveName + 4;

enum class [[nodiscard]] SentPutError : std::uint8_t {
  Overflow,
  // Not this format, a bad CRC or a name the uploader never sends.
  Damaged,
};

[[nodiscard]] std::expected<std::size_t, SentPutError>
encode_sent_put(const SentPut &put, std::span<std::uint8_t> out);

[[nodiscard]] std::expected<void, SentPutError>
decode_sent_put(std::span<const std::uint8_t> data, SentPut &out);

} // namespace opensensor::upload
