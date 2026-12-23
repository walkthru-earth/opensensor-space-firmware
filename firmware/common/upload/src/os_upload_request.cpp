#include "os_upload_request.h"

#include "os_upload_text.h"

#include <os_md5.h>

#include <algorithm>
#include <tuple>

namespace opensensor::upload {
namespace {

bool key_ok(std::string_view key) {
  return !key.empty() && key.size() <= kMaxObjectKey && key.front() != '/' &&
         std::ranges::all_of(key, [](char c) {
           return text::is_alnum(c) || c == '.' || c == '_' || c == '=' ||
                  c == '-' || c == '/';
         });
}

constexpr std::array<std::string_view, 7> kWeekdays = {
    "Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
constexpr std::array<std::string_view, 12> kMonths = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

} // namespace

void PutRequest::add(std::string_view name, std::string_view value) {
  if (header_count_ < headers_.size())
    headers_[header_count_++] = Header{.name = name, .value = value};
}

void PutRequest::wipe() {
  text::secure_zero(host_);
  text::secure_zero(host_header_);
  text::secure_zero(path_);
  text::secure_zero(auth_);
  headers_.fill(Header{});
  host_size_ = 0;
  host_header_size_ = 0;
  path_size_ = 0;
  header_count_ = 0;
  query_ = {};
  scheme_ = Scheme::Https;
  port_ = 0;
}

std::expected<void, RequestError>
PutRequest::build(Sha256 &hash, const ResolvedTarget &target,
                  const PutParams &params) {
  wipe();
  if (!key_ok(params.key))
    return std::unexpected(RequestError::BadKey);
  scheme_ = target.endpoint.scheme;
  port_ = target.endpoint.port;
  if (sends_content_md5(target) &&
      params.content_md5.size() != std::tuple_size_v<md5::Base64>) {
    wipe();
    return std::unexpected(RequestError::BadMd5);
  }
  const auto built = target.kind == TargetKind::AzureSas
                         ? build_azure(target, params)
                         : build_s3(hash, target, params);
  if (!built)
    wipe();
  return built;
}

std::expected<void, RequestError>
PutRequest::build_s3(Sha256 &hash, const ResolvedTarget &target,
                     const PutParams &params) {
  const bool virtual_host = target.style == AddressStyle::VirtualHost;
  // The connect host, with "<bucket>." first for virtual host style.
  const auto host = connect_host(target, host_);
  if (!host)
    return std::unexpected(RequestError::Overflow);
  host_size_ = *host;
  const std::string_view host_view(host_.data(), host_size_);

  // esp_http_client sends "Host: host:port" for any port but 80 and 443
  // (_get_host_header in esp_http_client.c at the pinned ESP-IDF), and the
  // signature must cover the exact value sent.
  text::Writer signed_host(host_header_);
  signed_host.put(host_view);
  if (port_ != 0 && port_ != 80 && port_ != 443) {
    signed_host.put(':');
    signed_host.put_uint(port_);
  }
  if (!signed_host.ok())
    return std::unexpected(RequestError::Overflow);
  host_header_size_ = signed_host.size();

  // "/<bucket>/<key>" or "/<key>", every segment encoded once.
  std::array<char, 1 + kMaxBucket + 1 + kMaxObjectKey> raw_path{};
  text::Writer raw(raw_path);
  raw.put('/');
  if (!virtual_host) {
    raw.put(target.bucket);
    raw.put('/');
  }
  raw.put(params.key);
  if (!raw.ok())
    return std::unexpected(RequestError::Overflow);
  const auto path_size = encode_path(raw.view(), path_);
  if (!path_size)
    return std::unexpected(RequestError::Overflow);
  path_size_ = *path_size;
  const std::string_view path(path_.data(), path_size_);

  const Precondition precondition = precondition_for(target, params.kind);
  // Only the SourceCoop STS session has a token, and it always has one.
  const bool token = target.kind == TargetKind::SourceCoop;
  if (token == params.keys.session_token.empty())
    return std::unexpected(RequestError::BadToken);
  // Signed headers in name order. The Host header goes only into the
  // signature, the transport writes it.
  std::array<Header, kMaxHeaders> signed_headers{};
  std::size_t n = 0;
  const auto sign = [&](std::string_view name, std::string_view value) {
    signed_headers[n++] = Header{.name = name, .value = value};
  };
  const std::string_view cache = cache_control_for(target, params.kind);
  if (!cache.empty())
    sign("cache-control", cache);
  if (sends_content_md5(target))
    sign("content-md5", params.content_md5);
  sign("content-type", content_type_of(params.kind));
  sign("host", host_header());
  if (precondition == Precondition::IfNoneMatch)
    sign("if-none-match", "*");
  sign("x-amz-content-sha256", params.payload_sha256_hex);
  sign("x-amz-date", params.amz_date);
  if (token)
    sign("x-amz-security-token", params.keys.session_token);
  if (precondition == Precondition::GenerationMatchZero)
    sign("x-goog-if-generation-match", "0");

  const auto size = authorization(
      hash,
      {.method = "PUT",
       .canonical_uri = path,
       .canonical_query = "",
       .headers = std::span<const Header>(signed_headers.data(), n),
       .payload_sha256_hex = params.payload_sha256_hex,
       .amz_date = params.amz_date,
       .region = target.region,
       .service = "s3",
       .access_key_id = params.keys.access_key_id,
       .secret_access_key = params.keys.secret_access_key},
      auth_);
  if (!size)
    return std::unexpected(size.error() == SignError::Overflow
                               ? RequestError::Overflow
                               : RequestError::Sign);
  for (std::size_t i = 0; i < n; ++i)
    if (signed_headers[i].name != "host")
      add(signed_headers[i].name, signed_headers[i].value);
  add("authorization", std::string_view(auth_.data(), *size));
  return {};
}

std::expected<void, RequestError>
PutRequest::build_azure(const ResolvedTarget &target, const PutParams &params) {
  // The syntax and the permissions only. The commit checks se against the
  // clock, and an expired SAS comes back as 403, which stops the uploader.
  if (!validate_sas(params.sas, 0))
    return std::unexpected(RequestError::BadSas);

  const auto host = connect_host(target, host_);
  if (!host)
    return std::unexpected(RequestError::Overflow);
  host_size_ = *host;
  // Azure signs nothing on the device, the Host is only kept for
  // host_header(). The port is always the https default.
  text::Writer signed_host(host_header_);
  signed_host.put(std::string_view(host_.data(), host_size_));
  if (!signed_host.ok())
    return std::unexpected(RequestError::Overflow);
  host_header_size_ = signed_host.size();

  std::array<char, 1 + kMaxBucket + 1 + kMaxObjectKey> raw_path{};
  text::Writer raw(raw_path);
  raw.put('/');
  raw.put(target.bucket);
  raw.put('/');
  raw.put(params.key);
  if (!raw.ok())
    return std::unexpected(RequestError::Overflow);
  const auto path_size = encode_path(raw.view(), path_);
  if (!path_size)
    return std::unexpected(RequestError::Overflow);
  path_size_ = *path_size;
  query_ = params.sas;

  // A SAS signs no body hash, so Content-MD5 is the end to end check here.
  // The engine takes it in its first pass over the file.
  if (sends_content_md5(target))
    add("content-md5", params.content_md5);
  add("content-type", content_type_of(params.kind));
  if (precondition_for(target, params.kind) != Precondition::None)
    add("if-none-match", "*");
  if (const auto cache = cache_control_for(target, params.kind); !cache.empty())
    add("x-ms-blob-cache-control", cache);
  add("x-ms-blob-type", "BlockBlob");
  if (!params.http_date.empty())
    add("x-ms-date", params.http_date);
  add("x-ms-version", kAzureVersion);
  return {};
}

HttpRequest PutRequest::http(std::uint64_t body_bytes, BodySource *body) const {
  return {.method = "PUT",
          .scheme = scheme_,
          .host = {host_.data(), host_size_},
          .port = port_,
          .path = {path_.data(), path_size_},
          .query = query_,
          .headers = headers(),
          .body_bytes = body_bytes,
          .body = body};
}

std::expected<std::array<char, kHttpDateBytes>, SignError>
format_http_date(std::int64_t utc_seconds) {
  // The same range as format_amz_date.
  if (!format_amz_date(utc_seconds))
    return std::unexpected(SignError::BadDate);
  const std::int64_t days = utc_seconds / 86400;
  const std::int64_t rest = utc_seconds % 86400;
  const text::Civil civil = text::civil_from_days(days);
  std::array<char, kHttpDateBytes> out{};
  text::Writer w(out);
  // 1970-01-01 was a Thursday.
  w.put(kWeekdays[static_cast<std::size_t>(days % 7)]);
  w.put(", ");
  std::array<char, 4> digits{};
  text::put_digits(std::span(digits).first(2), civil.day);
  w.put(std::string_view(digits.data(), 2));
  w.put(' ');
  w.put(kMonths[static_cast<std::size_t>(civil.month - 1)]);
  w.put(' ');
  text::put_digits(digits, civil.year);
  w.put(std::string_view(digits.data(), 4));
  w.put(' ');
  const std::array<std::int64_t, 3> clock = {rest / 3600, rest / 60 % 60,
                                             rest % 60};
  for (std::size_t i = 0; i < clock.size(); ++i) {
    text::put_digits(std::span(digits).first(2), static_cast<int>(clock[i]));
    w.put(std::string_view(digits.data(), 2));
    w.put(i + 1 < clock.size() ? ':' : ' ');
  }
  w.put("GMT");
  if (!w.ok())
    return std::unexpected(SignError::Overflow);
  return out;
}

PutClass classify_response(TargetKind kind, int status,
                           std::string_view error_code) {
  if (kind != TargetKind::AzureSas)
    return classify_put(status, error_code);
  if (status == 409 && error_code == "BlobAlreadyExists")
    return PutClass::Exists;
  const PutClass put = classify_put(status, error_code);
  // Azure has no session token, so nothing expires but the SAS itself.
  return put == PutClass::Expired ? PutClass::Auth : put;
}

} // namespace opensensor::upload
