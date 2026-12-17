#pragma once

// Where uploads go (upload round decisions 1, 4, 6 and 11, #81, #144). One
// value object per target kind and the rules that check it. Pure, with no
// IO, heap, clock or board name, so every rule is a host test.
//
// Kinds
//   S3          A static access key and an optional session token. Flavour
//               Aws, Gcs (the XML API with an HMAC key) or Generic, which
//               covers R2, B2, Wasabi, Spaces, Hetzner, MinIO, Ceph, Garage,
//               SeaweedFS and RustFS.
//   SourceCoop  The source.coop data proxy. A `sck_` key traded for one hour
//               of S3 credentials (os_upload_sts.h), path style only.
//   AzureSas    Azure Blob Put Blob with a container SAS. No Shared Key.
//
// Plain http is allowed only for an S3 target whose endpoint host is an
// RFC 1918 IPv4 literal and whose owner set allow_http_lan. Never for
// SourceCoop or AzureSas, and never for a host name, which DNS could point
// anywhere. The transport checks the host again before it connects.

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
inline constexpr std::string_view kSourceCoopRegion = "us-west-2";
// The Azure public cloud blob host suffix, the only one the storage scheme
// of the Collection can name (stac-opensensor canonical.mjs targetOf).
inline constexpr std::string_view kAzureBlobSuffix = ".blob.core.windows.net";
inline constexpr std::string_view kGcsHost = "storage.googleapis.com";
inline constexpr std::string_view kGenericRegion = "us-east-1";
inline constexpr std::string_view kGcsRegion = "auto";

inline constexpr std::size_t kMaxEndpoint = 280;
inline constexpr std::size_t kMaxHost = 253;
inline constexpr std::size_t kMaxRegion = 32;
inline constexpr std::size_t kMaxBucket = 63;
inline constexpr std::size_t kMaxTargetPrefix = 128;
inline constexpr std::size_t kMaxPublicUrlBase = 256;
// stac::kMaxPrefixBytes, the longest partition:glob location the Thing
// Collection builder takes. The upload component does not depend on stac.
inline constexpr std::size_t kMaxGlobLocation = 192;
inline constexpr std::size_t kMaxSas = 1024;

// One upload target as the phone sets it. Views, so the caller keeps the
// text alive. Secrets are not part of it, see SessionConfig.
struct Target {
  TargetKind kind = TargetKind::S3;
  S3Flavor flavor = S3Flavor::Generic;
  // "https://host[:port]" or, for an S3 LAN store, "http://a.b.c.d[:port]".
  // No path, query, fragment or user info. Empty means data.source.coop for
  // SourceCoop and storage.googleapis.com for the Gcs flavour. AzureSas
  // needs "https://<account>.blob.core.windows.net".
  std::string_view endpoint{};
  // 1 to 32 of [a-z0-9-]. Empty means us-west-2 for SourceCoop, us-east-1
  // for Generic and auto for Gcs. Aws needs it. AzureSas has none.
  std::string_view region{};
  // The S3 bucket, the source.coop account or the Azure container. Buckets
  // and accounts follow the profile bucket rule, 3 to 63 of [a-z0-9.-] with
  // alphanumeric ends, plus the rules of the flavour.
  std::string_view bucket{};
  AddressStyle style = AddressStyle::Path;
  // The key prefix every object sits below, see target_prefix_ok. For
  // SourceCoop its first segment is the product.
  std::string_view prefix{};
  CreateOnlyMode create_only = CreateOnlyMode::Auto;
  // Optional "https://host[:port][/path]" for absolute public hrefs.
  std::string_view public_url_base{};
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
  // Not a scheme, host and port, or the host is not a lowercase DNS name or
  // a dotted IPv4 literal. IPv6 literals are refused.
  BadEndpoint,
  // http for a host that is not an RFC 1918 IPv4 literal, http without
  // allow_http_lan, or allow_http_lan on SourceCoop or AzureSas.
  HttpRefused,
  // A SourceCoop endpoint other than https://data.source.coop, which the
  // STS body with the `sck_` key never leaves, or an AzureSas endpoint that
  // is not https://<account>.blob.core.windows.net with an account of 3 to
  // 24 of [a-z0-9].
  FixedEndpoint,
  // A flavour other than Generic on SourceCoop or AzureSas.
  BadFlavor,
  BadRegion,
  // The bucket, account or container breaks the naming rules of its kind.
  BadBucket,
  // Virtual host style on a kind that has none, with a dotted bucket (the
  // TLS wildcard would not match), on an IPv4 host or over 253 bytes.
  BadStyle,
  BadPrefix,
  BadPublicUrl,
  // A container SAS without sv, sr, sig and either si or both sp and se,
  // with an sp that can neither create nor write, a byte outside the query
  // set or over 1024 bytes.
  BadSas,
  // An output buffer, or a partition:glob location over 192 bytes.
  Overflow,
};

// Parses "scheme://host[:port]". Only the syntax, validate_target applies
// the http rule.
[[nodiscard]] std::expected<Endpoint, TargetError>
parse_endpoint(std::string_view url);

// Four decimal octets of 0 to 255 without leading zeros.
[[nodiscard]] bool ipv4_literal(std::string_view host);
// An IPv4 literal in 10/8, 172.16/12 or 192.168/16.
[[nodiscard]] bool rfc1918_ipv4(std::string_view host);
// The transport check before each connect. Https always, Http only for an
// RFC 1918 IPv4 literal.
[[nodiscard]] bool http_allowed(Scheme scheme, std::string_view host);

// Empty, or at most 128 bytes of '/' separated segments, each an
// alphanumeric then [A-Za-z0-9._-] (the canonical.mjs SEGMENT rule), with no
// ".." anywhere.
[[nodiscard]] bool target_prefix_ok(std::string_view prefix);

// A checked target with every default applied. Views into the Target and
// into the constants above.
struct ResolvedTarget {
  TargetKind kind = TargetKind::S3;
  S3Flavor flavor = S3Flavor::Generic;
  Endpoint endpoint;
  std::string_view region{};
  std::string_view bucket{};
  AddressStyle style = AddressStyle::Path;
  std::string_view prefix{};
  // The header for a create only object.
  Precondition precondition = Precondition::IfNoneMatch;
  std::string_view public_url_base{};
};

[[nodiscard]] std::expected<ResolvedTarget, TargetError>
validate_target(const Target &target);

// The precondition header for one object, None for the objects the board
// overwrites (create_only in os_upload_policy.h).
[[nodiscard]] constexpr Precondition
precondition_for(const ResolvedTarget &target, ObjectKind kind) {
  return create_only(kind) ? target.precondition : Precondition::None;
}

// The partition:glob location of the Thing Collection builder, the scheme
// and the text between "<scheme>://" and "/thing=<id>/", as stac-opensensor
// canonical.mjs targetOf writes it at 7af9be2. s3 with the bucket for Aws
// and Generic, gs with the bucket for Gcs, s3 with the account for
// SourceCoop (its prefix starts with the product) and az with the
// container for AzureSas. The key prefix and the tree folder follow
// (tree_root in os_upload_policy.h). `size` counts the bytes written to
// `out`, never more than 192.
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
// AzureSas, never with the SAS. Keys hold only [A-Za-z0-9._=/-], so they go
// in as they are.
[[nodiscard]] std::expected<std::size_t, TargetError>
object_href(const ResolvedTarget &target, std::string_view key,
            std::span<char> out);

// The STAC Storage v2.0.0 scheme of a target, as canonical.mjs targetOf
// names it. aws-s3 for Aws, custom-s3 for Generic and SourceCoop, ms-azure
// for AzureSas and empty for Gcs, which has none.
[[nodiscard]] std::string_view
storage_scheme_type(const ResolvedTarget &target);
// The scheme platform. "https://{bucket}.s3.{region}.amazonaws.com" for
// Aws, the endpoint for Generic ("scheme://[{bucket}.]host[:port]"),
// "https://data.source.coop" for SourceCoop and
// "https://{account}.blob.core.windows.net" for AzureSas. Gcs has none, so
// it gives BadFlavor.
[[nodiscard]] std::expected<std::size_t, TargetError>
storage_platform(const ResolvedTarget &target, std::span<char> out);
// The storage account of an AzureSas target, the first host label.
[[nodiscard]] std::string_view azure_account(const ResolvedTarget &target);

// What a container SAS allows, read from its query fields.
struct SasInfo {
  // sp holds c (create) or w (write, which also creates).
  bool create = false;
  // sp holds w, so an existing blob can be overwritten.
  bool overwrite = false;
  // si names a stored access policy that holds sp and se, so neither is
  // known here and both stay true.
  bool stored_policy = false;
  // se as Unix seconds, 0 when a stored policy holds it.
  std::int64_t expires_utc_s = 0;
};

// Checks an Azure container SAS query string (no leading '?'). Only
// [A-Za-z0-9-._~%&=:] bytes, so a base64 '+' or '/' must be percent
// encoded. sr must be c or d. se takes the Azure UTC forms YYYY-MM-DD,
// YYYY-MM-DDThh:mmZ and YYYY-MM-DDThh:mm:ss[.f]Z, with ':' as is or %3A.
[[nodiscard]] std::expected<SasInfo, TargetError>
validate_sas(std::string_view sas);

} // namespace opensensor::upload
