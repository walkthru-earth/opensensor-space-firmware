#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

#include <os_wipe.h>
#include <sha256_stream.h>

// The salted device_id (#172, owner decision 2026-12-17). Rows, the footer
// thing.device_id, the INFO and HELLO `dev` and the BLE name suffix carry
// this value, never the factory MAC. It is the first six bytes of
//
//   SHA-256("opensensor-device-id-v1" || salt || Wi-Fi station MAC)
//
// read big endian, a 48 bit value printed as twelve lowercase hex digits like
// the MAC it replaces. The salt is 16 random bytes stored once in NVS
// `parquet/devsalt` (a blob) on the first boot of this firmware and read on
// every boot after, so the id is stable across reboots and differs between
// devices. Only `parquet factory-reset <pin>` replaces the salt (#170), which
// gives the device a new id. The MAC alone, or a published id, does not give
// the salt back, so a published file no longer names the hardware.
//
// load_or_create() writes only when the key is not found, like the Thing id
// (os_logger_thing_id.h). A stored salt that cannot be read or has another
// size stays as it is, the boot reports the stage and the esp_err_t and
// logging stays off.
//
// Pure and host tested (logger/tests/test_privacy.cpp). The NVS calls are
// behind a Store with
//   int open()                                         // nvs_open, read-write
//   int get(std::span<std::uint8_t, kSaltBytes> out, std::size_t &length)
//   int set(std::span<const std::uint8_t, kSaltBytes>) // nvs_set_blob
//   int commit()                                       // nvs_commit
//   void close()                                       // after a good open
// Each int is an esp_err_t, 0 is ESP_OK.
namespace oslogger::device_id {

inline constexpr char kNamespace[] = "parquet";
inline constexpr char kKey[] = "devsalt";
inline constexpr std::size_t kSaltBytes = 16;
inline constexpr std::size_t kMacBytes = 6;
inline constexpr std::size_t kIdBytes = 6;
inline constexpr std::size_t kTextBytes = 2 * kIdBytes + 1;
inline constexpr std::string_view kDomain = "opensensor-device-id-v1";
inline constexpr int kOk = 0;
// ESP_ERR_NVS_NOT_FOUND, os_logger.cpp checks it against the SDK value.
inline constexpr int kNotFound = 0x1102;

using Salt = std::array<std::uint8_t, kSaltBytes>;
using Mac = std::array<std::uint8_t, kMacBytes>;

// Where loading or deriving the device id stopped. Error only.
enum class [[nodiscard]] Stage : std::uint8_t {
  Open,   // nvs_open of the namespace failed
  Read,   // nvs_get_blob failed with anything but not found
  Write,  // nvs_set_blob or nvs_commit of a new salt failed
  Format, // the stored salt is not kSaltBytes long
  Hash,   // SHA-256 failed
  Mac,    // esp_read_mac of the Wi-Fi station MAC failed
};

[[nodiscard]] constexpr const char *stage_name(Stage stage) {
  using enum Stage;
  switch (stage) {
  case Open:
    return "open";
  case Read:
    return "read";
  case Write:
    return "write";
  case Format:
    return "format";
  case Hash:
    return "hash";
  case Mac:
    return "mac";
  }
  return "unknown";
}

struct Error {
  Stage stage;
  int code;
};

// The serial line begin() prints on a fault. Logging stays off for the boot.
inline constexpr char kFaultLine[] =
    "PARQUET ERROR operation=device-identity stage=%s error=%d "
    "logging=false\n";

// The 48 bit device id of `salt` and `mac`.
[[nodiscard]] inline std::expected<std::int64_t, Error>
derive(std::span<const std::uint8_t, kSaltBytes> salt,
       std::span<const std::uint8_t, kMacBytes> mac) {
  opensensor::hash::Sha256Stream sha;
  if (!sha.begin())
    return std::unexpected(Error{.stage = Stage::Hash, .code = 0});
  sha.update(
      {reinterpret_cast<const std::uint8_t *>(kDomain.data()), kDomain.size()});
  sha.update(salt);
  sha.update(mac);
  auto digest = sha.finish();
  if (!digest)
    return std::unexpected(Error{.stage = Stage::Hash, .code = 0});
  std::int64_t id = 0;
  for (std::size_t i = 0; i < kIdBytes; ++i)
    id = (id << 8) | (*digest)[i];
  opensensor::wipe_bytes(*digest);
  return id;
}

// Twelve lowercase hex digits and a NUL.
inline void format(std::int64_t id, std::span<char, kTextBytes> text) {
  constexpr std::string_view kHex = "0123456789abcdef";
  for (std::size_t i = 0; i < 2 * kIdBytes; ++i)
    text[2 * kIdBytes - 1 - i] =
        kHex[(static_cast<std::uint64_t>(id) >> (4 * i)) & 0xfU];
  text[2 * kIdBytes] = '\0';
}

// Reads the stored salt into `salt`, or makes and stores a new one when the
// key is not found. `fill` puts kSaltBytes random bytes into a Salt. On any
// error `salt` is zeroed.
template <class Store, class Fill>
[[nodiscard]] std::expected<void, Error>
load_or_create(Store &store, Salt &salt, Fill &&fill) {
  const auto fail = [&](Stage stage, int code) {
    opensensor::wipe_bytes(salt);
    return std::unexpected(Error{.stage = stage, .code = code});
  };
  opensensor::wipe_bytes(salt);
  if (const int opened = store.open(); opened != kOk)
    return fail(Stage::Open, opened);
  std::size_t length = salt.size();
  const int found =
      store.get(std::span<std::uint8_t, kSaltBytes>{salt}, length);
  if (found == kNotFound) {
    fill(salt);
    int wrote = store.set(std::span<const std::uint8_t, kSaltBytes>{salt});
    if (wrote == kOk)
      wrote = store.commit();
    store.close();
    if (wrote != kOk)
      return fail(Stage::Write, wrote);
    return {};
  }
  store.close();
  if (found != kOk)
    return fail(Stage::Read, found);
  if (length != kSaltBytes)
    return fail(Stage::Format, kOk);
  return {};
}

// Replaces the stored salt with a new one, the factory reset step (#170).
template <class Store, class Fill>
[[nodiscard]] std::expected<void, Error> renew(Store &store, Fill &&fill) {
  Salt salt{};
  if (const int opened = store.open(); opened != kOk)
    return std::unexpected(Error{.stage = Stage::Open, .code = opened});
  fill(salt);
  int wrote = store.set(std::span<const std::uint8_t, kSaltBytes>{salt});
  if (wrote == kOk)
    wrote = store.commit();
  store.close();
  opensensor::wipe_bytes(salt);
  if (wrote != kOk)
    return std::unexpected(Error{.stage = Stage::Write, .code = wrote});
  return {};
}

} // namespace oslogger::device_id
