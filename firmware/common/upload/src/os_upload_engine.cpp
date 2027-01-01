#include "os_upload_engine.h"

#include "os_upload_text.h"

#include <os_crc32.h>
#include <os_js_text.h>

#include <algorithm>
#include <utility>

namespace opensensor::upload {
namespace {

// A planned file, read through the storage port. Keeps a running crc32 of
// the bytes the transport sent.
class FileBody final : public BodySource {
public:
  FileBody(StoragePort &storage, const PlannedObject &object)
      : storage_(storage), object_(object) {}

  std::expected<std::size_t, IoError>
  read(std::uint64_t offset, std::span<std::uint8_t> out) override {
    // The engine reads a file twice, once to hash it and once for the
    // transport, so the crc starts again with each pass.
    if (offset == 0)
      restart();
    const auto got = storage_.read(object_, offset, out);
    if (!got) {
      error_ = got.error();
      return std::unexpected(IoError::Failed);
    }
    if (offset == sent_) {
      crc_ = crc::crc32_update(crc_, out.first(*got));
      sent_ += *got;
    }
    return *got;
  }

  [[nodiscard]] std::uint32_t crc() const { return crc::crc32_finish(crc_); }
  [[nodiscard]] std::uint64_t sent() const { return sent_; }
  [[nodiscard]] std::optional<StorageError> error() const { return error_; }
  void restart() {
    crc_ = crc::kCrc32Init;
    sent_ = 0;
  }

private:
  StoragePort &storage_;
  const PlannedObject &object_;
  std::uint32_t crc_ = crc::kCrc32Init;
  std::uint64_t sent_ = 0;
  std::optional<StorageError> error_{};
};

// Bytes already in memory, the STS form, a rendered Collection or a probe.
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

bool firmware_char(char c) {
  return text::is_alnum(c) || c == '.' || c == '_' || c == '+' || c == '-';
}

bool lower_hex32(std::string_view s) {
  return s.size() == 32 && std::ranges::all_of(s, text::is_lower_hex);
}

bool thing_uuid_char(char c) {
  return text::is_lower(c) || text::is_digit(c) || c == '-' || c == '_';
}

// 400, 501 or NotImplemented, a store that refuses the create only header. Only
// the class Rejected can say so. A wrong region, an ended key and a busy store
// can be a 400 too, a refused key or a lost request has no answer of the store,
// and `status` can then be from an older request (#336). A digest error is
// about Content-MD5 or the body.
bool header_refused(ErrClass err, int status, std::string_view code) {
  if (err != ErrClass::Rejected || code == "InvalidDigest" ||
      code == "InvalidMd5")
    return false;
  return status == 400 || status == 501 || code == "NotImplemented";
}

ErrClass target_err(TargetError error) {
  return error == TargetError::HttpRefused ? ErrClass::HttpRefused
                                           : ErrClass::Config;
}

} // namespace

bool PlannedObject::set(std::string_view object) {
  if (object.size() > name.size()) {
    size = 0;
    return false;
  }
  std::ranges::copy(object, name.begin());
  size = object.size();
  return true;
}

Target StoredTarget::target() const {
  return {.kind = kind,
          .flavor = flavor,
          .endpoint = endpoint.view(),
          .public_endpoint = public_endpoint.view(),
          .region = region.view(),
          .bucket = bucket.view(),
          .product = product.view(),
          .account = account.view(),
          .style = style,
          .prefix = prefix.view(),
          .create_only = create_only,
          .public_url_base = {},
          .allow_http_lan = http_lan};
}

void StoredTarget::wipe() {
  endpoint.wipe();
  public_endpoint.wipe();
  region.wipe();
  bucket.wipe();
  product.wipe();
  account.wipe();
  prefix.wipe();
  source_url.wipe();
  host_name.wipe();
  host_url.wipe();
  key_id.wipe();
  secret.wipe();
  service_account.wipe();
  sc_key.wipe();
  sas.wipe();
  ca_pem.wipe();
  *this = StoredTarget{};
}

std::expected<std::size_t, KeyError>
probe_key(std::string_view root, std::string_view thing, bool create,
          std::string_view boot, std::uint32_t n, std::span<char> out) {
  if (!key_root_ok(root))
    return std::unexpected(KeyError::BadRoot);
  if (thing.empty() || thing.size() > 64 ||
      !std::ranges::all_of(thing, thing_uuid_char) || !lower_hex32(boot) ||
      n == 0)
    return std::unexpected(KeyError::BadName);
  text::Writer w(out.size() > kMaxObjectKey ? out.first(kMaxObjectKey) : out);
  if (!root.empty()) {
    w.put(root);
    w.put('/');
  }
  w.put("_probe/thing=");
  w.put(thing);
  w.put(create ? "/create/" : "/overwrite/");
  w.put(boot);
  w.put('-');
  w.put_uint(n);
  w.put(".json");
  if (!w.ok())
    return std::unexpected(KeyError::Overflow);
  return w.size();
}

CollectionState collection_state(std::string_view host_name,
                                 std::string_view host_url,
                                 std::string_view source_url,
                                 std::string_view owner_provider,
                                 std::string_view owner_url) {
  if (owner_provider.empty())
    return CollectionState::NoProvider;
  if (host_name.empty())
    return owner_url.empty() ? CollectionState::NoHostUrl : CollectionState::Ok;
  if (host_url.empty())
    return CollectionState::NoHostUrl;
  // The Collection builder's mirror rule, JavaScript trim() and an ASCII
  // case fold (#287).
  if (!js::same_provider_name(host_name, owner_provider) && source_url.empty())
    return CollectionState::NoSourceUrl;
  return CollectionState::Ok;
}

Engine::~Engine() { wipe_secrets(); }

void Engine::wipe_secrets() {
  stored_.wipe();
  creds_.wipe();
  request_.wipe();
  text::secure_zero(response_);
  text::secure_zero(sts_body_);
}

bool Engine::request_test() {
  if (test_pending_ || status_.test.state == TestState::Running)
    return false;
  test_pending_ = true;
  status_.test = TestStatus{.state = TestState::Running};
  return true;
}

void Engine::reload() {
  const std::uint32_t generation = source_.generation();
  const std::uint32_t reloads = source_.reloads();
  const bool same = seen_ && generation == generation_ && reloads == reloads_;
  if (loaded_ && same)
    return;
  // The old target, its secrets and the STS session go.
  stored_.wipe();
  creds_.wipe();
  loaded_ = seen_ = true;
  if (!same) {
    // A new commit, a forget or the stored target checked again. A stop or
    // backoff of the old target no longer holds. After park() alone it does.
    generation_ = generation;
    reloads_ = reloads;
    policy_ = collection_policy_ = PolicyState{};
    stop_err_ = ErrClass::None;
    collection_due_ = true;
    end_file_wait();
    status_.err = ErrClass::None;
    status_.code.clear();
    // Another destination has its own counts, the next plan brings them.
    status_.taken = kQueuedUnknown;
    status_.refused = kQueuedUnknown;
  }
  const auto loaded = source_.load(stored_);
  load_error_ = loaded ? std::nullopt : std::optional(loaded.error());
  if (!loaded)
    stored_.wipe();
  target_ = stored_.target();
}

void Engine::park() {
  wipe_secrets();
  target_ = Target{};
  resolved_ = ResolvedTarget{};
  loaded_ = false;
  status_.state = State::Off;
}

CollectionState Engine::collection_state(const Environment &env) const {
  if (load_error_)
    return CollectionState::NoTarget;
  return upload::collection_state(
      stored_.host_name.view(), stored_.host_url.view(),
      stored_.source_url.view(), env.owner_provider, env.owner_url);
}

State Engine::gate(const Environment &env) {
  if (!source_.on())
    return State::Off;
  if (load_error_ == LoadError::NoTarget)
    return State::NoTarget;
  if (load_error_ == LoadError::Damaged) {
    status_.err = ErrClass::Config;
    status_.code.clear();
    return State::Stopped;
  }
  if (policy_.stopped)
    return State::Stopped;
  if (!env.network_up)
    return State::WaitNetwork;
  if (!utc_trusted(env.clock))
    return State::WaitClock;
  if (!env.storage_ready)
    return State::WaitStorage;
  return backing_off(policy_, env.mono_ms) ? State::Backoff : State::Uploading;
}

bool Engine::backing_off(const PolicyState &policy, std::uint64_t mono_ms) {
  if (policy.failures == 0 || mono_ms >= policy.retry_at_ms)
    return false;
  const std::uint64_t left = policy.retry_at_ms - mono_ms;
  status_.retry_s = static_cast<std::uint32_t>(
      std::min<std::uint64_t>((left + 999) / 1000, kBackoffMaxMs / 1000));
  return true;
}

StepResult Engine::step(const Environment &env) {
  reload();
  reply_code_.clear();
  if (retry_pending_) {
    retry_pending_ = false;
    offer_refused_ = true;
    policy_ = collection_policy_ = PolicyState{};
    stop_err_ = ErrClass::None;
    end_file_wait();
  }
  if (env.mono_ms >= files_until_ms_)
    end_file_wait();
  status_.collection = collection_state(env);
  if (test_pending_) {
    test_pending_ = false;
    run_test(env);
    return {.state = status_.state, .tested = true};
  }
  const State state = gate(env);
  if (state != State::Uploading) {
    status_.state = state;
    return {.state = state};
  }
  if (const auto put_file = run(env))
    return *put_file;
  return run_collection(env);
}

std::optional<ErrClass> Engine::resolve(std::int64_t utc_s) {
  const auto resolved = validate_target(target_);
  if (!resolved)
    return target_err(resolved.error());
  resolved_ = *resolved;
  const auto root = key_root(resolved_, root_);
  if (!root)
    return ErrClass::Config;
  root_size_ = *root;
  ledger_ = ledger_id(resolved_);
  if (target_.kind == TargetKind::AzureSas) {
    // A SAS that passed at commit and fails now has passed its se.
    if (!validate_sas(stored_.sas.view(), 0))
      return ErrClass::Config;
    if (!validate_sas(stored_.sas.view(), utc_s))
      return ErrClass::Expired;
  }
  return std::nullopt;
}

std::optional<ErrClass> Engine::refresh(std::int64_t utc_s) {
  creds_.wipe();
  std::array<char, 2 + 82 + 40> role{};
  text::Writer arn(role);
  arn.put("arn:aws:iam::");
  arn.put(stored_.service_account.view());
  arn.put(":role/FullAccess");
  const auto size =
      arn.ok() ? build_sts_body({.role_arn = arn.view(),
                                 .session_name = config_.board,
                                 .web_identity_token = stored_.sc_key.view(),
                                 .duration_s = kStsDurationSeconds},
                                sts_body_)
               : std::unexpected(StsBuildError::Overflow);
  if (!size) {
    text::secure_zero(sts_body_);
    return ErrClass::Config;
  }
  const std::array headers = {
      Header{.name = "content-type", .value = kStsContentType},
  };
  SpanBody source(std::span<const char>(sts_body_.data(), *size));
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
  text::secure_zero(sts_body_);
  if (!response)
    return transport_err(response.error().error);
  status_.http = response->status;
  const std::string_view xml(response_.data(), response->body_bytes);
  if (response->status < 200 || response->status >= 300 ||
      response->truncated) {
    const std::string_view code = error_code(xml);
    reply_code_.set(code);
    const ErrClass err = classify_sts(response->status, code);
    text::secure_zero(response_);
    return err;
  }
  const auto parsed = parse_sts_response(xml, creds_);
  text::secure_zero(response_);
  if (!parsed || creds_.expires_utc_s <= utc_s + kRefreshMarginSeconds) {
    creds_.wipe();
    return ErrClass::Sts;
  }
  return std::nullopt;
}

std::optional<ErrClass> Engine::signing_keys(std::int64_t utc_s,
                                             SigningKeys &keys) {
  switch (target_.kind) {
  case TargetKind::SourceCoop:
    if (!creds_.present() ||
        creds_.expires_utc_s <= utc_s + kRefreshMarginSeconds) {
      if (const auto failed = refresh(utc_s))
        return failed;
    }
    keys = {.access_key_id = creds_.key_id(),
            .secret_access_key = creds_.secret(),
            .session_token = creds_.token()};
    return std::nullopt;
  case TargetKind::S3:
    if (!key_id_ok(stored_.key_id.view()) || stored_.secret.size == 0)
      return ErrClass::Config;
    keys = {.access_key_id = stored_.key_id.view(),
            .secret_access_key = stored_.secret.view()};
    return std::nullopt;
  case TargetKind::AzureSas:
    keys = {};
    return std::nullopt;
  }
  return ErrClass::Config;
}

Engine::PutResult Engine::put(ObjectKind kind, std::string_view key,
                              BodySource &body, std::uint64_t bytes,
                              std::int64_t utc_s) {
  PutResult result = put_once(kind, key, body, bytes, utc_s);
  if (result.verdict == Verdict::Refresh) {
    // source.coop ExpiredToken. New credentials and the same PUT once more.
    creds_.wipe();
    result = put_once(kind, key, body, bytes, utc_s);
    if (result.verdict == Verdict::Refresh)
      result = {.verdict = Verdict::Failed, .err = ErrClass::Sts};
  }
  return result;
}

Engine::PutResult Engine::put_once(ObjectKind kind, std::string_view key,
                                   BodySource &body, std::uint64_t bytes,
                                   std::int64_t utc_s) {
  const auto failed = [](ErrClass err) {
    return PutResult{.verdict = Verdict::Failed, .err = err};
  };
  SigningKeys keys{};
  if (const auto err = signing_keys(utc_s, keys))
    return failed(*err);

  // First pass, the payload hash for the signature, the MD5 for Content-MD5,
  // the crc for the ledger and, for a File Item, its extent. The size must
  // match the plan.
  PutResult result;
  const bool with_md5 = sends_content_md5(resolved_);
  hash_.begin();
  md5_.begin();
  std::uint32_t crc = crc::kCrc32Init;
  ExtentScan extent;
  std::uint64_t offset = 0;
  while (offset < bytes) {
    const auto want = std::min<std::uint64_t>(chunk_.size(), bytes - offset);
    const auto got = body.read(
        offset, std::span(chunk_).first(static_cast<std::size_t>(want)));
    if (!got || *got == 0)
      return failed(ErrClass::Io);
    const auto data = std::span<const std::uint8_t>(chunk_.data(), *got);
    hash_.update(data);
    if (with_md5)
      md5_.update(data);
    crc = crc::crc32_update(crc, data);
    if (kind == ObjectKind::Sidecar)
      extent.feed(data);
    offset += *got;
  }
  result.crc = crc::crc32_finish(crc);
  Digest payload{};
  if (offset != bytes || !hash_.finish(payload))
    return failed(ErrClass::Io);
  if (kind == ObjectKind::Sidecar) {
    const auto read = extent.finish();
    if (read)
      result.extent = *read;
  }
  HexDigest payload_hex{};
  to_hex(payload, payload_hex);
  const md5::Base64 content_md5 = md5::to_base64(md5_.finish());

  const auto date = format_amz_date(utc_s);
  const auto http_date = format_http_date(utc_s);
  if (!date || !http_date)
    return failed(ErrClass::Skew);
  const auto built = request_.build(
      hash_, resolved_,
      {.kind = kind,
       .key = key,
       .payload_sha256_hex = {payload_hex.data(), payload_hex.size()},
       .content_md5 = {content_md5.data(), content_md5.size()},
       .amz_date = {date->data(), date->size()},
       .keys = keys,
       .http_date = {http_date->data(), http_date->size()},
       .sas = stored_.sas.view()});
  if (!built)
    return failed(ErrClass::Config);

  // Second pass, streamed to the socket. A file must send the bytes the
  // first pass hashed.
  HttpRequest http = request_.http(bytes, &body);
  http.ca_pem = stored_.ca_pem.view();
  auto response = transport_.send(http, response_);
  request_.wipe();
  if (!response) {
    result.verdict = Verdict::Failed;
    result.err = transport_err(response.error().error);
    result.maybe_stored = response.error().body_sent;
    return result;
  }
  status_.http = response->status;
  const std::string_view reply(response_.data(), response->body_bytes);
  const std::string_view code = error_code(reply);
  const bool header = precondition_for(resolved_, kind) != Precondition::None;
  // A body with a second code is damaged, so it neither refuses a file nor
  // makes it wait for its day. Nor does one that was cut wait, as the rest may
  // hold a second code.
  const bool one_code = reply.find("<Code>") == reply.rfind("<Code>");
  const auto not_before =
      one_code && !response->truncated
          ? file_too_early(kind, response->status, code, reply, utc_s)
          : std::nullopt;
  const Reply verdict =
      not_before ? Reply{.verdict = Verdict::Early}
      : one_code && file_refused(kind, response->status, code)
          ? Reply{.verdict = Verdict::Refused}
          : classify_reply(target_.kind, response->status, code, header);
  result.not_before = not_before.value_or(0);
  result.verdict = verdict.verdict;
  result.err = verdict.err;
  result.answered = true;
  // A gateway can fail after the store took the object. Throttling comes
  // before it, and it has its own class.
  result.maybe_stored = verdict.verdict == Verdict::Failed &&
                        response->status >= 500 &&
                        verdict.err != ErrClass::Throttled;
  if (verdict.verdict == Verdict::Failed)
    reply_code_.set(code);
  if (verdict.verdict == Verdict::Created) {
    // The response goes out of scope here, so keep the ETag.
    const std::string_view etag = reply_etag(response->etag_view());
    std::ranges::copy(etag, etag_.begin());
    result.etag = std::string_view(etag_.data(), etag.size());
  } else
    result.etag = "-";
  return result;
}

std::expected<void, StorageError> Engine::restore_put() {
  if (!sent_loaded_) {
    const auto loaded = storage_.load_put(config_.thing, sent_);
    if (!loaded)
      return std::unexpected(loaded.error());
    sent_loaded_ = true;
    sent_known_ = sent_stored_ = sent_current_ = *loaded;
  }
  // The target changed, so the store of that PUT is not this one.
  if (sent_known_ && sent_.ledger != ledger_)
    forget_put();
  return {};
}

void Engine::remember(const PlannedObject &object, std::uint32_t crc,
                      bool save) {
  if (!sent_known_ ||
      !sent_.matches(object.view(), object.bytes, crc, ledger_)) {
    sent_current_ = false;
    sent_known_ = sent_.set(object.view(), object.bytes, crc, ledger_);
  }
  // A failed save leaves the copy in RAM, which a restart loses.
  if (save && sent_known_ && !sent_current_ && storage_.save_put(&sent_))
    sent_stored_ = sent_current_ = true;
}

void Engine::forget_put() {
  sent_known_ = sent_current_ = false;
  // An entry that could not be erased names an object the ledger holds, or
  // another destination, so it never matches a 412.
  if (sent_stored_ && storage_.save_put(nullptr))
    sent_stored_ = false;
}

void Engine::end_file_wait() {
  wait_from_ = kNoWait;
  files_until_ms_ = 0;
  status_.wait_until = 0;
}

void Engine::clear_backoff() {
  policy_.failures = 0;
  policy_.retry_at_ms = 0;
  status_.err = ErrClass::None;
  status_.code.clear();
}

void Engine::succeed(std::uint64_t bytes, std::int64_t utc_s) {
  if (status_.done < UINT32_MAX)
    ++status_.done;
  bytes_put_ += bytes;
  status_.kib = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(bytes_put_ / 1024, UINT32_MAX));
  status_.last_ok = utc_s;
}

void Engine::fail(PolicyState &policy, ErrClass err, const Environment &env) {
  status_.err = err;
  status_.code = reply_code_;
  status_.last_err = env.utc_s;
  if (stops(err)) {
    policy_.stopped = true;
    policy_.stopped_key_generation = generation_;
    stop_err_ = err;
    status_.state = State::Stopped;
    // Wipe the session, so a stop never keeps credentials that failed.
    creds_.wipe();
    return;
  }
  if (policy.failures < UINT32_MAX)
    ++policy.failures;
  const std::uint32_t delay = backoff_ms(policy.failures);
  policy.retry_at_ms = env.mono_ms + delay;
  status_.retry_s = delay / 1000;
  status_.state = State::Backoff;
}

std::expected<void, StorageError>
Engine::record_unsent(const PlannedObject &object) {
  if (object.refused)
    // Nothing in such an Item is used, so it is not read. A read error of it
    // would hold up every newer file.
    return storage_.record(
        {.name = object.view(), .bytes = object.bytes, .etag = kEtagUnsent},
        ledger_);
  FileBody body(storage_, object);
  ExtentScan scan;
  std::uint64_t offset = 0;
  while (offset < object.bytes) {
    const auto want =
        std::min<std::uint64_t>(chunk_.size(), object.bytes - offset);
    const auto got = body.read(
        offset, std::span(chunk_).first(static_cast<std::size_t>(want)));
    if (!got || *got == 0)
      return std::unexpected(body.error().value_or(StorageError::Io));
    scan.feed(std::span<const std::uint8_t>(chunk_.data(), *got));
    offset += *got;
  }
  // An Item without a readable extent is recorded too, or it would be read for
  // ever. A sent one does the same.
  const auto extent = scan.finish();
  return storage_.record(
      {.name = object.view(),
       .bytes = object.bytes,
       .crc32 = body.crc(),
       .etag = kEtagUnsent,
       .extent = extent ? std::optional(*extent) : std::nullopt},
      ledger_);
}

std::optional<StepResult> Engine::run(const Environment &env) {
  StepResult out{.state = State::Uploading};
  const auto stop_or_back_off = [&](ErrClass err) {
    fail(policy_, err, env);
    out.err = err;
    out.state = status_.state;
    return out;
  };
  if (const auto err = resolve(env.utc_s))
    return stop_or_back_off(*err);
  const Destination dest{.tree = config_.tree,
                         .board = config_.board,
                         .prod_prefix = {},
                         .thing = config_.thing};

  const auto storage_failed = [&](StorageError error) {
    if (error != StorageError::NotReady)
      return stop_or_back_off(ErrClass::Io);
    status_.state = State::WaitStorage;
    return StepResult{.state = State::WaitStorage};
  };
  if (const auto restored = restore_put(); !restored)
    return storage_failed(restored.error());
  const auto plan = storage_.plan(config_.thing, ledger_, env.utc_s,
                                  offer_refused_, wait_from_);
  if (!plan)
    return storage_failed(plan.error());
  offer_refused_ = false;
  if (plan->queued != kQueuedUnknown)
    status_.queued = plan->queued;
  if (plan->taken != kQueuedUnknown)
    status_.taken = plan->taken;
  if (plan->refused != kQueuedUnknown)
    status_.refused = plan->refused;
  if (!plan->next) {
    if (plan->more) {
      // The walk is still going through days, the census among them. A walk
      // that only looks again for files that wait stays idle on page 11, and
      // one while the Collection backs off stays there.
      if (status_.state != State::Idle &&
          (status_.state != State::Backoff || collection_policy_.failures == 0))
        status_.state = State::Uploading;
      return StepResult{.state = State::Uploading};
    }
    return std::nullopt;
  }

  const PlannedObject &object = *plan->next;
  if (object.read_only) {
    // The store has the Parquet, so the summary covers it. The bytes there may
    // be others, so the Item stays here (0007). A refused Parquet is not in the
    // store, so its Item stays here too and changes no summary (#340).
    const auto recorded = record_unsent(object);
    if (!recorded && recorded.error() != StorageError::Gone)
      return storage_failed(recorded.error());
    if (recorded) {
      clear_backoff();
      collection_due_ = collection_due_ || !object.refused;
    }
    status_.state = State::Uploading;
    return out;
  }
  const std::string_view root(root_.data(), root_size_);
  const auto key_size = object_key(dest, root, object.view(), key_);
  if (!key_size ||
      !key_within_target(dest, root, std::string_view(key_.data(), *key_size)))
    return stop_or_back_off(ErrClass::Config);
  const std::string_view key(key_.data(), *key_size);

  FileBody body(storage_, object);
  out.attempted = true;
  out.kind = object.kind;
  out.bytes = object.bytes;
  PutResult put_result = put(object.kind, key, body, object.bytes, env.utc_s);
  // The store may keep only what the first pass hashed (0007).
  const bool as_hashed =
      body.sent() == object.bytes && body.crc() == put_result.crc;
  if (put_result.maybe_stored && as_hashed)
    remember(object, put_result.crc, true);
  if (put_result.verdict == Verdict::Exists) {
    // Our own retry only when the remembered PUT is this very object.
    const bool ours = sent_known_ && sent_.matches(object.view(), object.bytes,
                                                   put_result.crc, ledger_);
    put_result.verdict = ours ? Verdict::Exists : Verdict::Taken;
    put_result.etag = ours ? kEtagExists : kEtagTaken;
  }
  out.verdict = put_result.verdict;
  out.http = status_.http;
  if (put_result.verdict == Verdict::Early) {
    // This file and every later one wait, older ones go on. An answer that
    // comes during a wait is about an older file, so the new one covers both.
    // The store answered as it should, so no older error holds.
    clear_backoff();
    const std::uint64_t wait =
        early_wait_ms(put_result.not_before, env.utc_s, env.random);
    wait_from_ = file_order(object.view()).value_or(0);
    files_until_ms_ = env.mono_ms + wait;
    out.wait_s = static_cast<std::uint32_t>(wait / 1000);
    status_.wait_until = env.utc_s + out.wait_s;
    status_.state = State::Uploading;
    return out;
  }
  if (put_result.verdict == Verdict::Failed) {
    // A planned file that moved, such as a flash file copied to the card,
    // is planned again on the next step without a backoff.
    if (body.error() == StorageError::Gone) {
      out.err = ErrClass::None;
      return out;
    }
    if (body.error() == StorageError::NotReady) {
      status_.state = State::WaitStorage;
      out.state = State::WaitStorage;
      return out;
    }
    return stop_or_back_off(put_result.err);
  }
  // The store checked the signed body hash (S3) or Content-MD5 (Azure), so a
  // 2xx means it holds the bytes the first pass read. A stream that did not
  // match goes again, and a refusal of one says nothing about the file.
  const bool created = put_result.verdict == Verdict::Created;
  const bool refused = put_result.verdict == Verdict::Refused;
  if ((created || refused) && !as_hashed)
    return stop_or_back_off(ErrClass::Io);
  if (created)
    remember(object, put_result.crc, false);
  const bool taken = put_result.verdict == Verdict::Taken;
  const LedgerEntry entry{
      .name = object.view(),
      .bytes = object.bytes,
      .crc32 = put_result.crc,
      .etag = refused ? kEtagRefused : put_result.etag,
      // Also of a taken Item. Its Parquet is in the store, so the summary
      // covers it. Not of a refused one, whose content the store does not
      // accept.
      .extent = refused ? std::nullopt : put_result.extent,
  };
  if (!storage_.record(entry, ledger_)) {
    // The object is up. The next run gets a 412 for the remembered PUT and
    // records it then, also after a restart.
    if (created)
      remember(object, put_result.crc, true);
    return stop_or_back_off(ErrClass::Io);
  }
  if (sent_known_ && sent_.view() == object.view())
    forget_put();
  // The worker's counts moved with the same record, the next plan says so.
  if (status_.queued != kQueuedUnknown && status_.queued > 0)
    --status_.queued;
  status_.state = State::Uploading;
  if (taken || refused) {
    // Never in `done`. The file stays on the card and the next one goes on.
    clear_backoff();
    status_.last_err = env.utc_s;
    std::uint32_t &count = taken ? status_.taken : status_.refused;
    if (count < kQueuedUnknown - 1)
      ++count;
    return out;
  }
  // kib counts bytes put, so an object that was already there adds none
  // (#281 nit 3).
  clear_backoff();
  succeed(created ? object.bytes : 0, env.utc_s);
  collection_due_ = true;
  return out;
}

StepResult Engine::run_collection(const Environment &env) {
  // `queued` stays what the plan said, the files that wait.
  if (!collection_due_ || status_.collection != CollectionState::Ok) {
    status_.state = State::Idle;
    return {.state = State::Idle};
  }
  if (backing_off(collection_policy_, env.mono_ms)) {
    // A file that went up meanwhile cleared the error.
    if (status_.err != collection_err_) {
      clear_backoff();
      status_.err = collection_err_;
      status_.code = collection_code_;
    }
    status_.state = State::Backoff;
    return {.state = State::Backoff, .err = collection_err_};
  }
  // One try for the three. The backoff ends after all of them, or a store that
  // fails only the last one would be asked every 30 s for ever.
  const auto failed = [&](ErrClass err) {
    fail(collection_policy_, err, env);
    collection_err_ = err;
    collection_code_ = status_.code;
  };
  StepResult out{.state = State::Uploading};
  const Destination dest{.tree = config_.tree,
                         .board = config_.board,
                         .prod_prefix = {},
                         .thing = config_.thing};
  const CollectionContext context{.target = &resolved_,
                                  .destination = dest,
                                  .host_name = stored_.host_name.view(),
                                  .host_url = stored_.host_url.view(),
                                  .source_url = stored_.source_url.view(),
                                  .region = stored_.region.view(),
                                  .ledger = ledger_};
  // README.md and AGENTS.md first, so the Collection that links them goes
  // last in the batch.
  constexpr std::array<std::pair<ObjectKind, std::string_view>, 3> kFiles = {
      {{ObjectKind::Readme, kReadmeFile},
       {ObjectKind::Agents, kAgentsFile},
       {ObjectKind::Collection, kCollectionFile}}};
  const std::string_view root(root_.data(), root_size_);
  for (const auto &[kind, file] : kFiles) {
    const auto rendered = storage_.render(kind, context);
    if (!rendered) {
      if (rendered.error() == RenderError::NotReady) {
        status_.state = State::WaitStorage;
        return {.state = State::WaitStorage};
      }
      if (rendered.error() == RenderError::Unavailable) {
        // Memory or the stored extent may come back, so the batch stays
        // due and the engine backs off.
        failed(ErrClass::Io);
        return {.state = status_.state, .err = ErrClass::Io};
      }
      // Nothing to publish yet, or a builder refusal the worker logged.
      // Either way the next uploaded file tries again.
      collection_policy_ = PolicyState{};
      collection_due_ = false;
      status_.state = State::Idle;
      return {.state = State::Idle};
    }
    std::array<char, 6 + 64 + 1 + kCollectionFile.size()> name_buffer{};
    text::Writer name(name_buffer);
    name.put("thing=");
    name.put(config_.thing);
    name.put('/');
    name.put(file);
    if (!name.ok()) {
      failed(ErrClass::Config);
      return {.state = status_.state, .err = ErrClass::Config};
    }
    const auto key_size = object_key(dest, root, name.view(), key_);
    if (!key_size) {
      failed(ErrClass::Config);
      return {.state = status_.state, .err = ErrClass::Config};
    }
    SpanBody body(*rendered);
    out.attempted = true;
    out.kind = kind;
    out.bytes = rendered->size();
    const PutResult result = put(kind, std::string_view(key_.data(), *key_size),
                                 body, rendered->size(), env.utc_s);
    out.verdict = result.verdict;
    out.http = status_.http;
    if (result.verdict != Verdict::Created) {
      // These are plain overwrites, so only a 2xx counts.
      const ErrClass err =
          result.verdict == Verdict::Failed ? result.err : ErrClass::Rejected;
      failed(err);
      out.err = err;
      out.state = status_.state;
      return out;
    }
    succeed(rendered->size(), env.utc_s);
  }
  clear_backoff();
  collection_policy_ = PolicyState{};
  collection_due_ = false;
  status_.state = State::Idle;
  out.state = State::Idle;
  return out;
}

void Engine::run_test(const Environment &env) {
  TestStatus &t = status_.test;
  t = TestStatus{.state = TestState::Running};
  const auto finish = [&](TestResult result, ErrClass err) {
    t.state = TestState::Done;
    t.result = result;
    t.err = err;
    t.http = status_.http;
    t.at = utc_trusted(env.clock) ? env.utc_s : 0;
  };
  if (load_error_) {
    finish(TestResult::Failed, ErrClass::Config);
    return;
  }
  if (!env.network_up) {
    finish(TestResult::Failed, ErrClass::Offline);
    return;
  }
  if (!utc_trusted(env.clock)) {
    finish(TestResult::Failed, ErrClass::Clock);
    return;
  }
  if (const auto err = resolve(env.utc_s)) {
    finish(TestResult::Failed, *err);
    return;
  }
  const std::uint32_t n = ++tests_;
  const std::string_view root(root_.data(), root_size_);

  std::array<char, kProbeBodyMax> body_text{};
  text::Writer body(body_text);
  body.put("{\"probe\":1,\"thing\":\"");
  body.put(config_.thing);
  body.put("\",\"fw\":\"");
  if (config_.firmware.size() <= kMaxFirmwareId &&
      std::ranges::all_of(config_.firmware, firmware_char))
    body.put(config_.firmware);
  body.put("\",\"utc_s\":");
  body.put_uint(
      static_cast<std::uint64_t>(std::max<std::int64_t>(env.utc_s, 0)));
  body.put('}');
  if (!body.ok()) {
    finish(TestResult::Failed, ErrClass::Config);
    return;
  }

  // Step 2, the create probe, sent exactly like a Parquet.
  auto key = probe_key(root, config_.thing, true, config_.boot_id, n, key_);
  if (!key) {
    finish(TestResult::Failed, ErrClass::Config);
    return;
  }
  const bool header = precondition_for(resolved_, ObjectKind::CreateProbe) !=
                      Precondition::None;
  const auto probe = [&](ObjectKind kind) {
    SpanBody source(body.view());
    PutResult r = put(kind, std::string_view(key_.data(), *key), source,
                      body.size(), env.utc_s);
    return std::pair(r, reply_code_.view());
  };
  reply_code_.clear();
  auto [create, create_code] = probe(ObjectKind::CreateProbe);
  t.code.set(create_code);
  if (create.verdict != Verdict::Created) {
    if (header && create.verdict == Verdict::Failed &&
        header_refused(create.err, status_.http, create_code)) {
      t.create_only = CreateOnlyResult::Rejected;
      finish(TestResult::Failed, ErrClass::Rejected);
      return;
    }
    finish(TestResult::Failed,
           create.verdict == Verdict::Failed ? create.err : ErrClass::Rejected);
    return;
  }
  // Step 3, the same PUT again when a header is in use.
  if (header) {
    reply_code_.clear();
    auto [again, again_code] = probe(ObjectKind::CreateProbe);
    t.code.set(again_code);
    if (again.verdict == Verdict::Exists) {
      t.create_only = CreateOnlyResult::Honoured;
    } else if (again.verdict == Verdict::Created) {
      t.create_only = CreateOnlyResult::Ignored;
    } else if (header_refused(again.err, status_.http, again_code)) {
      t.create_only = CreateOnlyResult::Rejected;
      finish(TestResult::Failed, ErrClass::Rejected);
      return;
    } else {
      finish(TestResult::Failed, again.err);
      return;
    }
  } else {
    t.create_only = CreateOnlyResult::Off;
  }
  // Step 4, the overwrite probe twice, like the Collection.
  key = probe_key(root, config_.thing, false, config_.boot_id, n, key_);
  if (!key) {
    finish(TestResult::Failed, ErrClass::Config);
    return;
  }
  for (int i = 0; i < 2; ++i) {
    reply_code_.clear();
    auto [over, over_code] = probe(ObjectKind::OverwriteProbe);
    t.code.set(over_code);
    if (over.verdict != Verdict::Created) {
      // A key refused at the session is no word about the overwrite.
      if (over.answered && (status_.http == 401 || status_.http == 403)) {
        t.overwrite = OverwriteResult::Denied;
        finish(TestResult::Failed, ErrClass::Auth);
        return;
      }
      finish(TestResult::Failed,
             over.verdict == Verdict::Failed ? over.err : ErrClass::Rejected);
      return;
    }
  }
  t.overwrite = OverwriteResult::Ok;
  t.code.clear();
  finish(TestResult::Ok, ErrClass::None);
}

} // namespace opensensor::upload
