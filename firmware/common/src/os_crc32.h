#pragma once

// The one CRC-32 of the firmware (#17). CRC-32/ISO-HDLC, the IEEE 802.3 and
// zlib CRC. Reflected polynomial 0xedb88320, initial state 0xffffffff, input
// and output reflected, final XOR 0xffffffff, check value 0xcbf43926 for
// ASCII "123456789". Every stored and wire CRC uses it, which covers the sync
// OPENED frame and the serial crc32= field, the flash copy check, the upload
// ledger, the NVS config records and the persistent debug log header.
// tools/test_crc32.cpp pins the values.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#if defined(ESP_PLATFORM) || defined(OS_CRC32_ROM)
#include <esp_rom_crc.h>
#endif

namespace opensensor::crc {

// Running state before the first byte.
inline constexpr std::uint32_t kCrc32Init = 0xffffffffU;

namespace detail {
consteval std::array<std::uint32_t, 256> crc32_table() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < table.size(); ++i) {
    std::uint32_t value = i;
    for (unsigned bit = 0; bit < 8; ++bit)
      value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
    table[i] = value;
  }
  return table;
}

// Byte table in flash .rodata. Device builds read it only during constant
// evaluation, because their runtime path is the ROM routine.
inline constexpr std::array<std::uint32_t, 256> kCrc32Table = crc32_table();
} // namespace detail

// Feeds `data` into a running state. Start from kCrc32Init and finish once with
// crc32_finish(). Chunk boundaries never change the result. At run time a
// device build calls the ESP32-S3 ROM table routine, which inverts the state on
// entry and exit (esp_rom_crc.h), in parts of at most 64 KiB so the u32 length
// never truncates. Host builds and constant evaluation use the table above.
// OS_CRC32_ROM builds the ROM path on the host against tools/rom_crc_host_fake.
[[nodiscard]] constexpr std::uint32_t
crc32_update(std::uint32_t state, std::span<const std::uint8_t> data) {
#if defined(ESP_PLATFORM) || defined(OS_CRC32_ROM)
  if !consteval {
    while (!data.empty()) {
      const std::size_t part = data.size() < 0x10000U ? data.size() : 0x10000U;
      state = ~esp_rom_crc32_le(~state, data.data(),
                                static_cast<std::uint32_t>(part));
      data = data.subspan(part);
    }
    return state;
  }
#endif
  for (const std::uint8_t byte : data)
    state = detail::kCrc32Table[(state ^ byte) & 0xffU] ^ (state >> 8);
  return state;
}

// The CRC of a finished running state.
[[nodiscard]] constexpr std::uint32_t crc32_finish(std::uint32_t state) {
  return state ^ 0xffffffffU;
}

// The CRC of one whole buffer.
[[nodiscard]] constexpr std::uint32_t
crc32(std::span<const std::uint8_t> data) {
  return crc32_finish(crc32_update(kCrc32Init, data));
}

} // namespace opensensor::crc
