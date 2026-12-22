#include "os_upload_sent.h"

#include <os_crc32.h>

#include <algorithm>

namespace opensensor::upload {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic = {'O', 'S', 'P', '1'};

template <std::size_t N>
void put_le(std::span<std::uint8_t> out, std::size_t at, std::uint64_t value) {
  for (std::size_t i = 0; i < N; ++i)
    out[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

template <std::size_t N>
std::uint64_t get_le(std::span<const std::uint8_t> in, std::size_t at) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < N; ++i)
    value |= static_cast<std::uint64_t>(in[at + i]) << (8 * i);
  return value;
}

} // namespace

bool SentPut::set(std::string_view object, std::uint64_t object_bytes,
                  std::uint32_t object_crc32, std::uint32_t destination) {
  if (object.size() > name.size())
    return false;
  std::ranges::copy(object, name.begin());
  size = static_cast<std::uint16_t>(object.size());
  bytes = object_bytes;
  crc32 = object_crc32;
  ledger = destination;
  return true;
}

std::expected<std::size_t, SentPutError>
encode_sent_put(const SentPut &put, std::span<std::uint8_t> out) {
  const std::size_t body = kSentPutHeader + put.size;
  if (put.size > put.name.size() || out.size() < body + 4)
    return std::unexpected(SentPutError::Overflow);
  std::ranges::copy(kMagic, out.begin());
  put_le<4>(out, 4, put.ledger);
  put_le<4>(out, 8, put.crc32);
  put_le<8>(out, 12, put.bytes);
  put_le<2>(out, 20, put.size);
  for (std::size_t i = 0; i < put.size; ++i)
    out[kSentPutHeader + i] = static_cast<std::uint8_t>(put.name[i]);
  put_le<4>(out, body, crc::crc32(out.first(body)));
  return body + 4;
}

std::expected<void, SentPutError>
decode_sent_put(std::span<const std::uint8_t> data, SentPut &out) {
  const auto bad = std::unexpected(SentPutError::Damaged);
  if (data.size() < kSentPutHeader + 4 || data.size() > kSentPutMax ||
      !std::ranges::equal(data.first(kMagic.size()), kMagic))
    return bad;
  const std::size_t body = data.size() - 4;
  if (get_le<4>(data, body) != crc::crc32(data.first(body)) ||
      get_le<2>(data, 20) != body - kSentPutHeader)
    return bad;
  out.ledger = static_cast<std::uint32_t>(get_le<4>(data, 4));
  out.crc32 = static_cast<std::uint32_t>(get_le<4>(data, 8));
  out.bytes = get_le<8>(data, 12);
  out.size = static_cast<std::uint16_t>(body - kSentPutHeader);
  for (std::size_t i = 0; i < out.size; ++i)
    out.name[i] = static_cast<char>(data[kSentPutHeader + i]);
  const auto kind = admit_object(out.view(), {});
  if (!kind || (*kind != ObjectKind::Parquet && *kind != ObjectKind::Sidecar))
    return bad;
  return {};
}

} // namespace opensensor::upload
