#pragma once

// Streaming MD5 (RFC 1321) for the Content-MD5 header of an upload. An
// integrity check that stores ask for, never a security one, the signed
// SHA-256 does that. Device builds call the ESP32-S3 ROM (esp_rom_md5.h),
// which has no error path, no heap and no Kconfig switch, unlike PSA_ALG_MD5
// that goes away with CONFIG_MBEDTLS_MD5_C. Host builds use the code below.
// tools/test_upload.cpp pins the RFC 1321 vectors.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#if defined(ESP_PLATFORM)
#include <esp_rom_md5.h>
#include <tuple>
#else
#include <bit>
#endif

namespace opensensor::md5 {

using Digest = std::array<std::uint8_t, 16>;
// The digest in base64 with its padding, not NUL terminated.
using Base64 = std::array<char, 24>;

#if defined(ESP_PLATFORM)

static_assert(ESP_ROM_MD5_DIGEST_LEN == std::tuple_size_v<Digest>);

class Stream {
public:
  void begin() { esp_rom_md5_init(&context_); }
  void update(std::span<const std::uint8_t> data) {
    while (!data.empty()) {
      const std::size_t part = data.size() < 0x10000U ? data.size() : 0x10000U;
      esp_rom_md5_update(&context_, data.data(),
                         static_cast<std::uint32_t>(part));
      data = data.subspan(part);
    }
  }
  [[nodiscard]] Digest finish() {
    Digest out{};
    esp_rom_md5_final(out.data(), &context_);
    return out;
  }

private:
  md5_context_t context_{};
};

#else

class Stream {
public:
  void begin() {
    state_ = {0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U};
    bytes_ = 0;
  }
  void update(std::span<const std::uint8_t> data) {
    for (const std::uint8_t byte : data)
      push(byte);
  }
  [[nodiscard]] Digest finish() {
    const std::uint64_t bits = bytes_ * 8;
    push(0x80);
    while (bytes_ % 64 != 56)
      push(0);
    for (unsigned i = 0; i < 8; ++i)
      push(static_cast<std::uint8_t>(bits >> (8 * i)));
    Digest out{};
    for (std::size_t i = 0; i < out.size(); ++i)
      out[i] = static_cast<std::uint8_t>(state_[i / 4] >> (8 * (i % 4)));
    return out;
  }

private:
  // floor(2^32 * abs(sin(i + 1))), RFC 1321 section 3.4.
  static constexpr std::array<std::uint32_t, 64> kSines = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
      0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
      0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
      0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
      0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
      0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
      0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
      0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
      0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  static constexpr std::array<int, 16> kShifts = {7, 12, 17, 22, 5, 9,  14, 20,
                                                  4, 11, 16, 23, 6, 10, 15, 21};

  void push(std::uint8_t byte) {
    block_[bytes_ % 64] = byte;
    if (++bytes_ % 64 == 0)
      compress();
  }
  void compress() {
    std::array<std::uint32_t, 16> words{};
    for (std::size_t i = 0; i < block_.size(); ++i)
      words[i / 4] |= std::uint32_t{block_[i]} << (8 * (i % 4));
    auto [a, b, c, d] = state_;
    for (std::size_t i = 0; i < 64; ++i) {
      std::uint32_t mix = 0;
      std::size_t word = 0;
      switch (i / 16) {
      case 0:
        mix = (b & c) | (~b & d);
        word = i;
        break;
      case 1:
        mix = (d & b) | (~d & c);
        word = (5 * i + 1) % 16;
        break;
      case 2:
        mix = b ^ c ^ d;
        word = (3 * i + 5) % 16;
        break;
      default:
        mix = c ^ (b | ~d);
        word = (7 * i) % 16;
        break;
      }
      const std::uint32_t sum = a + mix + kSines[i] + words[word];
      a = d;
      d = c;
      c = b;
      b += std::rotl(sum, kShifts[4 * (i / 16) + i % 4]);
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
  }

  std::array<std::uint32_t, 4> state_{};
  std::array<std::uint8_t, 64> block_{};
  std::uint64_t bytes_ = 0;
};

#endif

// RFC 4648 base64 of a digest, the Content-MD5 value (RFC 1864).
[[nodiscard]] constexpr Base64 to_base64(const Digest &digest) {
  constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  Base64 out{};
  std::size_t at = 0;
  for (std::size_t i = 0; i < digest.size(); i += 3) {
    std::uint32_t group = 0;
    for (std::size_t j = 0; j < 3; ++j)
      group = (group << 8) | (i + j < digest.size() ? digest[i + j] : 0U);
    for (int shift = 18; shift >= 0; shift -= 6)
      out[at++] = kAlphabet[(group >> shift) & 0x3fU];
  }
  // 16 bytes leave one byte for the last group, so two of padding.
  out[22] = out[23] = '=';
  return out;
}

} // namespace opensensor::md5
