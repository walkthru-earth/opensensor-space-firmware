#include "os_upload_session.h"

#include "os_upload_text.h"

#include <os_crc32.h>

#include <algorithm>

namespace opensensor::upload {
namespace {

// Streams one archive file and keeps a running crc32 of what was sent.
class ArchiveBody final : public BodySource {
public:
  ArchiveBody(Archive &archive, std::string_view name)
      : archive_(archive), name_(name) {}

  std::expected<std::size_t, IoError>
  read(std::uint64_t offset, std::span<std::uint8_t> out) override {
    auto got = archive_.read(name_, offset, out);
    if (got && offset == sent_) {
      crc_ = crc::crc32_update(crc_, out.first(*got));
      sent_ += *got;
    }
    return got;
  }

  [[nodiscard]] std::uint32_t crc() const { return crc::crc32_finish(crc_); }
  [[nodiscard]] std::uint64_t sent() const { return sent_; }

private:
  Archive &archive_;
  std::string_view name_;
  std::uint32_t crc_ = crc::kCrc32Init;
  std::uint64_t sent_ = 0;
};

// Fixed size form bodies, the STS request.
class SpanBody final : public BodySource {
public:
  explicit SpanBody(std::span<const char> data) : data_(data) {}

  std::expected<std::size_t, IoError>
  read(std::uint64_t offset, std::span<std::uint8_t> out) override {
    if (offset > data_.size())
      return std::unexpected(IoError::Failed);
    const std::size_t n =
        std::min<std::size_t>(out.size(), data_.size() - offset);
    for (std::size_t i = 0; i < n; ++i)
      out[i] = static_cast<std::uint8_t>(data_[offset + i]);
    return n;
  }

private:
  std::span<const char> data_;
};

} // namespace

StepResult Session::step(const Inputs &in, std::int64_t utc_s) {
  const Gate gate = decide(state_, in);
  if (gate != Gate::Run)
    return {.gate = gate, .outcome = Outcome::NothingPending};
  if (state_.stopped)
    // The key changed since the stop, so the old credentials go too.
    creds_.wipe();
  const Outcome outcome = run(utc_s);
  apply(state_, outcome, in);
  return {.gate = gate, .outcome = outcome};
}

Outcome Session::run(std::int64_t utc_s) {
  NextFile next(ledger_);
  if (!archive_.list(next))
    return Outcome::Transient;
  if (!next.found())
    return Outcome::NothingPending;
  // NextFile owns the name buffer, keep it alive for the whole upload.
  return put(next.name(), next.bytes(), utc_s);
}

std::optional<Outcome> Session::refresh(std::int64_t utc_s) {
  creds_.wipe();
  std::array<char, kStsBodyMax> body{};
  const auto size =
      build_sts_body({.role_arn = config_.role_arn,
                      .session_name = config_.session_name,
                      .web_identity_token = config_.secrets.api_key,
                      .duration_s = kStsDurationSeconds},
                     body);
  if (!size) {
    text::secure_zero(body);
    return Outcome::RequestRejected;
  }
  const std::array headers = {
      Header{.name = "content-type", .value = kStsContentType},
  };
  SpanBody source(std::span<const char>(body.data(), *size));
  // SourceCoop takes no endpoint, so the key only ever goes to
  // https://data.source.coop.
  auto response = transport_.send({.method = "POST",
                                   .scheme = Scheme::Https,
                                   .host = kSourceCoopHost,
                                   .port = 0,
                                   .path = kStsPath,
                                   .headers = headers,
                                   .body_bytes = *size,
                                   .body = &source},
                                  response_);
  text::secure_zero(body);
  if (!response)
    return Outcome::Transient;
  const std::string_view xml(response_.data(), response->body_bytes);
  if (response->status < 200 || response->status >= 300 ||
      response->truncated) {
    const Outcome outcome =
        classify_sts_failure(response->status, error_code(xml));
    text::secure_zero(response_);
    return outcome;
  }
  const auto parsed = parse_sts_response(xml, creds_);
  text::secure_zero(response_);
  if (!parsed)
    return Outcome::Transient;
  if (creds_.expires_utc_s <= utc_s + kRefreshMarginSeconds) {
    creds_.wipe();
    return Outcome::Transient;
  }
  return std::nullopt;
}

Outcome Session::put(std::string_view name, std::uint64_t bytes,
                     std::int64_t utc_s) {
  // Checked on every put, so a bad target stops before any byte leaves.
  const auto target = validate_target(config_.target);
  if (!target)
    return Outcome::RequestRejected;
  std::array<char, kMaxKeyRoot> root_buffer{};
  const auto root_size = key_root(*target, root_buffer);
  if (!root_size)
    return Outcome::RequestRejected;
  const std::string_view root(root_buffer.data(), *root_size);
  const auto key_size = object_key(config_.destination, root, name, key_);
  if (!key_size)
    return key_size.error() == KeyError::OutsideTarget
               ? Outcome::OutsideTarget
               : Outcome::RequestRejected;
  const std::string_view object(key_.data(), *key_size);
  if (!key_within_target(config_.destination, root, object))
    return Outcome::OutsideTarget;

  SigningKeys keys{};
  switch (target->kind) {
  case TargetKind::SourceCoop:
    if (!creds_.present() ||
        creds_.expires_utc_s <= utc_s + kRefreshMarginSeconds) {
      if (const auto failed = refresh(utc_s))
        return *failed;
    }
    keys = {.access_key_id = creds_.key_id(),
            .secret_access_key = creds_.secret(),
            .session_token = creds_.token()};
    break;
  case TargetKind::S3:
    if (!key_id_ok(config_.secrets.access_key_id) ||
        config_.secrets.secret_access_key.empty())
      return Outcome::RequestRejected;
    keys = {.access_key_id = config_.secrets.access_key_id,
            .secret_access_key = config_.secrets.secret_access_key};
    break;
  case TargetKind::AzureSas:
    break;
  }

  // First pass, the payload hash for the signature and the crc for the
  // ledger. The size must match the listing.
  hash_.begin();
  std::uint32_t crc = crc::kCrc32Init;
  std::uint64_t offset = 0;
  while (offset < bytes) {
    const auto got = archive_.read(name, offset, chunk_);
    if (!got || *got == 0)
      return Outcome::Transient;
    hash_.update(std::span<const std::uint8_t>(chunk_.data(), *got));
    crc = crc::crc32_update(crc, std::span(chunk_).first(*got));
    offset += *got;
  }
  crc = crc::crc32_finish(crc);
  Digest payload{};
  if (offset != bytes || !hash_.finish(payload))
    return Outcome::Transient;
  HexDigest payload_hex{};
  to_hex(payload, payload_hex);

  const auto date = format_amz_date(utc_s);
  const auto http_date = format_http_date(utc_s);
  if (!date || !http_date)
    return Outcome::Transient;

  // The session puts Parquet only today (NextFile). The wiring step passes
  // the planned kind (plan_next) here.
  const auto built = request_.build(
      hash_, *target,
      {.kind = ObjectKind::Parquet,
       .key = object,
       .payload_sha256_hex = {payload_hex.data(), payload_hex.size()},
       .amz_date = {date->data(), date->size()},
       .keys = keys,
       .http_date = {http_date->data(), http_date->size()},
       .sas = config_.secrets.sas});
  if (!built)
    return Outcome::RequestRejected;

  ArchiveBody body(archive_, name);
  auto response = transport_.send(request_.http(bytes, &body), response_);
  request_.wipe();
  if (!response)
    return Outcome::Transient;
  const std::string_view reply(response_.data(), response->body_bytes);
  const PutClass put_class =
      classify_response(target->kind, response->status, error_code(reply));
  switch (put_class) {
  case PutClass::Created:
  case PutClass::Exists: {
    // The store checked the signed body hash (S3) or took the declared
    // length (Azure), so a 2xx means it holds the bytes the first pass
    // read. A stream that did not match is retried.
    if (put_class == PutClass::Created &&
        (body.sent() != bytes || body.crc() != crc))
      return Outcome::Transient;
    const LedgerEntry entry{
        .name = name,
        .bytes = bytes,
        .crc32 = crc,
        .etag = put_class == PutClass::Created
                    ? sanitize_etag(response->etag_view())
                    : std::string_view("-"),
    };
    if (!ledger_.append(entry))
      // The object is up. The next run gets a 412 and records it then.
      return Outcome::Transient;
    return put_class == PutClass::Created ? Outcome::Uploaded
                                          : Outcome::AlreadyUploaded;
  }
  case PutClass::Expired:
    // Only the SourceCoop STS credentials can be renewed here. An s3 target
    // sends no token, so an ExpiredToken there waits for the phone, like an
    // expired SAS.
    creds_.wipe();
    return target->kind == TargetKind::SourceCoop ? Outcome::Transient
                                                  : Outcome::AuthRejected;
  case PutClass::Auth:
    creds_.wipe();
    return Outcome::AuthRejected;
  case PutClass::Transient:
    return Outcome::Transient;
  case PutClass::Rejected:
    return Outcome::RequestRejected;
  }
  return Outcome::Transient;
}

} // namespace opensensor::upload
