#pragma once

// The up. config keys (#144), as the Upload target section of
// docs/shared/ble-sync-protocol.md sets them. SET_CONFIG requests with up.
// keys, the draft and its commit, GET_CONFIG pages 8, 9, 10 and 12, and the
// committed target the upload engine loads (TargetSource).
//
// Pure. NVS, the CA files, the link state, the owner value rules, X.509
// parsing and the upload task sit behind Store and Host, so every rule is a
// host test. The logger runs every call but load() on the storage worker and
// load() on the upload task, under one mutex it owns. The object holds the
// draft, a working copy and the CA cache, about 27 KiB, so the device keeps
// it in PSRAM.
//
// Secrets (key id, secret, source.coop key and SAS) never appear in a page,
// a reply detail or a log line. Drafts and scratch copies are wiped through
// volatile stores when they are dropped.

#include "os_upload_engine.h"
#include "os_upload_lifecycle.h"
#include "os_upload_sigv4.h"
#include "os_upload_sts.h"
#include "os_upload_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload::conf {

// SET_CONFIG line rules (ble-sync-protocol.md, Keys).
inline constexpr std::size_t kMaxLine = 284;
// up.ca and up.az.sas take at most this much per line, continued with .add.
inline constexpr std::size_t kMaxPart = 256;
// up.ca, base64 of a PEM file.
inline constexpr std::size_t kMaxCaBase64 = 5464;
inline constexpr std::size_t kMaxCaPem = 4096;
inline constexpr std::size_t kMaxCaBlocks = 2;
// One CERTIFICATE block decodes to at most this much DER.
inline constexpr std::size_t kMaxCaDer = kMaxCaPem / 4 * 3;
inline constexpr std::size_t kMaxSourceUrl = 96;
inline constexpr std::size_t kMaxHostName = 64;
inline constexpr std::size_t kMaxHostUrl = 96;
inline constexpr std::size_t kMaxServiceAccount = 82;
inline constexpr std::size_t kMinServiceAccountPart = 2;
inline constexpr std::size_t kScKeyBytes = 40;
inline constexpr std::size_t kMinSecret = 8;
// NVS osup/cfg at its largest, an s3 target with every field at its widest.
inline constexpr std::size_t kCfgMax = 780;
// A draft with no up. request from its link for this long is dropped.
inline constexpr std::uint64_t kDraftIdleUs = 300'000'000;
// The GET_CONFIG page cap (ble::kMaxJson).
inline constexpr std::size_t kMaxPageJson = 480;

// Where a request came from. The draft belongs to one origin, peer and
// connection generation.
enum class Origin : std::uint8_t { Ble, Lan, Console };

// Caller::authenticated for a BLE request. The link the request arrived on
// (`request`) must still be the open one, read as the connection generation
// `before` and `after` reading `authenticated`, so a link that closed and a
// new one that authenticated in between never lends its state. `pin_mode` is
// a pairing mode that asks for a PIN, random or fixed.
[[nodiscard]] constexpr bool
ble_link_authenticated(std::uint32_t request, std::uint32_t before,
                       bool authenticated, std::uint32_t after, bool pin_mode) {
  return pin_mode && authenticated && before == request && after == request;
}

struct Caller {
  Origin origin = Origin::Ble;
  // The LAN session slot, 0 for BLE and the console.
  std::uint8_t peer = 0;
  // The link's connection generation when the request arrived.
  std::uint32_t generation = 0;
  // BLE only. The link is bonded and authenticated and the pairing mode is
  // random or fixed, so it may carry secrets.
  bool authenticated = false;

  [[nodiscard]] bool same_link(const Caller &other) const {
    return origin == other.origin && peer == other.peer &&
           generation == other.generation;
  }
};

// The reply, CONFIG for Ok or ERROR with the ble_sync.h code and a detail
// that is a static string, never request text.
enum class Code : std::uint8_t {
  Ok = 0,
  Busy = 7,
  Invalid = 12,
  NotOnThisLink = 13,
};

struct Reply {
  Code code = Code::Ok;
  std::string_view detail{};
};

// The live slot of a secret or of the CA file.
enum class Slot : std::uint8_t { None = 0, A = 1, B = 2 };

enum class [[nodiscard]] StoreError : std::uint8_t {
  // The key or file is not there.
  NotFound,
  // Anything else, including a value longer than the buffer.
  Io,
};

// NVS namespace osup and the CA files in /flash/osup/.
class Store {
public:
  // Reads one NVS blob. A value longer than `out` is Io.
  [[nodiscard]] virtual std::expected<std::size_t, StoreError>
  get(std::string_view key, std::span<std::uint8_t> out) = 0;
  // One nvs_set_blob and one nvs_commit. The caller reads it back.
  [[nodiscard]] virtual bool put(std::string_view key,
                                 std::span<const std::uint8_t> value) = 0;
  // A missing key is no error.
  [[nodiscard]] virtual bool erase(std::string_view key) = 0;
  // True when the flash volume is mounted and can hold a CA file.
  [[nodiscard]] virtual bool ca_available() = 0;
  // Removes a stale ca_<slot>.pem, writes ca_<slot>.tmp, syncs and closes
  // it, reads it back against the CRC-32 of `pem` and renames it.
  [[nodiscard]] virtual bool ca_write(Slot slot,
                                      std::span<const std::uint8_t> pem) = 0;
  [[nodiscard]] virtual std::expected<std::size_t, StoreError>
  ca_read(Slot slot, std::span<std::uint8_t> out) = 0;
  // A missing file is no error. A flash volume that is not mounted is one,
  // the file may still be there.
  [[nodiscard]] virtual bool ca_remove(Slot slot) = 0;
  // Removes every .tmp file in /flash/osup/.
  virtual void ca_clean() = 0;

protected:
  ~Store() = default;
};

enum class TestStart : std::uint8_t { Started, Busy };

// What the config side needs from the rest of the firmware.
class Host {
public:
  // owner.provider value rules, for up.host_name.
  [[nodiscard]] virtual bool provider_ok(std::string_view value) = 0;
  // owner.url value rules, for up.host_url and up.source_url.
  [[nodiscard]] virtual bool url_ok(std::string_view value) = 0;
  // One DER certificate parses as X.509.
  [[nodiscard]] virtual bool
  certificate_ok(std::span<const std::uint8_t> der) = 0;
  // owner.provider as stored. The bytes written to `out`.
  [[nodiscard]] virtual std::size_t owner_provider(std::span<char> out) = 0;
  // Trusted UTC seconds, 0 when the device has none.
  [[nodiscard]] virtual std::int64_t utc_s() = 0;
  // The link that holds the draft is still connected in the same generation.
  [[nodiscard]] virtual bool link_open(const Caller &owner) = 0;
  // up.test and up.retry go to the upload task.
  [[nodiscard]] virtual TestStart test() = 0;
  virtual void retry() = 0;
  // The committed target or up.on changed, wake the upload task.
  virtual void changed() = 0;

protected:
  ~Host() = default;
};

// up.kind of a draft or a committed target. None before the first up.kind.
enum class Kind : std::uint8_t {
  None = 0,
  S3 = 1,
  SourceCoop = 2,
  AzureSas = 3
};

// The non secret fields of a target, one per up. key. bucket holds
// up.s3.bucket, up.sc.account or up.az.container, account holds
// up.az.account, as StoredTarget does.
struct Plain {
  Kind kind = Kind::None;
  S3Flavor flavor = S3Flavor::Generic;
  AddressStyle style = AddressStyle::Path;
  CreateOnlyMode create_only = CreateOnlyMode::Auto;
  bool http_lan = false;
  TargetText<kMaxEndpoint> endpoint;
  TargetText<kMaxPublicEndpoint> public_endpoint;
  TargetText<kMaxRegion> region;
  TargetText<kMaxBucket> bucket;
  TargetText<kMaxProduct> product;
  TargetText<kMaxAzureAccount> account;
  TargetText<kMaxTargetPrefix> prefix;
  TargetText<kMaxSourceUrl> source_url;
  TargetText<kMaxHostName> host_name;
  TargetText<kMaxHostUrl> host_url;
  TargetText<kMaxServiceAccount> service_account;
};

// The four secrets, in NVS slot key order.
enum class SecretId : std::uint8_t { KeyId, Secret, ScKey, Sas };
inline constexpr std::size_t kSecrets = 4;

struct SecretMeta {
  Slot slot = Slot::None;
  std::uint16_t size = 0;
  std::uint32_t crc = 0;
};

struct CaMeta {
  Slot slot = Slot::None;
  std::uint16_t size = 0;
  std::uint32_t crc = 0;
  Digest sha256{};
};

// The committed target as NVS osup/cfg holds it.
struct Record {
  bool on = false;
  std::uint32_t gen = 0;
  Plain plain;
  std::array<SecretMeta, kSecrets> secrets{};
  CaMeta ca{};
  // The SAS se as Unix seconds, 0 when its stored access policy holds it.
  std::int64_t se = 0;
};

// Encodes `record` as osup/cfg, little endian with a CRC-32 at the end. The
// bytes written, at most kCfgMax. A record without a public endpoint has the
// bytes it had before that key, so an update and a step back both keep it.
[[nodiscard]] std::size_t encode_record(const Record &record,
                                        std::span<std::uint8_t, kCfgMax> out);
// False for a bad magic, version, length, value or CRC.
[[nodiscard]] bool decode_record(std::span<const std::uint8_t> in, Record &out);

// The NVS key of a secret slot, "s3kid_a" and so on. Empty for Slot::None.
[[nodiscard]] std::string_view slot_key(SecretId id, Slot slot);

// up.sc.service_account, "<owner>--<name>", each half 2 or more bytes of
// [a-z0-9-] with a letter or digit at each end and no "--", at most 82 bytes.
[[nodiscard]] bool service_account_ok(std::string_view value);
// up.sc.key, "sck_", 30 base62 characters, then the CRC-32 of those 30 in 6
// base62 digits (0-9A-Za-z), most significant first.
[[nodiscard]] bool sc_key_ok(std::string_view value);
// up.s3.secret, 8 to 128 bytes of printable ASCII without space.
[[nodiscard]] bool secret_ok(std::string_view value);

// Decodes RFC 4648 base64 (standard alphabet, '=' padding, no whitespace).
// The bytes written, or nothing for bad input or a short `out`.
[[nodiscard]] std::expected<std::size_t, StoreError>
base64_decode(std::string_view in, std::span<std::uint8_t> out);
// Decodes the body of one PEM block, the bytes between the header's line
// break and the footer, exactly as the pinned mbedtls_base64_decode
// (tf-psa-crypto/utilities/base64.c, Mbed TLS 4.1.1 in ESP-IDF 6.1.1) does
// for mbedtls_pem_read_buffer. Lines end in LF or CRLF. Spaces may stand
// only right before a line end or at the end of the body, so a line of only
// spaces is a line end. A space followed by base64 data on its line, a tab,
// a bare CR and any other byte are refused.
// At most two '=', only at the end, and whole quads. Bits below the last
// byte are ignored. The bytes written, or nothing for bad input or a short
// `out`.
[[nodiscard]] std::expected<std::size_t, StoreError>
pem_body_decode(std::string_view in, std::span<std::uint8_t> out);

// True for every detail Config::set answers, an up. key name or one of the
// fixed words, so the serial console may print it.
[[nodiscard]] bool known_detail(std::string_view detail);

class Config {
public:
  Config(Store &store, Host &host, Sha256 &hash)
      : store_(store), host_(host), hash_(hash) {}
  ~Config();
  Config(const Config &) = delete;
  Config &operator=(const Config &) = delete;

  // Reads osup/cfg, erases every slot key and CA file it does not name and
  // every .tmp, then checks the stored target and caches its CA.
  void boot();

  // One SET_CONFIG body whose lines hold an up. key.
  [[nodiscard]] Reply set(const Caller &caller, std::string_view body,
                          std::uint64_t mono_us);

  // GET_CONFIG pages 8, 9, 10 and 12 as compact JSON. The bytes written, 0
  // for another page or a short buffer.
  [[nodiscard]] std::size_t page(std::uint8_t number, std::span<char> out,
                                 std::uint64_t mono_us);

  // Drops a draft whose link closed or that waited 300 s.
  void service(std::uint64_t mono_us);

  [[nodiscard]] std::uint32_t generation() const { return committed_.gen; }
  // TargetSource::reloads. Moves each time the stored target is checked
  // again, so the engine drops a cached Damaged even when gen stays.
  [[nodiscard]] std::uint32_t reloads() const { return reloads_; }
  [[nodiscard]] bool on() const { return committed_.on; }
  [[nodiscard]] bool complete() const { return complete_; }
  // What load() would find, without reading the secrets. The upload task
  // runs only for Ready (#297).
  [[nodiscard]] TargetState target_state() const;
  // The page 11 `collection` of the committed target while no upload task
  // runs, with owner.provider and owner.url.
  [[nodiscard]] CollectionState
  collection_state(std::string_view owner_provider,
                   std::string_view owner_url) const;
  [[nodiscard]] bool draft_open() const { return draft_open_; }

  // TargetSource::load. Reads the secrets from their slots and checks each
  // CRC. The CA comes from the cache boot() and each commit fill.
  [[nodiscard]] std::expected<void, LoadError> load(StoredTarget &out);

private:
  struct Draft {
    Plain plain;
    // false keeps the stored secret, true takes the value here. A kind or
    // flavour change sets every one to an empty value, so the old secrets
    // are erased at commit.
    std::array<bool, kSecrets> secret_set{};
    TargetText<kAccessKeyIdMax> key_id;
    TargetText<kSecretKeyMax> secret;
    TargetText<kScKeyBytes> sc_key;
    TargetText<kMaxSas> sas;
    bool ca_set = false;
    TargetText<kMaxCaBase64> ca;
    void wipe();
  };

  void expire(std::uint64_t mono_us);
  void drop_draft();
  void open_draft(Draft &out) const;
  [[nodiscard]] Reply apply_line(Draft &work, std::string_view key,
                                 std::string_view value);
  // `keys_link` is an authenticated BLE link, one that may carry secrets.
  [[nodiscard]] Reply commit(Draft &work, std::optional<bool> turn_on,
                             bool keys_link);
  [[nodiscard]] Reply set_on(bool turn_on);
  [[nodiscard]] Reply forget();
  // `keys_dropped` lets a generic S3 commit go without key_id and secret,
  // the endpoint change of a link that may not carry secrets.
  [[nodiscard]] std::optional<std::string_view>
  check(Draft &work, bool at_commit, bool keys_dropped = false);
  [[nodiscard]] std::optional<std::string_view> check_ca(const Draft &work);
  [[nodiscard]] bool read_secret(const Record &record, SecretId id,
                                 std::span<char> out, std::size_t &size);
  [[nodiscard]] bool write_cfg(const Record &next, bool &landed);
  [[nodiscard]] bool read_stored();
  [[nodiscard]] bool erase_unnamed(const Record &record);
  void load_ca();
  void verify();

  Store &store_;
  Host &host_;
  Sha256 &hash_;

  Record committed_{};
  // osup/cfg could not be read or failed its CRC. Nothing uploads and
  // nothing is erased until a commit or a forget replaces it.
  bool damaged_ = false;
  // NVS could not be read, so committed_ may not be what osup/cfg holds and
  // its slots are unknown. A commit, up.on or up.forget reads cfg again
  // first and answers nvs while it still cannot (#284 review).
  bool unsure_ = false;
  bool complete_ = false;
  // verify() runs, see reloads().
  std::uint32_t reloads_ = 0;

  bool draft_open_ = false;
  Caller owner_{};
  std::uint64_t last_us_ = 0;
  Draft draft_{};
  Draft work_{};

  // The committed CA, decoded PEM with a NUL after it.
  std::array<char, kMaxCaPem + 1> ca_cache_{};
  std::size_t ca_size_ = 0;
  bool ca_ok_ = false;
  // Commit scratch, wiped after use.
  std::array<std::uint8_t, kMaxCaPem> pem_{};
  std::size_t pem_size_ = 0;
  std::array<std::uint8_t, kMaxCaDer> der_{};
  std::array<char, kMaxSas + 1> stored_secret_{};
  std::array<std::uint8_t, kCfgMax> cfg_new_{};
  std::array<std::uint8_t, kCfgMax> cfg_read_{};
  // The se of the SAS check() last passed, 0 when it has none.
  std::int64_t se_ = 0;
};

} // namespace opensensor::upload::conf
