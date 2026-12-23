#include "os_upload_sent.h"

#include "os_upload_text.h"
#include <data_file_name.h>
#include <os_crc32.h>
#include <sync_codec.h>

#include <algorithm>
#include <optional>

namespace opensensor::upload {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic = {'O', 'S', 'P', '1'};
constexpr std::size_t kSealAt = kSentPutBytes - 4;
constexpr std::string_view kThingPrefix = "thing=";
constexpr unsigned kFirstPackedYear = 2000;

std::uint32_t seal(std::span<const std::uint8_t> body, std::string_view thing) {
  std::uint32_t state = crc::crc32_update(crc::kCrc32Init, body);
  for (const char c : thing) {
    const auto byte = static_cast<std::uint8_t>(c);
    state = crc::crc32_update(state, {&byte, 1});
  }
  return crc::crc32_finish(state);
}

struct Packed {
  std::string_view thing;
  std::uint32_t object = 0;
};

// The parts of a name admit_object() takes as a Parquet or a File Item, so
// "thing=<id>/year=YYYY/month=MM/day=DD/<stem>.<extension>".
std::optional<Packed> pack(std::string_view name) {
  const auto kind = admit_object(name, {});
  if (!kind || (*kind != ObjectKind::Parquet && *kind != ObjectKind::Sidecar))
    return std::nullopt;
  const std::size_t slash = name.find('/');
  const std::string_view day = name.substr(slash + 1);
  const std::string_view file = name.substr(name.rfind('/') + 1);
  const auto stem = data_name::parse(file.substr(0, file.find('.')));
  const auto two = [&](std::size_t at) {
    return static_cast<unsigned>(day[at] - '0') * 10 +
           static_cast<unsigned>(day[at + 1] - '0');
  };
  // "year=YYYY/month=MM/day=DD/"
  const unsigned year = two(5) * 100 + two(7);
  if (!stem || year < kFirstPackedYear || year >= kFirstPackedYear + 128)
    return std::nullopt;
  std::uint32_t object = *kind == ObjectKind::Sidecar ? 1 : 0;
  object = object << 7 | (year - kFirstPackedYear);
  object = object << 4 | two(16);
  object = object << 5 | two(23);
  object = object << 7 | stem->minute / data_name::kSlotMinutes;
  object = object << 7 | stem->number;
  return Packed{
      .thing = name.substr(kThingPrefix.size(), slash - kThingPrefix.size()),
      .object = object};
}

// The name `object` stands for. decode_sent_put() packs it again, so a value
// pack() cannot make is refused there.
std::size_t unpack(std::uint32_t object, std::string_view thing,
                   std::span<char> out) {
  text::Writer name(out);
  const auto two = [&](std::uint32_t value) {
    name.put(static_cast<char>('0' + value / 10 % 10));
    name.put(static_cast<char>('0' + value % 10));
  };
  const std::uint32_t year = kFirstPackedYear + (object >> 23 & 0x7f);
  const std::uint32_t minute = (object >> 7 & 0x7f) * data_name::kSlotMinutes;
  const std::uint32_t number = object & 0x7f;
  name.put(kThingPrefix);
  name.put(thing);
  name.put("/year=");
  two(year / 100);
  two(year % 100);
  name.put("/month=");
  two(object >> 19 & 0x0f);
  name.put("/day=");
  two(object >> 14 & 0x1f);
  name.put('/');
  name.put(data_name::kPrefix);
  two(minute / 60);
  two(minute % 60);
  if (number != 1) {
    name.put('_');
    two(number);
  }
  name.put((object >> 30 & 1) != 0 ? sync::kSidecarSuffix
                                   : sync::kParquetSuffix);
  return name.ok() ? name.size() : 0;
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

std::expected<void, SentPutError>
encode_sent_put(const SentPut &put,
                std::span<std::uint8_t, kSentPutBytes> out) {
  const auto packed = pack(put.view());
  if (!packed || put.bytes > UINT32_MAX)
    return std::unexpected(SentPutError::Unfit);
  std::ranges::copy(kMagic, out.begin());
  sync::put_u32(out.data() + 4, put.ledger);
  sync::put_u32(out.data() + 8, put.crc32);
  sync::put_u32(out.data() + 12, static_cast<std::uint32_t>(put.bytes));
  sync::put_u32(out.data() + 16, packed->object);
  sync::put_u32(out.data() + kSealAt, seal(out.first(kSealAt), packed->thing));
  return {};
}

std::expected<void, SentPutError>
decode_sent_put(std::span<const std::uint8_t> data, std::string_view own_thing,
                SentPut &out) {
  const auto bad = std::unexpected(SentPutError::Damaged);
  if (data.size() != kSentPutBytes ||
      !std::ranges::equal(data.first(kMagic.size()), kMagic) ||
      sync::get_u32(data.data() + kSealAt) !=
          seal(data.first(kSealAt), own_thing))
    return bad;
  const std::uint32_t object = sync::get_u32(data.data() + 16);
  out.size = static_cast<std::uint16_t>(unpack(object, own_thing, out.name));
  out.ledger = sync::get_u32(data.data() + 4);
  out.crc32 = sync::get_u32(data.data() + 8);
  out.bytes = sync::get_u32(data.data() + 12);
  const auto again = pack(out.view());
  if (!again || again->object != object)
    return bad;
  return {};
}

} // namespace opensensor::upload
