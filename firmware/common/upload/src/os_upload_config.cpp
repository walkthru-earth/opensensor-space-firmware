#include "os_upload_config.h"

#include "os_crc32.h"
#include "os_upload_text.h"

#include <json_writer.h>
#include <os_js_text.h>
#include <os_wipe.h>

#include <algorithm>
#include <array>
#include <optional>

namespace opensensor::upload::conf {
namespace {

// ---- Keys -----------------------------------------------------------------

enum class K : std::uint8_t {
  On,
  Kind,
  Prefix,
  CreateOnly,
  Endpoint,
  PublicEndpoint,
  SourceUrl,
  HostName,
  HostUrl,
  Ca,
  CaAdd,
  Flavor,
  Region,
  Bucket,
  Style,
  HttpLan,
  KeyId,
  Secret,
  ScAccount,
  ScProduct,
  ScServiceAccount,
  ScKey,
  AzAccount,
  AzContainer,
  AzSas,
  AzSasAdd,
  Commit,
  Discard,
  Forget,
  Test,
  Retry,
};

// Which target a key belongs to (the Kinds column).
enum class Use : std::uint8_t { All, S3, S3AwsGeneric, S3Generic, Sc, Az };
enum class Role : std::uint8_t { Draft, Commit, On, Action };

struct Row {
  std::string_view name{};
  K key{};
  Use use{};
  Role role{};
  bool secret{};
};

constexpr std::array<Row, 31> kRows = {{
    {"up.on", K::On, Use::All, Role::On, false},
    {"up.kind", K::Kind, Use::All, Role::Draft, false},
    {"up.prefix", K::Prefix, Use::All, Role::Draft, false},
    {"up.create_only", K::CreateOnly, Use::All, Role::Draft, false},
    {"up.endpoint", K::Endpoint, Use::S3Generic, Role::Draft, false},
    {"up.public_endpoint", K::PublicEndpoint, Use::S3Generic, Role::Draft,
     false},
    {"up.source_url", K::SourceUrl, Use::All, Role::Draft, false},
    {"up.host_name", K::HostName, Use::All, Role::Draft, false},
    {"up.host_url", K::HostUrl, Use::All, Role::Draft, false},
    {"up.ca", K::Ca, Use::S3, Role::Draft, false},
    {"up.ca.add", K::CaAdd, Use::S3, Role::Draft, false},
    {"up.s3.flavor", K::Flavor, Use::S3, Role::Draft, false},
    {"up.s3.region", K::Region, Use::S3, Role::Draft, false},
    {"up.s3.bucket", K::Bucket, Use::S3, Role::Draft, false},
    {"up.s3.style", K::Style, Use::S3AwsGeneric, Role::Draft, false},
    {"up.s3.http_lan", K::HttpLan, Use::S3Generic, Role::Draft, false},
    {"up.s3.key_id", K::KeyId, Use::S3, Role::Draft, true},
    {"up.s3.secret", K::Secret, Use::S3, Role::Draft, true},
    {"up.sc.account", K::ScAccount, Use::Sc, Role::Draft, false},
    {"up.sc.product", K::ScProduct, Use::Sc, Role::Draft, false},
    {"up.sc.service_account", K::ScServiceAccount, Use::Sc, Role::Draft, false},
    {"up.sc.key", K::ScKey, Use::Sc, Role::Draft, true},
    {"up.az.account", K::AzAccount, Use::Az, Role::Draft, false},
    {"up.az.container", K::AzContainer, Use::Az, Role::Draft, false},
    {"up.az.sas", K::AzSas, Use::Az, Role::Draft, true},
    {"up.az.sas.add", K::AzSasAdd, Use::Az, Role::Draft, true},
    {"up.commit", K::Commit, Use::All, Role::Commit, false},
    {"up.discard", K::Discard, Use::All, Role::Action, false},
    {"up.forget", K::Forget, Use::All, Role::Action, false},
    {"up.test", K::Test, Use::All, Role::Action, false},
    {"up.retry", K::Retry, Use::All, Role::Action, false},
}};

const Row *find_row(std::string_view name) {
  const auto *row = std::ranges::find(kRows, name, &Row::name);
  return row == kRows.end() ? nullptr : row;
}

constexpr std::string_view name_of(K key) {
  const auto *row = std::ranges::find(kRows, key, &Row::key);
  return row == kRows.end() ? std::string_view{"up"} : row->name;
}

constexpr Reply invalid(std::string_view detail) {
  return {.code = Code::Invalid, .detail = detail};
}
constexpr Reply invalid(K key) { return invalid(name_of(key)); }

bool belongs(Use use, const Plain &p) {
  switch (use) {
  case Use::All:
    return true;
  case Use::S3:
    return p.kind == Kind::S3;
  case Use::S3AwsGeneric:
    return p.kind == Kind::S3 && p.flavor != S3Flavor::Gcs;
  case Use::S3Generic:
    return p.kind == Kind::S3 && p.flavor == S3Flavor::Generic;
  case Use::Sc:
    return p.kind == Kind::SourceCoop;
  case Use::Az:
    return p.kind == Kind::AzureSas;
  }
  return false;
}

// The secrets each kind stores, in SecretId order.
constexpr bool uses_secret(Kind kind, SecretId id) {
  switch (kind) {
  case Kind::S3:
    return id == SecretId::KeyId || id == SecretId::Secret;
  case Kind::SourceCoop:
    return id == SecretId::ScKey;
  case Kind::AzureSas:
    return id == SecretId::Sas;
  case Kind::None:
    return false;
  }
  return false;
}

constexpr std::array<SecretId, kSecrets> kSecretIds = {
    SecretId::KeyId, SecretId::Secret, SecretId::ScKey, SecretId::Sas};

// ---- Values ---------------------------------------------------------------

std::optional<bool> parse_bool(std::string_view v) {
  if (v == "1" || v == "true")
    return true;
  if (v == "0" || v == "false")
    return false;
  return std::nullopt;
}

std::optional<Kind> parse_kind(std::string_view v) {
  if (v == "s3")
    return Kind::S3;
  if (v == "sourcecoop")
    return Kind::SourceCoop;
  if (v == "azure_sas")
    return Kind::AzureSas;
  return std::nullopt;
}

constexpr std::string_view kind_name(Kind kind) {
  switch (kind) {
  case Kind::S3:
    return "s3";
  case Kind::SourceCoop:
    return "sourcecoop";
  case Kind::AzureSas:
    return "azure_sas";
  case Kind::None:
    break;
  }
  return {};
}

std::optional<S3Flavor> parse_flavor(std::string_view v) {
  if (v == "generic")
    return S3Flavor::Generic;
  if (v == "aws")
    return S3Flavor::Aws;
  if (v == "gcs")
    return S3Flavor::Gcs;
  return std::nullopt;
}

constexpr std::string_view flavor_name(S3Flavor f) {
  switch (f) {
  case S3Flavor::Aws:
    return "aws";
  case S3Flavor::Gcs:
    return "gcs";
  case S3Flavor::Generic:
    break;
  }
  return "generic";
}

std::optional<CreateOnlyMode> parse_create_only(std::string_view v) {
  if (v == "auto")
    return CreateOnlyMode::Auto;
  if (v == "header")
    return CreateOnlyMode::Header;
  if (v == "off")
    return CreateOnlyMode::Off;
  return std::nullopt;
}

constexpr std::string_view create_only_name(CreateOnlyMode m) {
  switch (m) {
  case CreateOnlyMode::Header:
    return "header";
  case CreateOnlyMode::Off:
    return "off";
  case CreateOnlyMode::Auto:
    break;
  }
  return "auto";
}

constexpr bool base64_char(char c) {
  return text::is_alnum(c) || c == '+' || c == '/' || c == '=';
}

constexpr bool sas_char(char c) {
  return text::is_alnum(c) || std::string_view{"%&=._~+/:-"}.contains(c);
}

constexpr bool lower_alnum(char c) {
  return text::is_lower(c) || text::is_digit(c);
}

bool slug_ok(std::string_view s) {
  return s.size() >= kMinServiceAccountPart && lower_alnum(s.front()) &&
         lower_alnum(s.back()) && s.find("--") == std::string_view::npos &&
         std::ranges::all_of(s,
                             [](char c) { return lower_alnum(c) || c == '-'; });
}

constexpr std::string_view kBase62 =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

template <std::size_t N>
[[nodiscard]] bool append(TargetText<N> &t, std::string_view value) {
  if (t.size + value.size() > N)
    return false;
  std::ranges::copy(value, t.data.begin() + t.size);
  t.size = static_cast<std::uint16_t>(t.size + value.size());
  return true;
}

template <std::size_t N> std::span<std::uint8_t> bytes_of(TargetText<N> &t) {
  return {reinterpret_cast<std::uint8_t *>(t.data.data()), N};
}

std::span<const std::uint8_t> bytes_of(std::string_view s) {
  return {reinterpret_cast<const std::uint8_t *>(s.data()), s.size()};
}

std::uint32_t crc_of(std::span<const std::uint8_t> data) {
  return crc::crc32_finish(crc::crc32_update(crc::kCrc32Init, data));
}

int base64_value(char c) {
  if (text::is_upper(c))
    return c - 'A';
  if (text::is_lower(c))
    return c - 'a' + 26;
  if (text::is_digit(c))
    return c - '0' + 52;
  if (c == '+')
    return 62;
  if (c == '/')
    return 63;
  return -1;
}

// RFC 4648 base64 with '=' padding and no whitespace, the up.ca wire form.
std::expected<std::size_t, StoreError> decode64(std::string_view in,
                                                std::span<std::uint8_t> out) {
  std::uint32_t acc = 0;
  std::size_t bits = 0;
  std::size_t quads = 0;
  std::size_t used = 0;
  std::size_t pad = 0;
  for (const char c : in) {
    ++quads;
    if (c == '=') {
      ++pad;
      continue;
    }
    const int v = base64_value(c);
    if (v < 0 || pad > 0)
      return std::unexpected(StoreError::Io);
    acc = (acc << 6) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (used == out.size())
        return std::unexpected(StoreError::Io);
      out[used++] = static_cast<std::uint8_t>((acc >> bits) & 0xffU);
    }
  }
  // Whole quads, at most two pad characters, and no stray low bits.
  if (quads % 4 != 0 || pad > 2 || (acc & ((1U << bits) - 1U)) != 0)
    return std::unexpected(StoreError::Io);
  return used;
}

// ---- osup/cfg -------------------------------------------------------------

constexpr std::array<std::uint8_t, 4> kMagic = {'O', 'S', 'U', 'P'};
constexpr std::uint8_t kCfgVersion = 1;
// Flag bit of an s3 generic record whose endpoint is followed by a public
// endpoint. Firmware before up.public_endpoint refuses the bit, so it calls
// the record damaged and erases nothing.
constexpr std::uint8_t kHasPublicEndpoint = 0x40;

class Out {
public:
  explicit Out(std::span<std::uint8_t> out) : out_(out) {}
  void u8(std::uint8_t v) {
    if (used_ < out_.size())
      out_[used_++] = v;
    else
      ok_ = false;
  }
  void u16(std::uint16_t v) {
    u8(static_cast<std::uint8_t>(v & 0xffU));
    u8(static_cast<std::uint8_t>(v >> 8));
  }
  void u32(std::uint32_t v) {
    for (int shift = 0; shift < 32; shift += 8)
      u8(static_cast<std::uint8_t>((v >> shift) & 0xffU));
  }
  void i64(std::int64_t v) {
    const auto u = static_cast<std::uint64_t>(v);
    for (int shift = 0; shift < 64; shift += 8)
      u8(static_cast<std::uint8_t>((u >> shift) & 0xffU));
  }
  void bytes(std::span<const std::uint8_t> b) {
    for (const std::uint8_t v : b)
      u8(v);
  }
  void text(std::string_view s) {
    u8(static_cast<std::uint8_t>(s.size()));
    bytes(bytes_of(s));
  }
  void secret(const SecretMeta &m) {
    u8(static_cast<std::uint8_t>(m.slot));
    u16(m.size);
    u32(m.crc);
  }
  [[nodiscard]] std::size_t size() const { return used_; }
  [[nodiscard]] bool ok() const { return ok_; }

private:
  std::span<std::uint8_t> out_;
  std::size_t used_ = 0;
  bool ok_ = true;
};

class In {
public:
  explicit In(std::span<const std::uint8_t> in) : in_(in) {}
  std::uint8_t u8() {
    if (used_ < in_.size())
      return in_[used_++];
    ok_ = false;
    return 0;
  }
  std::uint16_t u16() {
    const std::uint16_t lo = u8();
    return static_cast<std::uint16_t>(lo | (u8() << 8));
  }
  std::uint32_t u32() {
    std::uint32_t v = 0;
    for (int shift = 0; shift < 32; shift += 8)
      v |= static_cast<std::uint32_t>(u8()) << shift;
    return v;
  }
  std::int64_t i64() {
    std::uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 8)
      v |= static_cast<std::uint64_t>(u8()) << shift;
    return static_cast<std::int64_t>(v);
  }
  template <std::size_t N> void text(TargetText<N> &t) {
    const std::size_t n = u8();
    if (!ok_ || n > N || used_ + n > in_.size()) {
      ok_ = false;
      return;
    }
    const std::string_view s(reinterpret_cast<const char *>(in_.data()) + used_,
                             n);
    used_ += n;
    if (!t.set(s))
      ok_ = false;
  }
  Slot slot() {
    const std::uint8_t v = u8();
    if (v > 2)
      ok_ = false;
    return static_cast<Slot>(v);
  }
  void secret(SecretMeta &m) {
    m.slot = slot();
    m.size = u16();
    m.crc = u32();
  }
  [[nodiscard]] std::size_t size() const { return used_; }
  [[nodiscard]] bool ok() const { return ok_; }
  void fail() { ok_ = false; }

private:
  std::span<const std::uint8_t> in_;
  std::size_t used_ = 0;
  bool ok_ = true;
};

// The widest record of each kind, which the static_assert below checks.
constexpr std::size_t kHeader = 4 + 1 + 1 + 4 + 1 + 1;
constexpr std::size_t kMeta = 1 + 2 + 4;
constexpr std::size_t kCaMetaBytes = kMeta + kSha256Bytes;
constexpr std::size_t kAll = (1 + kMaxTargetPrefix) + (1 + kMaxSourceUrl) +
                             (1 + kMaxHostName) + (1 + kMaxHostUrl);
constexpr std::size_t kS3Max = kHeader + 2 * kMeta + kCaMetaBytes +
                               (1 + kMaxEndpoint) + (1 + kMaxPublicEndpoint) +
                               (1 + kMaxRegion) + (1 + kMaxBucket) + kAll + 4;
constexpr std::size_t kScMax = kHeader + kMeta + (1 + kMaxScAccount) +
                               (1 + kMaxProduct) + (1 + kMaxServiceAccount) +
                               kAll + 4;
constexpr std::size_t kAzMax =
    kHeader + kMeta + 8 + (1 + kMaxAzureAccount) + (1 + kMaxBucket) + kAll + 4;
static_assert(kS3Max <= kCfgMax && kScMax <= kCfgMax && kAzMax <= kCfgMax);
static_assert(kS3Max == 780 && kScMax == 600 && kAzMax == 508);

} // namespace

// ---- Public helpers -------------------------------------------------------

std::size_t encode_record(const Record &r,
                          std::span<std::uint8_t, kCfgMax> out) {
  Out o(out);
  o.bytes(kMagic);
  o.u8(kCfgVersion);
  o.u8(r.on ? 1 : 0);
  o.u32(r.gen);
  const Plain &p = r.plain;
  const bool public_endpoint = p.public_endpoint.size != 0;
  o.u8(static_cast<std::uint8_t>(p.kind));
  o.u8(static_cast<std::uint8_t>(
      static_cast<unsigned>(p.flavor) |
      (p.style == AddressStyle::VirtualHost ? 0x04U : 0U) |
      (static_cast<unsigned>(p.create_only) << 3) | (p.http_lan ? 0x20U : 0U) |
      (public_endpoint ? kHasPublicEndpoint : 0U)));
  const auto all = [&] {
    o.text(p.prefix.view());
    o.text(p.source_url.view());
    o.text(p.host_name.view());
    o.text(p.host_url.view());
  };
  const auto meta = [&](SecretId id) {
    o.secret(r.secrets[static_cast<std::size_t>(id)]);
  };
  switch (p.kind) {
  case Kind::S3:
    meta(SecretId::KeyId);
    meta(SecretId::Secret);
    o.secret({.slot = r.ca.slot, .size = r.ca.size, .crc = r.ca.crc});
    o.bytes(r.ca.sha256);
    o.text(p.endpoint.view());
    if (public_endpoint)
      o.text(p.public_endpoint.view());
    o.text(p.region.view());
    o.text(p.bucket.view());
    all();
    break;
  case Kind::SourceCoop:
    meta(SecretId::ScKey);
    o.text(p.bucket.view());
    o.text(p.product.view());
    o.text(p.service_account.view());
    all();
    break;
  case Kind::AzureSas:
    meta(SecretId::Sas);
    o.i64(r.se);
    o.text(p.account.view());
    o.text(p.bucket.view());
    all();
    break;
  case Kind::None:
    break;
  }
  if (!o.ok() || o.size() + 4 > out.size())
    return 0;
  const std::uint32_t crc = crc_of(out.first(o.size()));
  o.u32(crc);
  return o.ok() ? o.size() : 0;
}

bool decode_record(std::span<const std::uint8_t> in, Record &out) {
  opensensor::wipe_bytes(out);
  if (in.size() < kHeader + 4 || in.size() > kCfgMax)
    return false;
  const auto body = in.first(in.size() - 4);
  In tail(in.subspan(in.size() - 4));
  if (crc_of(body) != tail.u32())
    return false;
  In i(body);
  std::array<std::uint8_t, kMagic.size()> magic{};
  std::ranges::generate(magic, [&] { return i.u8(); });
  if (magic != kMagic)
    return false;
  if (i.u8() != kCfgVersion)
    return false;
  const std::uint8_t on = i.u8();
  out.on = on == 1;
  out.gen = i.u32();
  const std::uint8_t kind = i.u8();
  const std::uint8_t flags = i.u8();
  if (on > 1 || kind > 3 || (flags & 0x03U) > 2 || ((flags >> 3) & 0x03U) > 2 ||
      (flags & 0x80U) != 0)
    return false;
  const bool public_endpoint = (flags & kHasPublicEndpoint) != 0;
  Plain &p = out.plain;
  p.kind = static_cast<Kind>(kind);
  p.flavor = static_cast<S3Flavor>(flags & 0x03U);
  p.style = (flags & 0x04U) ? AddressStyle::VirtualHost : AddressStyle::Path;
  p.create_only = static_cast<CreateOnlyMode>((flags >> 3) & 0x03U);
  p.http_lan = (flags & 0x20U) != 0;
  if (public_endpoint && (p.kind != Kind::S3 || p.flavor != S3Flavor::Generic))
    return false;
  const auto all = [&] {
    i.text(p.prefix);
    i.text(p.source_url);
    i.text(p.host_name);
    i.text(p.host_url);
  };
  const auto meta = [&](SecretId id) {
    i.secret(out.secrets[static_cast<std::size_t>(id)]);
  };
  switch (p.kind) {
  case Kind::S3: {
    meta(SecretId::KeyId);
    meta(SecretId::Secret);
    SecretMeta ca{};
    i.secret(ca);
    out.ca = {.slot = ca.slot, .size = ca.size, .crc = ca.crc, .sha256 = {}};
    std::ranges::generate(out.ca.sha256, [&] { return i.u8(); });
    i.text(p.endpoint);
    if (public_endpoint) {
      i.text(p.public_endpoint);
      if (p.public_endpoint.size == 0)
        i.fail();
    }
    i.text(p.region);
    i.text(p.bucket);
    all();
    break;
  }
  case Kind::SourceCoop:
    meta(SecretId::ScKey);
    i.text(p.bucket);
    i.text(p.product);
    i.text(p.service_account);
    all();
    break;
  case Kind::AzureSas:
    meta(SecretId::Sas);
    out.se = i.i64();
    i.text(p.account);
    i.text(p.bucket);
    all();
    break;
  case Kind::None:
    if (out.on)
      return false;
    break;
  }
  if (!i.ok() || i.size() != body.size()) {
    opensensor::wipe_bytes(out);
    return false;
  }
  return true;
}

std::string_view slot_key(SecretId id, Slot slot) {
  static constexpr std::array<std::array<std::string_view, 2>, kSecrets> keys =
      {{{"s3kid_a", "s3kid_b"},
        {"s3sec_a", "s3sec_b"},
        {"sckey_a", "sckey_b"},
        {"azsas_a", "azsas_b"}}};
  if (slot == Slot::None)
    return {};
  return keys[static_cast<std::size_t>(id)][static_cast<std::size_t>(slot) - 1];
}

bool service_account_ok(std::string_view v) {
  const std::size_t split = v.find("--");
  if (v.size() > kMaxServiceAccount || split == std::string_view::npos)
    return false;
  return slug_ok(v.substr(0, split)) && slug_ok(v.substr(split + 2));
}

bool sc_key_ok(std::string_view v) {
  if (v.size() != kScKeyBytes || !v.starts_with("sck_"))
    return false;
  const std::string_view body = v.substr(4, 30);
  const std::string_view check = v.substr(34);
  const auto base62 = [](char c) { return text::is_alnum(c); };
  if (!std::ranges::all_of(body, base62) || !std::ranges::all_of(check, base62))
    return false;
  std::uint64_t crc = crc_of(bytes_of(body));
  std::array<char, 6> digits{};
  for (std::size_t i = digits.size(); i > 0; --i) {
    digits[i - 1] = kBase62[crc % 62];
    crc /= 62;
  }
  return std::string_view(digits.data(), digits.size()) == check;
}

bool secret_ok(std::string_view v) {
  return v.size() >= kMinSecret && v.size() <= kSecretKeyMax &&
         std::ranges::all_of(v, text::is_graph);
}

std::expected<std::size_t, StoreError>
base64_decode(std::string_view in, std::span<std::uint8_t> out) {
  return decode64(in, out);
}

std::expected<std::size_t, StoreError>
pem_body_decode(std::string_view in, std::span<std::uint8_t> out) {
  // The first pass of mbedtls_base64_decode, with the bytes written as it
  // goes. The second pass of mbedtls only repeats the first one's verdict.
  std::uint32_t acc = 0;
  std::size_t bits = 0;
  std::size_t count = 0; // digits and '=', every other byte is skipped
  std::size_t equals = 0;
  std::size_t used = 0;
  for (std::size_t i = 0; i < in.size(); ++i) {
    bool spaces = false;
    while (i < in.size() && in[i] == ' ') {
      ++i;
      spaces = true;
    }
    if (i == in.size())
      break; // spaces at the end of the body
    if (in[i] == '\r' && i + 1 < in.size() && in[i + 1] == '\n') {
      ++i; // CRLF, the loop steps over the LF
      continue;
    }
    if (in[i] == '\n')
      continue;
    // Spaces followed by data on the same line, a tab or a bare CR.
    if (spaces)
      return std::unexpected(StoreError::Io);
    ++count;
    if (in[i] == '=') {
      if (++equals > 2)
        return std::unexpected(StoreError::Io);
      continue;
    }
    const int v = base64_value(in[i]);
    if (v < 0 || equals != 0)
      return std::unexpected(StoreError::Io);
    acc = (acc << 6) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (used == out.size())
        return std::unexpected(StoreError::Io);
      out[used++] = static_cast<std::uint8_t>((acc >> bits) & 0xffU);
    }
  }
  // Whole quads. With at most two '=' this also refuses a lone digit in the
  // last quad. Low bits below the last byte are ignored, as mbedtls does.
  if (count % 4 != 0)
    return std::unexpected(StoreError::Io);
  return used;
}

bool known_detail(std::string_view detail) {
  static constexpr std::array<std::string_view, 13> kWords = {
      "up-mixed",    "up-shape",    "ble-only", "ble-auth",  "up-draft",
      "up-no-draft", "up-test",     "nvs",      "malformed", "line-too-long",
      "no-equals",   "unknown-key", "empty"};
  return find_row(detail) != nullptr ||
         std::ranges::find(kWords, detail) != kWords.end();
}

// ---- Config ---------------------------------------------------------------

void Config::Draft::wipe() { opensensor::wipe_bytes(*this); }

Config::~Config() {
  draft_.wipe();
  work_.wipe();
  opensensor::wipe_bytes(stored_secret_);
  opensensor::wipe_bytes(pem_);
  opensensor::wipe_bytes(der_);
}

void Config::drop_draft() {
  draft_.wipe();
  draft_open_ = false;
  owner_ = {};
}

void Config::expire(std::uint64_t mono_us) {
  if (draft_open_ &&
      (mono_us - last_us_ >= kDraftIdleUs || !host_.link_open(owner_)))
    drop_draft();
}

void Config::service(std::uint64_t mono_us) { expire(mono_us); }

void Config::open_draft(Draft &out) const {
  out.wipe();
  if (!damaged_)
    out.plain = committed_.plain;
}

bool Config::read_secret(const Record &record, SecretId id, std::span<char> out,
                         std::size_t &size) {
  size = 0;
  const SecretMeta &m = record.secrets[static_cast<std::size_t>(id)];
  if (m.slot == Slot::None)
    return false;
  const std::span<std::uint8_t> bytes(
      reinterpret_cast<std::uint8_t *>(out.data()), out.size());
  const auto got = store_.get(slot_key(id, m.slot), bytes);
  if (!got || *got != m.size || crc_of(bytes.first(*got)) != m.crc) {
    opensensor::wipe_span(std::as_writable_bytes(out));
    return false;
  }
  size = *got;
  return true;
}

bool Config::erase_unnamed(const Record &record) {
  bool all = true;
  for (const SecretId id : kSecretIds)
    for (const Slot slot : {Slot::A, Slot::B})
      if (record.secrets[static_cast<std::size_t>(id)].slot != slot)
        all = store_.erase(slot_key(id, slot)) && all;
  for (const Slot slot : {Slot::A, Slot::B})
    if (record.ca.slot != slot)
      all = store_.ca_remove(slot) && all;
  return all;
}

void Config::load_ca() {
  opensensor::wipe_bytes(ca_cache_);
  ca_size_ = 0;
  ca_ok_ = committed_.ca.slot == Slot::None;
  if (ca_ok_ || damaged_)
    return;
  const std::span<std::uint8_t> bytes(
      reinterpret_cast<std::uint8_t *>(ca_cache_.data()), kMaxCaPem);
  const auto got = store_.ca_read(committed_.ca.slot, bytes);
  Digest digest{};
  if (got && *got == committed_.ca.size &&
      crc_of(bytes.first(*got)) == committed_.ca.crc &&
      sha256(hash_, bytes.first(*got), digest) &&
      digest == committed_.ca.sha256) {
    ca_size_ = *got;
    ca_cache_[ca_size_] = '\0';
    ca_ok_ = true;
    return;
  }
  opensensor::wipe_bytes(ca_cache_);
}

void Config::verify() {
  // The engine loads again on the next step, so whatever this finds reaches
  // it without a new gen (#284 review).
  ++reloads_;
  complete_ = false;
  if (damaged_ || committed_.plain.kind == Kind::None)
    return;
  open_draft(work_);
  bool loaded = true;
  const auto keep = [&](SecretId id, auto &text) {
    std::size_t size = 0;
    if (!uses_secret(committed_.plain.kind, id))
      return;
    if (!read_secret(committed_, id,
                     std::span(text.data.data(), text.data.size() - 1), size))
      loaded = false;
    text.size = static_cast<std::uint16_t>(size);
  };
  keep(SecretId::KeyId, work_.key_id);
  keep(SecretId::Secret, work_.secret);
  keep(SecretId::ScKey, work_.sc_key);
  keep(SecretId::Sas, work_.sas);
  complete_ = loaded && !check(work_, false);
  work_.wipe();
}

bool Config::read_stored() {
  damaged_ = false;
  opensensor::wipe_bytes(committed_);
  const auto got = store_.get("cfg", cfg_read_);
  unsure_ = !got && got.error() != StoreError::NotFound;
  if (unsure_ ||
      (got && !decode_record(std::span(cfg_read_).first(*got), committed_))) {
    opensensor::wipe_bytes(committed_);
    damaged_ = true;
  }
  load_ca();
  verify();
  // Only a whole target, or no target at all, lets the slots it does not
  // name go. One whose slot fails its length or CRC keeps every slot.
  if (!damaged_ &&
      (committed_.plain.kind == Kind::None || (complete_ && ca_ok_)))
    (void)erase_unnamed(committed_);
  return !unsure_;
}

void Config::boot() {
  store_.ca_clean();
  (void)read_stored();
}

TargetState Config::target_state() const {
  if (damaged_)
    return TargetState::Damaged;
  if (committed_.plain.kind == Kind::None)
    return TargetState::None;
  // check() in verify() covers the CA file too.
  return complete_ ? TargetState::Ready : TargetState::Damaged;
}

CollectionState Config::collection_state(std::string_view owner_provider,
                                         std::string_view owner_url) const {
  if (target_state() != TargetState::Ready)
    return CollectionState::NoTarget;
  const Plain &p = committed_.plain;
  return upload::collection_state(p.host_name.view(), p.host_url.view(),
                                  p.source_url.view(), owner_provider,
                                  owner_url);
}

std::expected<void, LoadError> Config::load(StoredTarget &out) {
  out.wipe();
  if (damaged_)
    return std::unexpected(LoadError::Damaged);
  const Plain &p = committed_.plain;
  if (p.kind == Kind::None)
    return std::unexpected(LoadError::NoTarget);
  if (!complete_)
    return std::unexpected(LoadError::Damaged);
  out.kind = p.kind == Kind::S3           ? TargetKind::S3
             : p.kind == Kind::SourceCoop ? TargetKind::SourceCoop
                                          : TargetKind::AzureSas;
  out.flavor = p.flavor;
  out.style = p.style;
  out.create_only = p.create_only;
  out.http_lan = p.http_lan;
  bool ok =
      out.endpoint.set(p.endpoint.view()) &&
      out.public_endpoint.set(p.public_endpoint.view()) &&
      out.region.set(p.region.view()) && out.bucket.set(p.bucket.view()) &&
      out.product.set(p.product.view()) && out.account.set(p.account.view()) &&
      out.prefix.set(p.prefix.view()) &&
      out.source_url.set(p.source_url.view()) &&
      out.host_name.set(p.host_name.view()) &&
      out.host_url.set(p.host_url.view()) &&
      out.service_account.set(p.service_account.view());
  const auto secret = [&](SecretId id, auto &text) {
    if (!ok || !uses_secret(p.kind, id))
      return;
    std::size_t size = 0;
    ok = read_secret(committed_, id,
                     std::span(text.data.data(), text.data.size() - 1), size);
    text.size = static_cast<std::uint16_t>(size);
  };
  secret(SecretId::KeyId, out.key_id);
  secret(SecretId::Secret, out.secret);
  secret(SecretId::ScKey, out.sc_key);
  secret(SecretId::Sas, out.sas);
  if (ok && committed_.ca.slot != Slot::None)
    ok = ca_ok_ && out.ca_pem.set({ca_cache_.data(), ca_size_});
  if (!ok) {
    out.wipe();
    return std::unexpected(LoadError::Damaged);
  }
  return {};
}

// ---- Requests -------------------------------------------------------------

Reply Config::apply_line(Draft &w, std::string_view key,
                         std::string_view value) {
  const Row *row = find_row(key);
  if (!row)
    return invalid("unknown-key");
  Plain &p = w.plain;
  // A new kind or flavour starts a fresh target. The all keys stay, every
  // other key goes back to its default and every stored secret and the CA
  // are marked for erase.
  const auto reset = [&](Kind kind, S3Flavor flavor) {
    TargetText<kMaxTargetPrefix> prefix = p.prefix;
    TargetText<kMaxSourceUrl> source_url = p.source_url;
    TargetText<kMaxHostName> host_name = p.host_name;
    TargetText<kMaxHostUrl> host_url = p.host_url;
    const CreateOnlyMode create_only = p.create_only;
    w.wipe();
    p.kind = kind;
    p.flavor = flavor;
    p.create_only = create_only;
    p.prefix = prefix;
    p.source_url = source_url;
    p.host_name = host_name;
    p.host_url = host_url;
    if (kind == Kind::S3)
      (void)p.region.set(kDefaultRegion);
    w.secret_set.fill(true);
    w.ca_set = true;
  };
  if (row->key == K::Kind) {
    const auto kind = parse_kind(value);
    if (!kind)
      return invalid(K::Kind);
    if (*kind != p.kind)
      reset(*kind, S3Flavor::Generic);
    return {};
  }
  if (!belongs(row->use, p))
    return invalid(row->name);
  const auto store = [&](auto &text, bool good) {
    if (!good || !text.set(value))
      return invalid(row->name);
    return Reply{};
  };
  const auto set_secret = [&](SecretId id, auto &text, bool good) {
    w.secret_set[static_cast<std::size_t>(id)] = true;
    return store(text, good);
  };
  switch (row->key) {
  case K::Flavor: {
    const auto flavor = parse_flavor(value);
    if (!flavor)
      return invalid(K::Flavor);
    if (*flavor != p.flavor)
      reset(Kind::S3, *flavor);
    return {};
  }
  case K::Prefix:
    return store(p.prefix, target_prefix_ok(value));
  case K::CreateOnly: {
    const auto mode = parse_create_only(value);
    if (!mode)
      return invalid(K::CreateOnly);
    p.create_only = *mode;
    return {};
  }
  case K::Endpoint:
    return store(p.endpoint,
                 value.empty() || parse_endpoint(value).has_value());
  case K::PublicEndpoint:
    return store(p.public_endpoint, value.empty() || public_endpoint_ok(value));
  case K::SourceUrl:
    return store(p.source_url,
                 value.empty() ||
                     (value.size() <= kMaxSourceUrl && host_.url_ok(value)));
  case K::HostName:
    return store(p.host_name, value.empty() || (value.size() <= kMaxHostName &&
                                                host_.provider_ok(value)));
  case K::HostUrl:
    return store(p.host_url, value.empty() || (value.size() <= kMaxHostUrl &&
                                               host_.url_ok(value)));
  case K::Ca:
    w.ca_set = true;
    // No flash volume, nowhere to keep a CA.
    return store(w.ca, value.size() <= kMaxPart &&
                           std::ranges::all_of(value, base64_char) &&
                           (value.empty() || store_.ca_available()));
  case K::CaAdd:
    // An .add continues a value this draft set, never the stored one.
    if (!w.ca_set || value.empty() || value.size() > kMaxPart ||
        !std::ranges::all_of(value, base64_char) || !append(w.ca, value))
      return invalid(K::Ca);
    return {};
  case K::Region:
    return store(p.region, region_ok(value));
  case K::Bucket:
    return store(p.bucket, s3_bucket_ok(value, p.flavor));
  case K::Style:
    if (value == "path")
      p.style = AddressStyle::Path;
    else if (value == "virtual")
      p.style = AddressStyle::VirtualHost;
    else
      return invalid(K::Style);
    return {};
  case K::HttpLan: {
    const auto flag = parse_bool(value);
    if (!flag)
      return invalid(K::HttpLan);
    p.http_lan = *flag;
    return {};
  }
  case K::KeyId:
    return set_secret(SecretId::KeyId, w.key_id, key_id_ok(value));
  case K::Secret:
    return set_secret(SecretId::Secret, w.secret, secret_ok(value));
  case K::ScAccount:
    return store(p.bucket, sc_account_ok(value));
  case K::ScProduct:
    return store(p.product, product_ok(value));
  case K::ScServiceAccount:
    return store(p.service_account, service_account_ok(value));
  case K::ScKey:
    return set_secret(SecretId::ScKey, w.sc_key, sc_key_ok(value));
  case K::AzAccount:
    return store(p.account, azure_account_ok(value));
  case K::AzContainer:
    return store(p.bucket, container_ok(value));
  case K::AzSas:
    return set_secret(SecretId::Sas, w.sas,
                      value.size() <= kMaxPart &&
                          std::ranges::all_of(value, sas_char));
  case K::AzSasAdd:
    if (!w.secret_set[static_cast<std::size_t>(SecretId::Sas)] ||
        value.empty() || value.size() > kMaxPart ||
        !std::ranges::all_of(value, sas_char) || !append(w.sas, value))
      return invalid(K::AzSas);
    return {};
  default:
    break;
  }
  return invalid(row->name);
}

std::optional<std::string_view> Config::check_ca(const Draft &w) {
  pem_size_ = 0;
  if (!w.ca_set)
    // The stored CA stays. It must still read back with its CRC.
    return committed_.ca.slot != Slot::None && !ca_ok_
               ? std::optional(name_of(K::Ca))
               : std::nullopt;
  if (w.ca.size == 0)
    return std::nullopt;
  const auto bad = std::optional(name_of(K::Ca));
  if (w.ca.size > kMaxCaBase64 || !store_.ca_available())
    return bad;
  const auto decoded = base64_decode(w.ca.view(), pem_);
  if (!decoded || *decoded == 0)
    return bad;
  pem_size_ = *decoded;
  constexpr std::string_view kBegin = "-----BEGIN CERTIFICATE-----";
  constexpr std::string_view kEnd = "-----END CERTIFICATE-----";
  std::string_view rest(reinterpret_cast<const char *>(pem_.data()), pem_size_);
  const auto space = [](char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
  };
  std::size_t blocks = 0;
  while (true) {
    while (!rest.empty() && space(rest.front()))
      rest.remove_prefix(1);
    if (rest.empty())
      break;
    if (!rest.starts_with(kBegin) || ++blocks > kMaxCaBlocks)
      return bad;
    rest.remove_prefix(kBegin.size());
    // The TLS client parses the stored PEM, and the pinned mbedtls reader
    // (tf-psa-crypto/utilities/pem.c) wants a line break after the header,
    // with at most one space and one CR before it.
    if (rest.starts_with(' '))
      rest.remove_prefix(1);
    if (rest.starts_with('\r'))
      rest.remove_prefix(1);
    if (!rest.starts_with('\n'))
      return bad;
    rest.remove_prefix(1);
    const std::size_t end = rest.find(kEnd);
    if (end == std::string_view::npos)
      return bad;
    // The body as mbedtls_pem_read_buffer hands it to mbedtls_base64_decode.
    const auto der = pem_body_decode(rest.substr(0, end), der_);
    const bool good =
        der && *der > 0 && host_.certificate_ok(std::span(der_).first(*der));
    opensensor::wipe_bytes(der_);
    if (!good)
      return bad;
    rest.remove_prefix(end + kEnd.size());
  }
  return blocks == 0 ? bad : std::nullopt;
}

std::optional<std::string_view> Config::check(Draft &w, bool at_commit,
                                              bool keys_dropped) {
  const Plain &p = w.plain;
  const auto bad = [](K key) { return std::optional(name_of(key)); };
  if (p.kind == Kind::None)
    return bad(K::Kind);
  const bool s3 = p.kind == Kind::S3;
  const bool generic = s3 && p.flavor == S3Flavor::Generic;
  Endpoint endpoint{};
  if (generic) {
    const auto e = parse_endpoint(p.endpoint.view());
    if (p.endpoint.size == 0 || !e)
      return bad(K::Endpoint);
    endpoint = *e;
    if (p.public_endpoint.size != 0 &&
        !public_endpoint_ok(p.public_endpoint.view()))
      return bad(K::PublicEndpoint);
    if (endpoint.scheme == Scheme::Http &&
        (!p.http_lan || !rfc1918_ipv4(endpoint.host)))
      return bad(K::HttpLan);
  }
  if (s3) {
    if (!region_ok(p.region.view()))
      return bad(K::Region);
    if (!s3_bucket_ok(p.bucket.view(), p.flavor))
      return bad(K::Bucket);
    if (p.style == AddressStyle::VirtualHost &&
        (p.flavor == S3Flavor::Gcs ||
         p.bucket.view().find('.') != std::string_view::npos ||
         ipv4_literal(endpoint.host)))
      return bad(K::Style);
    if (!keys_dropped && !key_id_ok(w.key_id.view()))
      return bad(K::KeyId);
    if (!keys_dropped && !secret_ok(w.secret.view()))
      return bad(K::Secret);
  }
  se_ = 0;
  if (p.kind == Kind::SourceCoop) {
    if (!sc_account_ok(p.bucket.view()))
      return bad(K::ScAccount);
    if (!product_ok(p.product.view()))
      return bad(K::ScProduct);
    if (!service_account_ok(p.service_account.view()))
      return bad(K::ScServiceAccount);
    if (!sc_key_ok(w.sc_key.view()))
      return bad(K::ScKey);
  }
  if (p.kind == Kind::AzureSas) {
    if (!azure_account_ok(p.account.view()))
      return bad(K::AzAccount);
    if (!container_ok(p.bucket.view()))
      return bad(K::AzContainer);
    const auto sas = validate_sas(w.sas.view(), at_commit ? host_.utc_s() : 0);
    if (!sas)
      return bad(K::AzSas);
    se_ = sas->expires_utc_s;
  }
  if (s3) {
    if (at_commit) {
      if (const auto ca = check_ca(w))
        return ca;
    } else if (committed_.ca.slot != Slot::None && !ca_ok_) {
      return bad(K::Ca);
    }
  }
  // At source.coop the first segment of the prefix is the product.
  if (!target_prefix_ok(p.prefix.view()) ||
      (p.prefix.size == 0 &&
       reads_at_source_coop(p.public_endpoint.view(), endpoint)))
    return bad(K::Prefix);
  if (p.host_name.size != 0 && !host_.provider_ok(p.host_name.view()))
    return bad(K::HostName);
  if ((p.host_name.size != 0 && p.host_url.size == 0) ||
      (p.host_url.size != 0 && !host_.url_ok(p.host_url.view())))
    return bad(K::HostUrl);
  if (p.source_url.size != 0 && !host_.url_ok(p.source_url.view()))
    return bad(K::SourceUrl);
  if (at_commit && p.host_name.size != 0 && p.source_url.size == 0) {
    std::array<char, kMaxHostName + 1> owner{};
    const std::size_t n = host_.owner_provider(owner);
    // The engine's and the Collection builder's mirror rule (#287).
    if (!js::same_provider_name(
            p.host_name.view(),
            std::string_view(owner.data(), std::min(n, kMaxHostName))))
      return bad(K::SourceUrl);
  }
  // The engine's own rule set, so a commit never stores a target the engine
  // refuses. Every case above already covers it.
  const Target t{.kind = p.kind == Kind::S3           ? TargetKind::S3
                         : p.kind == Kind::SourceCoop ? TargetKind::SourceCoop
                                                      : TargetKind::AzureSas,
                 .flavor = p.flavor,
                 .endpoint = p.endpoint.view(),
                 .public_endpoint = p.public_endpoint.view(),
                 .region = p.region.view(),
                 .bucket = p.bucket.view(),
                 .product = p.product.view(),
                 .account = p.account.view(),
                 .style = p.style,
                 .prefix = p.prefix.view(),
                 .create_only = p.create_only,
                 .public_url_base = {},
                 .allow_http_lan = p.http_lan};
  if (const auto resolved = validate_target(t); !resolved) {
    switch (resolved.error()) {
    case TargetError::HttpRefused:
      return bad(K::HttpLan);
    case TargetError::BadPublicEndpoint:
      return bad(K::PublicEndpoint);
    case TargetError::BadRegion:
      return bad(K::Region);
    case TargetError::BadStyle:
      return bad(K::Style);
    case TargetError::BadPrefix:
      return bad(K::Prefix);
    default:
      return bad(K::Kind);
    }
  }
  return std::nullopt;
}

bool Config::write_cfg(const Record &next, bool &landed) {
  landed = false;
  const std::size_t n = encode_record(next, cfg_new_);
  if (n == 0)
    return false;
  const auto wrote = std::span<const std::uint8_t>(cfg_new_).first(n);
  if (store_.put("cfg", wrote)) {
    const auto back = store_.get("cfg", cfg_read_);
    if (back && std::ranges::equal(std::span(cfg_read_).first(*back), wrote)) {
      landed = true;
      unsure_ = false;
      return true;
    }
  }
  // A failed or uncertain write. What NVS holds now is the stored target,
  // old or new. Unreadable, nothing is erased, and the next commit, up.on,
  // up.forget or boot reads it again before it acts.
  const auto back = store_.get("cfg", cfg_read_);
  if (!back) {
    unsure_ = true;
    return false;
  }
  const auto found = std::span<const std::uint8_t>(cfg_read_).first(*back);
  Record record{};
  if (!decode_record(found, record)) {
    unsure_ = true;
    return false;
  }
  unsure_ = false;
  landed = std::ranges::equal(found, wrote);
  if (!landed) {
    committed_ = record;
    damaged_ = false;
    (void)erase_unnamed(record);
    load_ca();
    verify();
  }
  opensensor::wipe_bytes(record);
  return landed;
}

Reply Config::commit(Draft &w, std::optional<bool> turn_on, bool keys_link) {
  const Kind kind = w.plain.kind;
  const bool same_kind = !damaged_ && kind == committed_.plain.kind &&
                         w.plain.flavor == committed_.plain.flavor;
  // Lead decision 2026-12-17 (#284 review). A generic S3 endpoint that moves
  // over LAN, the console or an open BLE link drops key_id and secret in the
  // same commit, so stored keys never sign for a host that was not named on
  // a link that may carry them. The target is left incomplete until the app
  // sends the keys over authenticated BLE, which may keep them.
  const bool drop_keys =
      same_kind && !keys_link && kind == Kind::S3 &&
      w.plain.flavor == S3Flavor::Generic &&
      w.plain.endpoint.view() != committed_.plain.endpoint.view();
  const auto dropped = [&](SecretId id) {
    return drop_keys && (id == SecretId::KeyId || id == SecretId::Secret);
  };
  if (drop_keys && turn_on.value_or(false))
    return invalid(K::On);
  // Kept secrets come back from their slots for the check. A slot that no
  // longer reads leaves the value empty, so the check names its key.
  std::array<bool, kSecrets> keep{};
  const auto resolve = [&](SecretId id, auto &text) {
    const auto i = static_cast<std::size_t>(id);
    if (!uses_secret(kind, id) || w.secret_set[i] || dropped(id))
      return;
    std::size_t size = 0;
    keep[i] =
        same_kind &&
        read_secret(committed_, id,
                    std::span(text.data.data(), text.data.size() - 1), size);
    text.size = static_cast<std::uint16_t>(size);
  };
  resolve(SecretId::KeyId, w.key_id);
  resolve(SecretId::Secret, w.secret);
  resolve(SecretId::ScKey, w.sc_key);
  resolve(SecretId::Sas, w.sas);
  if (const auto bad = check(w, true, drop_keys)) {
    opensensor::wipe_bytes(pem_);
    return invalid(*bad);
  }

  Record next{};
  next.on = turn_on.value_or(committed_.on);
  next.gen = committed_.gen;
  next.plain = w.plain;
  next.se = kind == Kind::AzureSas ? se_ : 0;
  // The secrets to write, each into the slot the stored cfg does not name.
  std::array<bool, kSecrets> write{};
  const auto other = [](Slot s) { return s == Slot::A ? Slot::B : Slot::A; };
  const auto plan_secret = [&](SecretId id, const auto &text) {
    const auto i = static_cast<std::size_t>(id);
    if (!uses_secret(kind, id))
      return;
    // No slot, so cfg names none and step 3 erases both.
    if (dropped(id))
      return;
    const SecretMeta &old = committed_.secrets[i];
    if (keep[i]) {
      next.secrets[i] = old;
      return;
    }
    // A value equal to the stored one keeps its slot.
    std::size_t size = 0;
    if (same_kind && read_secret(committed_, id, stored_secret_, size) &&
        std::string_view(stored_secret_.data(), size) == text.view()) {
      next.secrets[i] = old;
    } else {
      next.secrets[i] = {.slot = other(old.slot),
                         .size = text.size,
                         .crc = crc_of(bytes_of(text.view()))};
      write[i] = true;
    }
    opensensor::wipe_bytes(stored_secret_);
  };
  plan_secret(SecretId::KeyId, w.key_id);
  plan_secret(SecretId::Secret, w.secret);
  plan_secret(SecretId::ScKey, w.sc_key);
  plan_secret(SecretId::Sas, w.sas);
  bool write_ca = false;
  if (kind == Kind::S3) {
    if (!w.ca_set) {
      next.ca = same_kind ? committed_.ca : CaMeta{};
    } else if (pem_size_ > 0) {
      const auto pem = std::span<const std::uint8_t>(pem_).first(pem_size_);
      Digest digest{};
      if (!sha256(hash_, pem, digest)) {
        opensensor::wipe_bytes(pem_);
        return invalid(K::Ca);
      }
      if (same_kind && committed_.ca.slot != Slot::None && ca_ok_ &&
          digest == committed_.ca.sha256 && pem_size_ == ca_size_) {
        next.ca = committed_.ca;
      } else {
        next.ca = {.slot = other(committed_.ca.slot),
                   .size = static_cast<std::uint16_t>(pem_size_),
                   .crc = crc_of(pem),
                   .sha256 = digest};
        write_ca = true;
      }
    }
  }

  // A commit that changes nothing writes nothing and keeps gen.
  Record same_on = next;
  same_on.on = committed_.on;
  const std::size_t a = encode_record(same_on, cfg_new_);
  const std::size_t b = damaged_ ? 0 : encode_record(committed_, cfg_read_);
  const bool target_changed =
      a == 0 || a != b ||
      !std::ranges::equal(std::span(cfg_new_).first(a),
                          std::span(cfg_read_).first(b));
  opensensor::wipe_bytes(same_on);
  if (!target_changed && next.on == committed_.on) {
    opensensor::wipe_bytes(pem_);
    // A read that failed after the last commit may have left it incomplete.
    // The same commit again looks at the slots once more.
    if (!complete_ || !ca_ok_) {
      load_ca();
      verify();
      host_.changed();
    }
    return {};
  }
  if (target_changed)
    next.gen = committed_.gen + 1;

  // Step 1, the new slots and the CA file. Each write is read back.
  const auto undo = [&] {
    for (const SecretId id : kSecretIds)
      if (write[static_cast<std::size_t>(id)])
        (void)store_.erase(
            slot_key(id, next.secrets[static_cast<std::size_t>(id)].slot));
    if (write_ca)
      (void)store_.ca_remove(next.ca.slot);
  };
  const auto put_secret = [&](SecretId id, const auto &text) {
    const auto i = static_cast<std::size_t>(id);
    if (!write[i])
      return true;
    const std::string_view key = slot_key(id, next.secrets[i].slot);
    const std::span<std::uint8_t> back(
        reinterpret_cast<std::uint8_t *>(stored_secret_.data()),
        stored_secret_.size());
    bool ok = store_.put(key, bytes_of(text.view()));
    if (ok) {
      const auto got = store_.get(key, back);
      ok = got && std::ranges::equal(back.first(*got), bytes_of(text.view()));
    }
    opensensor::wipe_bytes(stored_secret_);
    return ok;
  };
  if (!put_secret(SecretId::KeyId, w.key_id) ||
      !put_secret(SecretId::Secret, w.secret) ||
      !put_secret(SecretId::ScKey, w.sc_key) ||
      !put_secret(SecretId::Sas, w.sas)) {
    undo();
    opensensor::wipe_bytes(pem_);
    return invalid("nvs");
  }
  if (write_ca &&
      !store_.ca_write(next.ca.slot,
                       std::span<const std::uint8_t>(pem_).first(pem_size_))) {
    undo();
    opensensor::wipe_bytes(pem_);
    return invalid(K::Ca);
  }
  opensensor::wipe_bytes(pem_);

  // Step 2, cfg, the commit point. Step 3, erase what it does not name.
  bool landed = false;
  (void)write_cfg(next, landed);
  if (!landed) {
    opensensor::wipe_bytes(next);
    return invalid("nvs");
  }
  committed_ = next;
  damaged_ = false;
  opensensor::wipe_bytes(next);
  (void)erase_unnamed(committed_);
  load_ca();
  verify();
  host_.changed();
  return {};
}

Reply Config::set_on(bool turn_on) {
  if (turn_on && !complete_)
    return invalid(K::On);
  if (turn_on == committed_.on || damaged_)
    return {};
  Record next = committed_;
  next.on = turn_on;
  bool landed = false;
  (void)write_cfg(next, landed);
  if (!landed) {
    opensensor::wipe_bytes(next);
    return invalid("nvs");
  }
  committed_ = next;
  opensensor::wipe_bytes(next);
  host_.changed();
  return {};
}

Reply Config::forget() {
  drop_draft();
  Record next{};
  next.gen = committed_.gen + 1;
  bool landed = false;
  (void)write_cfg(next, landed);
  if (!landed)
    return invalid("nvs");
  committed_ = next;
  damaged_ = false;
  // The target is gone either way. A slot that would not erase answers nvs,
  // so the owner sends up.forget again, and the next boot erases it too.
  const bool erased = erase_unnamed(committed_);
  load_ca();
  verify();
  host_.changed();
  if (!erased)
    return invalid("nvs");
  return {};
}

Reply Config::set(const Caller &caller, std::string_view body,
                  std::uint64_t mono_us) {
  expire(mono_us);
  struct Line {
    const Row *row = nullptr;
    std::string_view value{};
  };
  // A body is at most 511 bytes and the shortest line "up.on=1" 7 plus its
  // newline, so 64 lines always fit.
  std::array<Line, 64> lines{};
  std::size_t count = 0;
  std::string_view rest = body;
  // Pass 1, prefixes. up. never shares a request with another prefix.
  bool mixed = false;
  while (!rest.empty()) {
    const std::size_t end = rest.find('\n');
    std::string_view line = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{}
                                         : rest.substr(end + 1);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    if (line.empty())
      continue;
    if (!line.starts_with("up."))
      mixed = true;
    if (count == lines.size())
      return invalid("up-shape");
    lines[count++].value = line;
  }
  if (mixed)
    return invalid("up-mixed");
  if (count == 0)
    return invalid("empty");
  // Pass 2, the line rules and the keys.
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view line = lines[i].value;
    if (line.contains('\0'))
      return invalid("malformed");
    if (line.size() > kMaxLine)
      return invalid("line-too-long");
    const std::size_t equals = line.find('=');
    if (equals == std::string_view::npos)
      return invalid("no-equals");
    lines[i].row = find_row(line.substr(0, equals));
    if (!lines[i].row)
      return invalid("unknown-key");
    lines[i].value = line.substr(equals + 1);
  }
  // Pass 3, the request shape.
  std::size_t drafts = 0;
  std::size_t adds = 0;
  std::optional<std::size_t> commit_at;
  std::optional<std::size_t> on_at;
  std::optional<std::size_t> action_at;
  bool secret = false;
  for (std::size_t i = 0; i < count; ++i) {
    const Row &row = *lines[i].row;
    if (std::ranges::any_of(
            std::span(lines).first(i),
            [&](const auto &earlier) { return earlier.row == &row; }))
      return invalid("up-shape");
    secret = secret || row.secret;
    switch (row.role) {
    case Role::Draft:
      // Draft keys come first, up.kind first of all, then up.s3.flavor.
      if (commit_at || on_at || drafts != i || (row.key == K::Kind && i != 0) ||
          (row.key == K::Flavor &&
           i != (lines[0].row->key == K::Kind ? 1U : 0U)))
        return invalid("up-shape");
      ++drafts;
      if (row.key == K::CaAdd || row.key == K::AzSasAdd)
        ++adds;
      break;
    case Role::Commit:
      commit_at = i;
      break;
    case Role::On:
      if (i + 1 != count || (i > 0 && commit_at != i - 1))
        return invalid("up-shape");
      on_at = i;
      break;
    case Role::Action:
      action_at = i;
      break;
    }
  }
  if (adds > 1 || (action_at && count != 1))
    return invalid("up-shape");
  // Secrets only over an authenticated BLE link.
  if (secret && caller.origin != Origin::Ble)
    return {.code = Code::NotOnThisLink, .detail = "ble-only"};
  if (secret && !caller.authenticated)
    return {.code = Code::NotOnThisLink, .detail = "ble-auth"};
  const bool owns = draft_open_ && owner_.same_link(caller);
  if (owns)
    last_us_ = mono_us;
  // Slots are picked against what cfg names, so a write needs cfg known. A
  // read that still fails answers nvs and touches nothing. This runs before
  // work_ holds the request, as verify() uses it.
  const bool writes =
      commit_at || on_at || (action_at && lines[0].row->key == K::Forget);
  if (writes && unsure_ && !read_stored())
    return invalid("nvs");

  if (action_at) {
    const Row &row = *lines[0].row;
    if (!parse_bool(lines[0].value).value_or(false))
      return invalid(row.name);
    switch (row.key) {
    case K::Discard:
      if (owns)
        drop_draft();
      return {};
    case K::Forget:
      return forget();
    case K::Test:
      if (!complete_)
        return invalid(K::Test);
      if (host_.test() == TestStart::Busy)
        return {.code = Code::Busy, .detail = "up-test"};
      return {};
    case K::Retry:
      host_.retry();
      return {};
    default:
      return invalid("up-shape");
    }
  }
  if (on_at && count == 1) {
    const auto flag = parse_bool(lines[0].value);
    if (!flag)
      return invalid(K::On);
    return set_on(*flag);
  }

  // Draft or Commit.
  if (draft_open_ && !owns)
    return {.code = Code::Busy, .detail = "up-draft"};
  if (owns)
    work_ = draft_;
  else
    open_draft(work_);
  for (std::size_t i = 0; i < drafts; ++i) {
    if (const Reply r = apply_line(work_, lines[i].row->name, lines[i].value);
        r.code != Code::Ok) {
      work_.wipe();
      return r;
    }
  }
  std::optional<bool> turn_on;
  if (commit_at) {
    if (!parse_bool(lines[*commit_at].value).value_or(false)) {
      work_.wipe();
      return invalid(K::Commit);
    }
    if (on_at) {
      turn_on = parse_bool(lines[*on_at].value);
      if (!turn_on) {
        work_.wipe();
        return invalid(K::On);
      }
    }
    if (!owns && drafts == 0) {
      work_.wipe();
      return invalid("up-no-draft");
    }
  }
  if (!commit_at) {
    draft_ = work_;
    work_.wipe();
    draft_open_ = true;
    owner_ = caller;
    last_us_ = mono_us;
    return {};
  }
  const Reply r = commit(work_, turn_on,
                         caller.origin == Origin::Ble && caller.authenticated);
  work_.wipe();
  if (r.code == Code::Ok)
    drop_draft();
  return r;
}

// ---- Pages ----------------------------------------------------------------

std::size_t Config::page(std::uint8_t number, std::span<char> out,
                         std::uint64_t mono_us) {
  expire(mono_us);
  const Plain &p = committed_.plain;
  const bool target = !damaged_ && p.kind != Kind::None;
  json::Writer w(out);
  w.begin();
  w.open("up");
  switch (number) {
  case 8: {
    w.number("on", committed_.on ? 1 : 0);
    if (target)
      w.text("kind", kind_name(p.kind));
    else
      w.null("kind");
    w.number("complete", complete_ ? 1 : 0);
    w.number("draft", draft_open_ ? 1 : 0);
    w.number("gen", committed_.gen);
    w.text("create_only",
           create_only_name(target ? p.create_only : CreateOnlyMode::Auto));
    const bool ca = target && committed_.ca.slot != Slot::None;
    w.number("ca_set", ca ? 1 : 0);
    std::array<char, 16> sha{};
    for (std::size_t i = 0; ca && i < 8; ++i) {
      sha[2 * i] = text::kLowerHex[committed_.ca.sha256[i] >> 4];
      sha[2 * i + 1] = text::kLowerHex[committed_.ca.sha256[i] & 0x0fU];
    }
    w.text("ca_sha256",
           ca ? std::string_view(sha.data(), sha.size()) : std::string_view{});
    const auto held = [&](SecretId id) {
      return committed_.secrets[static_cast<std::size_t>(id)].size > 0 ? 1 : 0;
    };
    if (target && p.kind == Kind::S3) {
      w.open("s3");
      w.text("flavor", flavor_name(p.flavor));
      w.text("region", p.region.view());
      w.text("bucket", p.bucket.view());
      w.text("style",
             p.style == AddressStyle::VirtualHost ? "virtual" : "path");
      w.number("http_lan", p.http_lan ? 1 : 0);
      w.number("key_id_set", held(SecretId::KeyId));
      w.number("secret_set", held(SecretId::Secret));
      w.close();
    } else if (target && p.kind == Kind::SourceCoop) {
      w.open("sc");
      w.text("account", p.bucket.view());
      w.text("product", p.product.view());
      w.text("service_account", p.service_account.view());
      w.number("key_set", held(SecretId::ScKey));
      w.close();
    } else if (target && p.kind == Kind::AzureSas) {
      w.open("az");
      w.text("account", p.account.view());
      w.text("container", p.bucket.view());
      w.number("sas_set", held(SecretId::Sas));
      if (committed_.se != 0)
        w.integer("se", committed_.se);
      else
        w.null("se");
      w.close();
    }
    break;
  }
  case 9:
    w.text("endpoint", target ? p.endpoint.view() : std::string_view{});
    w.text("public_endpoint",
           target ? p.public_endpoint.view() : std::string_view{});
    break;
  case 10:
    w.text("prefix", target ? p.prefix.view() : std::string_view{});
    w.text("source_url", target ? p.source_url.view() : std::string_view{});
    break;
  case 12:
    w.text("host_name", target ? p.host_name.view() : std::string_view{});
    w.text("host_url", target ? p.host_url.view() : std::string_view{});
    break;
  default:
    return 0;
  }
  w.close();
  w.close();
  const auto size = w.finish();
  return size ? *size : 0;
}

} // namespace opensensor::upload::conf
