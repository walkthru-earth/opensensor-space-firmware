#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <os_wipe.h>
#include <sha256_stream.h>

// The `_ossync._tcp` TXT record (#172, owner decision 2026-12-17). It holds
// exactly three keys.
//
//   proto  the sync protocol version
//   thash  the first eight hex digits of
//          SHA-256("opensensor-mdns-thing-v1" || Thing id), never the id
//   fw     the firmware identity
//
// The factory MAC (`dev`) and the Thing id (`thing`) are not published to
// the LAN any more. A phone that knows its Thing id computes the same thash
// to pick its Thing, then reads the full id from HELLO after the token. A
// LAN peer that already knows a Thing id can still match it, so thash hides
// the id, it does not make the service unlinkable to it.
//
// Pure and host tested (tools/test_privacy.py).
namespace ossync::mdns {

inline constexpr std::string_view kThingHashDomain = "opensensor-mdns-thing-v1";
inline constexpr std::size_t kThingHashChars = 8;
using ThingHash = std::array<char, kThingHashChars + 1>;

// The TXT keys in record order. Nothing else goes into the record.
inline constexpr std::array<std::string_view, 3> kTxtKeys = {"proto", "thash",
                                                             "fw"};

// Writes the thash of `thing`. False, with an empty text, when SHA-256
// fails.
[[nodiscard]] inline bool thing_hash(std::string_view thing, ThingHash &out) {
  out[0] = '\0';
  opensensor::hash::Sha256Stream sha;
  if (!sha.begin())
    return false;
  sha.update({reinterpret_cast<const std::uint8_t *>(kThingHashDomain.data()),
              kThingHashDomain.size()});
  sha.update(
      {reinterpret_cast<const std::uint8_t *>(thing.data()), thing.size()});
  auto digest = sha.finish();
  if (!digest)
    return false;
  constexpr std::string_view kHex = "0123456789abcdef";
  for (std::size_t i = 0; i < kThingHashChars / 2; ++i) {
    out[2 * i] = kHex[(*digest)[i] >> 4];
    out[2 * i + 1] = kHex[(*digest)[i] & 0xfU];
  }
  out[kThingHashChars] = '\0';
  opensensor::wipe_bytes(*digest);
  return true;
}

// One TXT item, the shape of mdns_txt_item_t.
struct TxtItem {
  const char *key;
  const char *value;
};

// The record for `proto`, `thash` and `fw`. The strings must outlive the
// mDNS service.
[[nodiscard]] constexpr std::array<TxtItem, kTxtKeys.size()>
txt_items(const char *proto, const char *thash, const char *firmware) {
  return {{{.key = "proto", .value = proto},
           {.key = "thash", .value = thash},
           {.key = "fw", .value = firmware}}};
}

} // namespace ossync::mdns
