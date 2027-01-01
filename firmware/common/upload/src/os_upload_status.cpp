#include "os_upload_status.h"

#include "os_upload_policy.h"
#include "os_upload_text.h"

#include <algorithm>

namespace opensensor::upload {
namespace {

bool code_char(char c) { return text::is_alnum(c) || c == '.'; }

void put_text(text::Writer &w, std::string_view key, std::string_view value) {
  w.put('"');
  w.put(key);
  w.put("\":\"");
  // Every value here is a fixed name or an ErrCode, [A-Za-z0-9._] only.
  w.put(value);
  w.put('"');
}

void put_nullable_text(text::Writer &w, std::string_view key,
                       std::string_view value) {
  if (value.empty()) {
    w.put('"');
    w.put(key);
    w.put("\":null");
    return;
  }
  put_text(w, key, value);
}

void put_number(text::Writer &w, std::string_view key, std::uint64_t value,
                bool present) {
  w.put('"');
  w.put(key);
  w.put("\":");
  if (present)
    w.put_uint(value);
  else
    w.put("null");
}

} // namespace

std::string_view state_name(State state) {
  switch (state) {
  case State::Off:
    return "off";
  case State::NoTarget:
    return "no_target";
  case State::WaitNetwork:
    return "wait_network";
  case State::WaitClock:
    return "wait_clock";
  case State::WaitStorage:
    return "wait_storage";
  case State::Backoff:
    return "backoff";
  case State::Stopped:
    return "stopped";
  case State::Uploading:
    return "uploading";
  case State::Idle:
    return "idle";
  }
  return "off";
}

std::string_view collection_state_name(CollectionState state) {
  switch (state) {
  case CollectionState::Ok:
    return "ok";
  case CollectionState::NoTarget:
    return "no_target";
  case CollectionState::NoProvider:
    return "no_provider";
  case CollectionState::NoHostUrl:
    return "no_host_url";
  case CollectionState::NoSourceUrl:
    return "no_source_url";
  }
  return "no_target";
}

std::string_view err_name(ErrClass err) {
  switch (err) {
  case ErrClass::None:
    return {};
  case ErrClass::Config:
    return "config";
  case ErrClass::Auth:
    return "auth";
  case ErrClass::Expired:
    return "expired";
  case ErrClass::NotFound:
    return "not_found";
  case ErrClass::Region:
    return "region";
  case ErrClass::Rejected:
    return "rejected";
  case ErrClass::HttpRefused:
    return "http_refused";
  case ErrClass::Skew:
    return "skew";
  case ErrClass::Conflict:
    return "conflict";
  case ErrClass::Throttled:
    return "throttled";
  case ErrClass::Server:
    return "server";
  case ErrClass::Sts:
    return "sts";
  case ErrClass::Dns:
    return "dns";
  case ErrClass::Connect:
    return "connect";
  case ErrClass::Tls:
    return "tls";
  case ErrClass::Timeout:
    return "timeout";
  case ErrClass::Io:
    return "io";
  case ErrClass::Offline:
    return "offline";
  case ErrClass::Clock:
    return "clock";
  }
  return {};
}

std::string_view test_state_name(TestState state) {
  switch (state) {
  case TestState::Idle:
    return "idle";
  case TestState::Running:
    return "running";
  case TestState::Done:
    return "done";
  }
  return "idle";
}

std::string_view test_result_name(TestResult result) {
  switch (result) {
  case TestResult::Untested:
    return "untested";
  case TestResult::Ok:
    return "ok";
  case TestResult::Failed:
    return "failed";
  }
  return "untested";
}

std::string_view create_only_result_name(CreateOnlyResult r) {
  switch (r) {
  case CreateOnlyResult::Untested:
    return "untested";
  case CreateOnlyResult::Honoured:
    return "honoured";
  case CreateOnlyResult::Ignored:
    return "ignored";
  case CreateOnlyResult::Off:
    return "off";
  case CreateOnlyResult::Rejected:
    return "rejected";
  }
  return "untested";
}

std::string_view overwrite_result_name(OverwriteResult r) {
  switch (r) {
  case OverwriteResult::Untested:
    return "untested";
  case OverwriteResult::Ok:
    return "ok";
  case OverwriteResult::Denied:
    return "denied";
  }
  return "untested";
}

void ErrCode::set(std::string_view code) {
  if (code.empty() || code.size() > kMaxErrCode ||
      !std::ranges::all_of(code, code_char)) {
    size = 0;
    return;
  }
  std::ranges::copy(code, text.begin());
  size = static_cast<std::uint8_t>(code.size());
}

std::expected<std::size_t, StatusJsonError>
format_status_json(const Status &s, std::span<char> out) {
  text::Writer w(out.size() > kStatusJsonMax ? out.first(kStatusJsonMax) : out);
  w.put("{\"up\":{");
  put_text(w, "state", state_name(s.state));
  w.put(',');
  put_text(w, "collection", collection_state_name(s.collection));
  w.put(',');
  put_nullable_text(w, "err", err_name(s.err));
  w.put(',');
  put_text(w, "code", s.code.view());
  w.put(',');
  put_number(w, "http", static_cast<std::uint64_t>(s.http), s.http > 0);
  w.put(',');
  put_number(w, "retry_s", std::min<std::uint32_t>(s.retry_s, 3600),
             s.state == State::Backoff);
  w.put(',');
  put_number(w, "queued", s.queued, s.queued != kQueuedUnknown);
  w.put(',');
  if (s.wait_until > 0 && s.err == ErrClass::None && s.queued > 0 &&
      s.queued != kQueuedUnknown &&
      (s.state == State::Uploading || s.state == State::Idle)) {
    put_number(w, "wait_until", static_cast<std::uint64_t>(s.wait_until), true);
    w.put(',');
  }
  put_number(w, "done", s.done, true);
  w.put(',');
  put_number(w, "taken", s.taken, s.taken != kQueuedUnknown);
  w.put(',');
  put_number(w, "refused", s.refused, s.refused != kQueuedUnknown);
  w.put(',');
  put_number(w, "kib", s.kib, true);
  w.put(',');
  put_number(w, "last_ok", static_cast<std::uint64_t>(s.last_ok),
             s.last_ok > 0);
  w.put(',');
  put_number(w, "last_err", static_cast<std::uint64_t>(s.last_err),
             s.last_err > 0);
  w.put(",\"test\":{");
  put_text(w, "state", test_state_name(s.test.state));
  w.put(',');
  put_text(w, "result", test_result_name(s.test.result));
  w.put(',');
  put_text(w, "create_only", create_only_result_name(s.test.create_only));
  w.put(',');
  put_text(w, "overwrite", overwrite_result_name(s.test.overwrite));
  w.put(',');
  put_nullable_text(w, "err", err_name(s.test.err));
  w.put(',');
  put_text(w, "code", s.test.code.view());
  w.put(',');
  put_number(w, "http", static_cast<std::uint64_t>(s.test.http),
             s.test.http > 0);
  w.put(',');
  put_number(w, "at", static_cast<std::uint64_t>(s.test.at), s.test.at > 0);
  w.put("}}}");
  if (!w.ok())
    return std::unexpected(StatusJsonError::Overflow);
  return w.size();
}

Reply classify_reply(TargetKind kind, int status, std::string_view code,
                     bool create_only_sent) {
  using enum ErrClass;
  if (status >= 200 && status < 300)
    return {.verdict = Verdict::Created};
  if (create_only_sent &&
      (status == 412 || (kind == TargetKind::AzureSas && status == 409 &&
                         code == "BlobAlreadyExists")))
    return {.verdict = Verdict::Exists};
  const auto failed = [](ErrClass err) {
    return Reply{.verdict = Verdict::Failed, .err = err};
  };
  if (code == "RequestTimeTooSkewed")
    return failed(Skew);
  if (status == 429 || throttling_code(code))
    return failed(Throttled);
  // The bytes did not arrive as the board hashed them. Never uploaded, and
  // the next try reads the file again.
  if (digest_mismatch(code))
    return failed(Io);
  if (code == "ExpiredToken" || code == "TokenRefreshRequired") {
    // Only the source.coop STS session renews on the device. An s3 key or
    // an Azure SAS waits for the phone.
    if (kind == TargetKind::SourceCoop)
      return {.verdict = Verdict::Refresh};
    return failed(Auth);
  }
  if (status == 401 || status == 403)
    return failed(Auth);
  if (status == 404 || code == "NoSuchBucket" || code == "ContainerNotFound")
    return failed(NotFound);
  if (status == 301 || code == "PermanentRedirect" ||
      code == "AuthorizationHeaderMalformed")
    return failed(Region);
  if (status == 409 && code == "ConditionalRequestConflict")
    return failed(Conflict);
  if (status == 501 || code == "NotImplemented")
    return failed(Rejected);
  if (status == 408)
    return failed(Timeout);
  if (status >= 400 && status < 500)
    return failed(Rejected);
  // 5xx, and a 1xx or 3xx the board never follows, such as a 307 a new
  // bucket answers for a while.
  return failed(Server);
}

ErrClass classify_sts(int status, std::string_view code) {
  if (code == "InvalidIdentityToken")
    return ErrClass::Auth;
  if (status == 429 || throttling_code(code))
    return ErrClass::Throttled;
  if (status >= 400 && status < 500 && status != 408)
    return ErrClass::Auth;
  return ErrClass::Sts;
}

ErrClass transport_err(TransportError error) {
  switch (error) {
  case TransportError::Dns:
    return ErrClass::Dns;
  case TransportError::Tls:
    return ErrClass::Tls;
  case TransportError::Timeout:
    return ErrClass::Timeout;
  case TransportError::Body:
    return ErrClass::Io;
  case TransportError::Connect:
  case TransportError::Io:
  case TransportError::Busy:
    return ErrClass::Connect;
  }
  return ErrClass::Connect;
}

} // namespace opensensor::upload
