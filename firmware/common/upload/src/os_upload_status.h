#pragma once

// Upload status for GET_CONFIG page 11 and the error classes of the Upload
// target contract (ble-sync-protocol.md "Upload status (page 11)", #144).
// Pure, so every state, class and the page JSON are host tests. The upload
// task owns the live Status. The config side reads a copy through
// status_snapshot() (os_upload_task.h) and renders it with
// format_status_json, which never holds a secret, a SAS or a signed URL.

#include "os_upload_http.h"
#include "os_upload_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor::upload {

// Page 11 `state`, in the order the upload task decides them. The first that
// holds wins: off, no_target, stopped, wait_network, wait_clock,
// wait_storage, backoff, then uploading or idle.
enum class State : std::uint8_t {
  Off,
  NoTarget,
  WaitNetwork,
  WaitClock,
  WaitStorage,
  Backoff,
  Stopped,
  Uploading,
  Idle,
};

// Page 11 `collection`.
enum class CollectionState : std::uint8_t {
  Ok,
  NoTarget,
  NoProvider,
  NoHostUrl,
  NoSourceUrl,
};

// Page 11 `err` and `test.err`. None is JSON null.
enum class ErrClass : std::uint8_t {
  None,
  // Stop classes.
  Config,
  Auth,
  Expired,
  NotFound,
  Region,
  Rejected,
  HttpRefused,
  // Backoff classes.
  Skew,
  Conflict,
  Throttled,
  Server,
  Sts,
  Dns,
  Connect,
  Tls,
  Timeout,
  Io,
  // test.err only.
  Offline,
  Clock,
};

enum class TestState : std::uint8_t { Idle, Running, Done };
enum class TestResult : std::uint8_t { Untested, Ok, Failed };
enum class CreateOnlyResult : std::uint8_t {
  Untested,
  Honoured,
  Ignored,
  Off,
  Rejected,
};
enum class OverwriteResult : std::uint8_t { Untested, Ok, Denied };

[[nodiscard]] std::string_view state_name(State state);
[[nodiscard]] std::string_view collection_state_name(CollectionState state);
// Empty for ErrClass::None.
[[nodiscard]] std::string_view err_name(ErrClass err);
[[nodiscard]] std::string_view test_state_name(TestState state);
[[nodiscard]] std::string_view test_result_name(TestResult result);
[[nodiscard]] std::string_view create_only_result_name(CreateOnlyResult r);
[[nodiscard]] std::string_view overwrite_result_name(OverwriteResult r);

// True for the classes that wait for a new commit or up.retry.
[[nodiscard]] constexpr bool stops(ErrClass err) {
  return err >= ErrClass::Config && err <= ErrClass::HttpRefused;
}

// The provider error code page 11 shows, at most 40 bytes of [A-Za-z0-9.].
inline constexpr std::size_t kMaxErrCode = 40;
struct ErrCode {
  std::array<char, kMaxErrCode> text{};
  std::uint8_t size = 0;

  // Keeps `code` when it is 1 to 40 bytes of [A-Za-z0-9.], else clears.
  void set(std::string_view code);
  void clear() { size = 0; }
  [[nodiscard]] std::string_view view() const { return {text.data(), size}; }
};

struct TestStatus {
  TestState state = TestState::Idle;
  TestResult result = TestResult::Untested;
  CreateOnlyResult create_only = CreateOnlyResult::Untested;
  OverwriteResult overwrite = OverwriteResult::Untested;
  ErrClass err = ErrClass::None;
  ErrCode code{};
  // 0 is null.
  int http = 0;
  // Unix seconds, 0 is null.
  std::int64_t at = 0;
};

// queued, taken and refused are null before the first complete walk of the
// boot.
inline constexpr std::uint32_t kQueuedUnknown = UINT32_MAX;

struct Status {
  State state = State::Off;
  CollectionState collection = CollectionState::NoTarget;
  ErrClass err = ErrClass::None;
  ErrCode code{};
  // 0 is null.
  int http = 0;
  // Meaningful only while state is Backoff, at most 3600.
  std::uint32_t retry_s = 0;
  std::uint32_t queued = kQueuedUnknown;
  // Names the store already had (0007), counted like queued. Nobody compared
  // the bytes.
  std::uint32_t taken = kQueuedUnknown;
  // Files the store never accepts for their content (#340), counted like taken.
  std::uint32_t refused = kQueuedUnknown;
  // Unix seconds at which the files go on that the store takes only later, 0
  // when none waits for that.
  std::int64_t wait_until = 0;
  std::uint32_t done = 0;
  std::uint32_t kib = 0;
  // Unix seconds, 0 is null.
  std::int64_t last_ok = 0;
  std::int64_t last_err = 0;
  TestStatus test{};
};

// The GET_CONFIG page cap (ble::kMaxJson). The longest page 11 the uploader can
// reach has 477 bytes. Only `err` classes with an answer of the store have a
// `code`, and only a test that is done has more than its first values.
inline constexpr std::size_t kStatusJsonMax = 480;

enum class [[nodiscard]] StatusJsonError : std::uint8_t { Overflow };

// Writes {"up":{...}} as page 11 shows it, keys in the contract order.
// `wait_until` is there only while files wait, so never with a `queued` of 0 or
// null, the state is uploading or idle and there is no `err`. A page with an
// error has no room for it.
[[nodiscard]] std::expected<std::size_t, StatusJsonError>
format_status_json(const Status &status, std::span<char> out);

// How the upload task reads one PUT reply.
enum class Verdict : std::uint8_t {
  // 2xx.
  Created,
  // 412, or Azure 409 BlobAlreadyExists, on a PUT that sent a create only
  // header. The engine keeps it for its own remembered PUT, recorded like a
  // success, and turns every other one into Taken (0007).
  Exists,
  // The store had the name before, with the same bytes or others. Only the
  // engine says so.
  Taken,
  // file_refused(), the store never accepts this Parquet or File Item. Not an
  // error, the upload goes on with the next file.
  Refused,
  // file_too_early(), the store takes this file only later. Not an error,
  // it and every later file wait and older ones go on.
  Early,
  // source.coop ExpiredToken. New STS credentials, then the same PUT. Not an
  // error.
  Refresh,
  Failed,
};

struct Reply {
  Verdict verdict = Verdict::Failed;
  ErrClass err = ErrClass::None;
};

// The contract's error class table for one PUT reply. `create_only_sent`
// says whether the PUT carried the create only header, so a 412 without one
// is a refusal and never a success.
[[nodiscard]] Reply classify_reply(TargetKind kind, int status,
                                   std::string_view code,
                                   bool create_only_sent);

// A failed source.coop STS exchange that got an answer. InvalidIdentityToken
// and any 4xx but 408 and 429 is auth, throttling is throttled, everything
// else, a 2xx body that did not parse included, is sts.
[[nodiscard]] ErrClass classify_sts(int status, std::string_view code);

// A request that never got a reply.
[[nodiscard]] ErrClass transport_err(TransportError error);

} // namespace opensensor::upload
