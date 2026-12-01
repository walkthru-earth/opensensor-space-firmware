// Host test of the shared CRC-32 (firmware/common/src/os_crc32.h, #17).
// tools/test_common.py builds it twice, once with the table loop and once
// with -DOS_CRC32_ROM against tools/rom_crc_host_fake, the device ROM routine.
#include <os_crc32.h>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace {

using opensensor::crc::crc32;
using opensensor::crc::crc32_finish;
using opensensor::crc::crc32_update;
using opensensor::crc::kCrc32Init;

std::span<const std::uint8_t> bytes_of(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()};
}

// Independent oracles, verbatim copies of the private CRCs that #17 removed.
// Each stored value must stay byte identical, so the shared CRC has to agree
// with both on every input.
// device_config.cpp and sync_codec.h crc_update, bit by bit.
std::uint32_t bitwise_oracle(std::span<const std::uint8_t> data) {
  std::uint32_t crc = 0xffffffffU;
  for (const std::uint8_t byte : data) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}

// debug_log.cpp, a nibble table.
std::uint32_t nibble_oracle(std::span<const std::uint8_t> data) {
  static constexpr std::array<std::uint32_t, 16> kTable = {
      0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
      0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
      0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  std::uint32_t crc = 0xffffffffU;
  for (const std::uint8_t byte : data) {
    crc ^= byte;
    crc = (crc >> 4) ^ kTable[crc & 0x0f];
    crc = (crc >> 4) ^ kTable[crc & 0x0f];
  }
  return ~crc;
}

// The CRC of `data` fed in parts of `block` bytes.
std::uint32_t chunked(std::span<const std::uint8_t> data, std::size_t block) {
  std::uint32_t state = kCrc32Init;
  while (!data.empty()) {
    const std::size_t part = data.size() < block ? data.size() : block;
    state = crc32_update(state, data.first(part));
    data = data.subspan(part);
  }
  return crc32_finish(state);
}

// The CRC is usable in constant expressions, where it takes the table path.
constexpr std::array<std::uint8_t, 9> kCheck = {'1', '2', '3', '4', '5',
                                                '6', '7', '8', '9'};
static_assert(crc32(kCheck) == 0xcbf43926U);
static_assert(crc32(std::span<const std::uint8_t>{}) == 0);
static_assert(crc32_finish(crc32_update(
                  crc32_update(kCrc32Init, std::span(kCheck).first(4)),
                  std::span(kCheck).subspan(4))) == 0xcbf43926U);

// CRC-32/ISO-HDLC catalogue values and the golden vectors shared with the
// phone (docs/shared/ble-sync-protocol.md).
void check_values() {
  assert(crc32(bytes_of("")) == 0x00000000U);
  assert(crc32(bytes_of("123456789")) == 0xcbf43926U);
  assert(crc32(bytes_of("a")) == 0xe8b7be43U);
  assert(crc32(bytes_of("The quick brown fox jumps over the lazy dog")) ==
         0x414fa339U);
  assert(chunked(bytes_of("123456789"), 1) == 0xcbf43926U);
  assert(chunked(bytes_of("The quick brown fox jumps over the lazy dog"), 7) ==
         0x414fa339U);
  assert(crc32_update(kCrc32Init, {}) == kCrc32Init);
}

// Values the removed copies produced, computed from them at origin/main
// de2df4e before the switch. The 64 and 128 byte patterns cover the debug log
// header seal and the NVS config payload sizes.
void pinned_call_site_values() {
  std::vector<std::uint8_t> pattern(4096);
  for (std::size_t i = 0; i < pattern.size(); ++i)
    pattern[i] = static_cast<std::uint8_t>((i * 7 + 3) ^ (i >> 8));
  const std::span<const std::uint8_t> all(pattern);
  assert(crc32(all.first(1)) == 0x4b0bbe37U);
  assert(crc32(all.first(4)) == 0x7ed34e62U);
  assert(crc32(all.first(64)) == 0xcbd9ecf0U);
  assert(crc32(all.first(128)) == 0xbd5d2e01U);
  assert(crc32(all.first(1024)) == 0xa82dbb30U);
  assert(crc32(all) == 0x0762e9e3U);
  const std::vector<std::uint8_t> zeros(256, 0x00), ones(256, 0xff);
  assert(crc32(zeros) == 0x0d968558U);
  assert(crc32(ones) == 0xfea8a821U);
  // Every length up to 4 KiB agrees with both removed implementations.
  for (std::size_t n = 0; n <= all.size(); ++n) {
    const auto value = crc32(all.first(n));
    assert(value == bitwise_oracle(all.first(n)));
    assert(value == nibble_oracle(all.first(n)));
  }
}

// 1 MiB fixture, the largest finalized file OPEN accepts. Block sizes past
// 64 KiB exercise the ROM path's split into parts.
void large_fixture() {
  std::vector<std::uint8_t> fixture(1U << 20);
  for (std::size_t i = 0; i < fixture.size(); ++i)
    fixture[i] =
        static_cast<std::uint8_t>(((i * 31 + 7) & 0xff) ^ ((i >> 12) & 0xff));
  assert(bitwise_oracle(fixture) == 0x391e95d7U);
  assert(crc32(fixture) == 0x391e95d7U);
  for (const std::size_t block :
       {std::size_t(1), std::size_t(512), std::size_t(4096), std::size_t(65536),
        std::size_t(65537), fixture.size()})
    assert(chunked(fixture, block) == 0x391e95d7U);
}

} // namespace

int main() {
  check_values();
  pinned_call_site_values();
  large_fixture();
}
