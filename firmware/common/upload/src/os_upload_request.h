#pragma once

// One PUT per target kind (upload round decisions 4, 5 and 11, #81, #144).
// Pure, with no IO, heap or clock, so the request shape of every kind is a
// host test.
//
//   S3 and SourceCoop   SigV4 over the full SHA-256 of the body, path or
//                       virtual host style. x-amz-security-token only for
//                       SourceCoop, from its STS session in RAM. S3 has a
//                       static key and no stored token. The
//                       create only header is If-None-Match: * or, for GCS,
//                       x-goog-if-generation-match: 0. No x-amz-checksum.
//   AzureSas            Put Blob with x-ms-blob-type BlockBlob and a pinned
//                       x-ms-version, the SAS as the query, If-None-Match: *
//                       for create only. Nothing is signed on the device.
//
// Content-MD5 and Cache-Control follow the target and the object, see
// sends_content_md5 and cache_control_for in os_upload_target.h. S3 kinds
// sign both, Azure names the second x-ms-blob-cache-control.

#include "os_upload_http.h"
#include "os_upload_policy.h"
#include "os_upload_sigv4.h"
#include "os_upload_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor::upload {

// The Azure Storage service version every Put Blob names. The latest fully
// deployed version on 2026-10-29 (Microsoft, Versioning for Azure Storage).
inline constexpr std::string_view kAzureVersion = "2026-04-06";
inline constexpr std::size_t kPathMax =
    3 * (kMaxBucket + 2 + kMaxObjectKey) + 2;
inline constexpr std::size_t kAuthorizationMax = 640;
// "Sun, 06 Nov 1994 08:49:37 GMT"
inline constexpr std::size_t kHttpDateBytes = 29;

// The S3 signing keys. Views, the caller wipes what they point at.
struct SigningKeys {
  std::string_view access_key_id{};
  std::string_view secret_access_key{};
  // The STS session token, set for SourceCoop only. An s3 target has a
  // static key and no stored token (upload decision of 2026-12-17), so it
  // never sends or signs x-amz-security-token.
  std::string_view session_token{};
};

struct PutParams {
  ObjectKind kind = ObjectKind::Parquet;
  // The full object key below the bucket, from object_key().
  std::string_view key{};
  // S3 kinds. 64 lowercase hex characters of the body hash.
  std::string_view payload_sha256_hex;
  // The base64 MD5 of the body (os_md5.h), needed when sends_content_md5()
  // says so and ignored otherwise.
  std::string_view content_md5{};
  // S3 kinds. YYYYMMDDTHHMMSSZ, from format_amz_date().
  std::string_view amz_date{};
  SigningKeys keys;
  // AzureSas. The RFC 1123 date from format_http_date(), sent as x-ms-date.
  std::string_view http_date{};
  // AzureSas. The container SAS query, no leading '?'.
  std::string_view sas{};
};

enum class [[nodiscard]] RequestError : std::uint8_t {
  // Empty, over kMaxObjectKey, a leading slash or a byte keys never hold.
  BadKey,
  // validate_sas refused the SAS.
  BadSas,
  // The signer refused the request (os_upload_sigv4.h).
  Sign,
  // A session token for an s3 target, or a SourceCoop request without its
  // STS session token.
  BadToken,
  // The target takes Content-MD5 and params has no MD5 of the right length.
  BadMd5,
  Overflow,
};

// The buffers of one PUT. Not copyable, the headers point into it. Every
// buffer is wiped by wipe() and by the destructor.
class PutRequest {
public:
  PutRequest() = default;
  ~PutRequest() { wipe(); }
  PutRequest(const PutRequest &) = delete;
  PutRequest &operator=(const PutRequest &) = delete;

  [[nodiscard]] std::expected<void, RequestError>
  build(Sha256 &hash, const ResolvedTarget &target, const PutParams &params);

  // The request to send, valid until the next build() or wipe().
  [[nodiscard]] HttpRequest http(std::uint64_t body_bytes,
                                 BodySource *body) const;
  [[nodiscard]] std::span<const Header> headers() const {
    return {headers_.data(), header_count_};
  }
  // The signed Host value, "host" or "host:port".
  [[nodiscard]] std::string_view host_header() const {
    return {host_header_.data(), host_header_size_};
  }

  void wipe();

private:
  // The names build_s3 can sign are 8 with `host`, of which one precondition
  // at most, and `host` makes room for Authorization. Azure adds 7.
  static constexpr std::size_t kMaxHeaders = 8;

  std::expected<void, RequestError>
  build_s3(Sha256 &hash, const ResolvedTarget &target, const PutParams &params);
  std::expected<void, RequestError> build_azure(const ResolvedTarget &target,
                                                const PutParams &params);
  void add(std::string_view name, std::string_view value);

  Scheme scheme_ = Scheme::Https;
  std::uint16_t port_ = 0;
  std::array<char, kMaxHost> host_{};
  std::size_t host_size_ = 0;
  std::array<char, kMaxHost + 6> host_header_{};
  std::size_t host_header_size_ = 0;
  std::array<char, kPathMax> path_{};
  std::size_t path_size_ = 0;
  std::string_view query_{};
  std::array<Header, kMaxHeaders> headers_{};
  std::size_t header_count_ = 0;
  std::array<char, kAuthorizationMax> auth_{};
};

// Seconds since the Unix epoch to the RFC 1123 HTTP date, 2020 to 2099.
[[nodiscard]] std::expected<std::array<char, kHttpDateBytes>, SignError>
format_http_date(std::int64_t utc_seconds);

// A PUT reply per target kind. S3 and SourceCoop as classify_put. Azure
// also books 409 BlobAlreadyExists as Exists, and has no ExpiredToken, so a
// refused SAS stops until the phone sends a new one.
[[nodiscard]] PutClass classify_response(TargetKind kind, int status,
                                         std::string_view error_code);

} // namespace opensensor::upload
