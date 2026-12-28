#pragma once

// Where uploads go (upload round decisions 1, 4, 6 and 11, #81, #144). One
// value object per target kind and the rules that check it, as the Upload
// target section of docs/shared/ble-sync-protocol.md sets them. Pure, with
// no IO, heap, clock or board name, so every rule is a host test.
//
// Kinds
//   S3          A static access key, never a stored session token. Flavour
//               Aws, Gcs (the XML API with an HMAC key) or Generic, which
//               covers R2, B2, Wasabi, Spaces, Hetzner, MinIO, Ceph, Garage,
//               SeaweedFS and RustFS.
//   SourceCoop  The source.coop data proxy. A `sck_` key traded for one hour
//               of S3 credentials (os_upload_sts.h), path style only.
//   AzureSas    Azure Blob Put Blob with a container SAS. No Shared Key.
//
// Only a Generic target takes an endpoint. The others have fixed hosts,
// s3.<region>.amazonaws.com, storage.googleapis.com, data.source.coop and
// <account>.blob.core.windows.net, which connect_host writes.
//
// Plain http is allowed only for a Generic target whose endpoint host is an
// RFC 1918 IPv4 literal and whose owner set allow_http_lan. Never for a host
// name, which DNS could point anywhere. The transport checks the host again
// before it connects.

#include "os_upload_http.h"
#include "os_upload_policy.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor::upload {

enum class TargetKind : std::uint8_t { S3, SourceCoop, AzureSas };
// Only S3 targets have a flavour. It sets defaults, the bucket name rules,
// the create only header and the partition:glob scheme.
enum class S3Flavor : std::uint8_t { Generic, Aws, Gcs };
enum class AddressStyle : std::uint8_t { Path, VirtualHost };
// Auto picks the header for the kind and flavour, Header always sends one,
// Off never does (Garage ignores If-None-Match and B2 refused it).
enum class CreateOnlyMode : std::uint8_t { Auto, Header, Off };
// The header that makes a PUT fail with 412 when the object exists.
enum class Precondition : std::uint8_t {
  None,
  // If-None-Match: *
  IfNoneMatch,
  // x-goog-if-generation-match: 0, the GCS form.
  GenerationMatchZero,
};

inline constexpr std::string_view kSourceCoopHost = "data.source.coop";
// The storage:schemes platform of source.coop. The one public endpoint the
// profile knows by its value.
inline constexpr std::string_view kSourceCoopUrl = "https://data.source.coop";
inline constexpr std::string_view kSourceCoopRegion = "us-west-2";
// The Azure public cloud blob host suffix, the only one the storage scheme
// of the Collection can name (stac-opensensor canonical.mjs targetOf).
inline constexpr std::string_view kAzureBlobSuffix = ".blob.core.windows.net";
inline constexpr std::string_view kGcsHost = "storage.googleapis.com";
// The up.s3.region default, and the GCS region when none is set.
inline constexpr std::string_view kDefaultRegion = "us-east-1";
inline constexpr std::string_view kGcsRegion = "auto";

// Contract limits (ble-sync-protocol.md, Upload target, Keys).
inline constexpr std::size_t kMaxEndpoint = 128;
inline constexpr std::size_t kMaxPublicEndpoint = 96;
inline constexpr std::size_t kMaxHost = 253;
inline constexpr std::size_t kMaxRegion = 32;
inline constexpr std::size_t kMaxBucket = 63;
inline constexpr std::size_t kMinScAccount = 3;
inline constexpr std::size_t kMaxScAccount = 40;
inline constexpr std::size_t kMinAzureAccount = 3;
inline constexpr std::size_t kMaxAzureAccount = 24;
inline constexpr std::size_t kMaxPublicUrlBase = 256;
// up.az.sas, 1 to 512 bytes. The config layer takes it in lines of at most
// 256 bytes (up.az.sas then up.az.sas.add), validate_sas sees the whole.
inline constexpr std::size_t kMaxSas = 512;
inline constexpr std::size_t kMaxSasLine = 256;
// The longest partition:glob location, "<bucket>/<key root>/<tree folder>"
// for the longest bucket or source.coop account with its product. The Thing
// Collection builder takes at least this much (stac::kMaxPrefixBytes, which
// tools/test_upload.cpp checks, since the upload component does not depend
// on stac).
inline constexpr std::size_t kMaxGlobLocation =
    (kMaxBucket + 1 + kMaxTargetPrefix > kMaxScAccount + 1 + kMaxKeyRoot
         ? kMaxBucket + 1 + kMaxTargetPrefix
         : kMaxScAccount + 1 + kMaxKeyRoot) +
    1 + kMaxTreeFolder;
static_assert(kMaxGlobLocation == 362);

// One upload target as the phone sets it, one field per up. key of the
// contract. Views, so the caller keeps the text alive. Secrets are not part
// of it, see SessionConfig.
struct Target {
  // up.kind
  TargetKind kind = TargetKind::S3;
  // up.s3.flavor
  S3Flavor flavor = S3Flavor::Generic;
  // up.endpoint, Generic only. "https://host[:port]" or, for a LAN store,
  // "http://a.b.c.d[:port]", at most 128 bytes. No path, query, fragment or
  // user info. Must be empty for every other kind and flavour.
  std::string_view endpoint{};
  // up.public_endpoint, Generic only. The https address people read the
  // bucket at, path style, when it is not the endpoint. See
  // public_endpoint_ok. Only the documents name it, no request goes there.
  std::string_view public_endpoint{};
  // up.s3.region, S3 only. 1 to 32 of [a-z0-9-]. Empty means us-east-1, or
  // auto for Gcs. Must be empty for SourceCoop (us-west-2) and AzureSas.
  std::string_view region{};
  // up.s3.bucket, up.sc.account or up.az.container, the bucket of the
  // partition:glob. Each follows the rule of its key.
  std::string_view bucket{};
  // up.sc.product, SourceCoop only. 1 to 64 of [a-z0-9-], alphanumeric ends.
  std::string_view product{};
  // up.az.account, AzureSas only. 3 to 24 of [a-z0-9].
  std::string_view account{};
  // up.s3.style. Path or VirtualHost for Aws and Generic, Path otherwise.
  AddressStyle style = AddressStyle::Path;
  // up.prefix, see target_prefix_ok.
  std::string_view prefix{};
  // up.create_only
  CreateOnlyMode create_only = CreateOnlyMode::Auto;
  // Optional "https://host[:port][/path]" for absolute public hrefs. No
  // contract key sets it yet.
  std::string_view public_url_base{};
  // up.s3.http_lan, Generic only.
  bool allow_http_lan = false;
};

struct Endpoint {
  Scheme scheme = Scheme::Https;
  std::string_view host{};
  // 0 is the scheme default, an explicit 443 for https or 80 for http
  // reads back as 0.
  std::uint16_t port = 0;
};

enum class [[nodiscard]] TargetError : std::uint8_t {
  // Not a scheme, host and port, over 128 bytes, or the host is not a
  // lowercase DNS name or a dotted IPv4 literal. IPv6 literals are refused.
  BadEndpoint,
  // http for a host that is not an RFC 1918 IPv4 literal, http without
  // allow_http_lan, or allow_http_lan on a target that has no endpoint.
  HttpRefused,
  // An endpoint on a kind or flavour whose host is fixed (Aws, Gcs,
  // SourceCoop, AzureSas), or no endpoint on Generic.
  FixedEndpoint,
  // A public endpoint that breaks public_endpoint_ok, or one on a target
  // that is not Generic.
  BadPublicEndpoint,
  // A flavour other than Generic on SourceCoop or AzureSas.
  BadFlavor,
  BadRegion,
  // The bucket, source.coop account or container breaks its naming rule.
  BadBucket,
  // A missing or bad source.coop product, or a product on another kind.
  BadProduct,
  // A missing or bad Azure account, or an account on another kind.
  BadAccount,
  // Virtual host style on a kind or flavour that has none (Gcs,
  // SourceCoop, AzureSas), with a dotted bucket (the TLS wildcard would not
  // match), on an IPv4 host or over 253 bytes.
  BadStyle,
  // The prefix breaks target_prefix_ok, or it is empty on a target that
  // reads_at_source_coop.
  BadPrefix,
  BadPublicUrl,
  // The SAS breaks the SAS rules, see validate_sas.
  BadSas,
  // An output buffer was too small.
  Overflow,
};

// Parses "scheme://host[:port]". Only the syntax, validate_target applies
// the http rule.
[[nodiscard]] std::expected<Endpoint, TargetError>
parse_endpoint(std::string_view url);

// up.public_endpoint, "https://host[:port]" of at most 96 bytes. The host is a
// lower case DNS name of two or more labels whose last one starts with a
// letter, so no IP address. The port is 1 to 65535 and never 443, so one
// address has one form.
[[nodiscard]] bool public_endpoint_ok(std::string_view url);

// Whether people read a Generic target at source.coop, by its public endpoint
// or by its endpoint when it has none. The first segment of the prefix is the
// product there, so the prefix must not be empty.
[[nodiscard]] bool reads_at_source_coop(std::string_view public_endpoint,
                                        const Endpoint &endpoint);

// Four decimal octets of 0 to 255 without leading zeros.
[[nodiscard]] bool ipv4_literal(std::string_view host);
// An IPv4 literal in 10/8, 172.16/12 or 192.168/16.
[[nodiscard]] bool rfc1918_ipv4(std::string_view host);
// The transport check before each connect. Https always, Http only for an
// RFC 1918 IPv4 literal.
[[nodiscard]] bool http_allowed(Scheme scheme, std::string_view host);

// The per key name rules of the contract, which validate_target applies and
// the config side checks line by line (os_upload_config.h).
// up.s3.region, 1 to 32 of [a-z0-9-].
[[nodiscard]] bool region_ok(std::string_view region);
// up.sc.product, 1 to 64 of [a-z0-9-] with alphanumeric ends.
[[nodiscard]] bool product_ok(std::string_view product);
// up.sc.account, 3 to 40 of [a-z0-9-] with alphanumeric ends and no "--".
[[nodiscard]] bool sc_account_ok(std::string_view account);
// up.az.account, 3 to 24 of [a-z0-9].
[[nodiscard]] bool azure_account_ok(std::string_view account);
// up.s3.bucket, the profile rule (canonical.mjs BUCKET) of 3 to 63 bytes of
// [a-z0-9.-] with alphanumeric ends, no ".." and not an IPv4 literal, plus
// the AWS general purpose rules for Aws (no xn--, sthree- or amzn-s3-demo-
// prefix, no -s3alias, --ol-s3, .mrap, --x-s3 or --table-s3 suffix) and the
// GCS rules for Gcs (no goog prefix, no google anywhere). GCS also allows
// '_' and dotted names up to 222 bytes, which the profile refuses.
[[nodiscard]] bool s3_bucket_ok(std::string_view bucket, S3Flavor flavor);
// up.az.container, 3 to 63 of [a-z0-9-] with alphanumeric ends and no "--".
[[nodiscard]] bool container_ok(std::string_view container);

// Empty, or at most 128 bytes of '/' separated segments, each an
// alphanumeric then [A-Za-z0-9._-] (the canonical.mjs SEGMENT rule). So no
// segment is "." or "..", while "a..b" is a plain segment.
[[nodiscard]] bool target_prefix_ok(std::string_view prefix);
// The same segment rule for a key root of at most 193 bytes, the source.coop
// "<product>/<prefix>".
[[nodiscard]] bool key_root_ok(std::string_view root);

// A checked target with every default applied. Views into the Target and
// into the constants above. `endpoint` holds the scheme and port of every
// kind, and the host only for Generic, see connect_host.
struct ResolvedTarget {
  TargetKind kind = TargetKind::S3;
  S3Flavor flavor = S3Flavor::Generic;
  Endpoint endpoint;
  // As stored, empty when people read at the endpoint.
  std::string_view public_endpoint{};
  std::string_view region{};
  std::string_view bucket{};
  std::string_view product{};
  std::string_view account{};
  AddressStyle style = AddressStyle::Path;
  std::string_view prefix{};
  // The header for a create only object.
  Precondition precondition = Precondition::IfNoneMatch;
  std::string_view public_url_base{};
};

[[nodiscard]] std::expected<ResolvedTarget, TargetError>
validate_target(const Target &target);

// The host a request connects to, as the Request URL column of the contract
// writes it. "[<bucket>.]<endpoint host>" for Generic,
// "[<bucket>.]s3.<region>.amazonaws.com" for Aws, storage.googleapis.com,
// data.source.coop and "<account>.blob.core.windows.net". Not NUL
// terminated.
[[nodiscard]] std::expected<std::size_t, TargetError>
connect_host(const ResolvedTarget &target, std::span<char> out);

// The key root every object sits below, "<product>" or "<product>/<prefix>"
// for SourceCoop and the prefix for every other kind.
[[nodiscard]] std::expected<std::size_t, TargetError>
key_root(const ResolvedTarget &target, std::span<char> out);

// The precondition header for one object, None for the objects the board
// overwrites (create_only in os_upload_policy.h).
[[nodiscard]] constexpr Precondition
precondition_for(const ResolvedTarget &target, ObjectKind kind) {
  return create_only(kind) ? target.precondition : Precondition::None;
}

// True when a PUT to this target carries Content-MD5, which AWS wants for a
// bucket with a default Object Lock retention. Every object of the target
// carries it, the probes too, so up.test proves it. Not sent to
//   source.coop   its request stays as the bench proved it. The proxy
//                 forwards the header, but no board has sent one.
//   Backblaze B2  its S3 docs list neither the header nor a digest error.
[[nodiscard]] bool sends_content_md5(const ResolvedTarget &target);

// The Cache-Control of one object, empty for none. The Collection, README.md
// and AGENTS.md are written again and again, so `no-cache` (0007), else
// Google Cloud Storage lets a cache keep a public object for an hour. A
// Parquet and its Item never change, but only while the create only header
// guards the name, so without it they get nothing. No `public`, a bucket may
// be private. source.coop and Backblaze B2 keep the request they had before
// Content-MD5, so they get no `immutable`, and probes send none.
inline constexpr std::string_view kCacheRewritten = "no-cache";
inline constexpr std::string_view kCacheFinished =
    "max-age=31536000, immutable";
[[nodiscard]] inline std::string_view
cache_control_for(const ResolvedTarget &target, ObjectKind kind) {
  switch (kind) {
  case ObjectKind::Collection:
  case ObjectKind::Readme:
  case ObjectKind::Agents:
    return kCacheRewritten;
  case ObjectKind::Parquet:
  case ObjectKind::Sidecar:
    return precondition_for(target, kind) != Precondition::None &&
                   sends_content_md5(target)
               ? kCacheFinished
               : std::string_view{};
  case ObjectKind::CreateProbe:
  case ObjectKind::OverwriteProbe:
    break;
  }
  return {};
}

// The partition:glob location of the Thing Collection builder, the scheme
// and the text between "<scheme>://" and "/thing=<id>/", as stac-opensensor
// canonical.mjs targetOf writes it at 3e0b0568. s3 with the bucket for Aws
// and Generic, gs with the bucket for Gcs, s3 with the account for
// SourceCoop (its key root starts with the product) and az with the
// container for AzureSas. The key root and the tree folder follow
// (tree_root in os_upload_policy.h). `size` counts the bytes written to
// `out`, never more than kMaxGlobLocation.
struct GlobLocation {
  std::string_view scheme;
  std::size_t size = 0;
};
[[nodiscard]] std::expected<GlobLocation, TargetError>
glob_location(const ResolvedTarget &target, const Destination &dest,
              std::span<char> out);

// The absolute href of an object key, in the glob form. public_url_base
// plus the key when the owner set one. Otherwise s3:// (gs:// for Gcs)
// with the bucket or source.coop account, or the https blob URL for
// AzureSas, never with the SAS. `key` is the whole key below the bucket, as
// object_key writes it, so on source.coop it starts with the product. Keys hold
// only [A-Za-z0-9._=/-], so they go in as they are.
[[nodiscard]] std::expected<std::size_t, TargetError>
object_href(const ResolvedTarget &target, std::string_view key,
            std::span<char> out);

// The STAC Storage v2.0.0 scheme of a target, as canonical.mjs targetOf
// names it. aws-s3 for Aws, custom-s3 for Generic and SourceCoop, ms-azure
// for AzureSas and empty for Gcs, which has none.
[[nodiscard]] std::string_view
storage_scheme_type(const ResolvedTarget &target);
// The scheme platform. "https://{bucket}.s3.{region}.amazonaws.com" for
// Aws, for Generic the public endpoint, else the endpoint
// ("scheme://[{bucket}.]host[:port]"),
// "https://data.source.coop" for SourceCoop and
// "https://{account}.blob.core.windows.net" for AzureSas. Gcs has none, so
// it gives BadFlavor.
[[nodiscard]] std::expected<std::size_t, TargetError>
storage_platform(const ResolvedTarget &target, std::span<char> out);
// The storage account of an AzureSas target, empty for any other kind.
[[nodiscard]] std::string_view azure_account(const ResolvedTarget &target);

// Every member of the Collection storage:schemes upload entry, as the
// contract table "Endpoint, style and platform" and canonical.mjs targetOf
// at 3e0b0568 write it. Empty members are left out. Gcs has none, so every
// member is empty. `region` is up.s3.region as stored, written only for a
// Generic target that has one, while Aws writes the region it signs with
// and SourceCoop us-west-2. A Generic target whose public endpoint is
// source.coop has the region and title of SourceCoop (#336, proposed in
// stac-opensensor#44). `platform` is a view into the caller's buffer.
struct StorageFields {
  std::string_view type;
  std::string_view platform;
  std::string_view bucket;
  std::string_view region;
  std::string_view account;
  std::string_view container;
  std::string_view title;
};
[[nodiscard]] std::expected<StorageFields, TargetError>
storage_fields(const ResolvedTarget &target, std::string_view region,
               std::span<char> platform);

// The upload ledger of a destination (#144, upload/AGENTS.md). A CRC-32
// over the kind, the flavour, the endpoint scheme, host and port, the bucket
// (source.coop account, Azure container), the product, the Azure account and
// the prefix, each followed by a 0 byte. A switch to another bucket or
// prefix starts a fresh ledger, and a switch back finds its old one. Region,
// style, create only, the public endpoint and the credentials do not change
// where an object lands, so they keep the ledger.
[[nodiscard]] std::uint32_t ledger_id(const ResolvedTarget &target);

// What a container SAS says about itself.
struct SasInfo {
  // si names a stored access policy, which may hold sp and se.
  bool stored_policy = false;
  // se as Unix seconds, 0 when the SAS has no se.
  std::int64_t expires_utc_s = 0;
};

// Checks an Azure container SAS query string (no leading '?') against the
// SAS rules of the contract. 1 to 512 bytes of [A-Za-z0-9%&=._~+/:-], split
// on '&' into name=value pairs with unique names. sv and sig are present
// and sr is c. sp, when present, is the letters a, c and w in that order
// with w among them, so "w", "aw", "cw" or "acw". se, when present, decodes
// (%3A is ':') to YYYY-MM-DD, YYYY-MM-DDThh:mmZ or YYYY-MM-DDThh:mm:ssZ and
// is later than `now_utc_s` when that is not 0. si is present when sp or se
// is absent. spr, when present, is https. No ss, srt or skoid. sip and st
// pass as given.
[[nodiscard]] std::expected<SasInfo, TargetError>
validate_sas(std::string_view sas, std::int64_t now_utc_s);

} // namespace opensensor::upload
