#pragma once

// Upload policy for the device uploader (#81). Pure functions with no clock,
// file or network access, so every rule is a host test.
//
// Rules
//   1. Only finalized dated archive files, oldest first, one at a time.
//   2. Nothing runs until UTC is trusted (host or network time). Wi-Fi
//      association alone never counts as a clock.
//   3. Errors back off exponentially.
//   4. A 401 or 403 stops the uploader until the key changes, so a revoked
//      key never loops.
//   5. The `Dev` target can never write outside the dev prefix.
//   6. Three object kinds only (#144). A finalized dated Parquet, its STAC
//      File Item sidecar "<stem>.json", and the caller's own Thing
//      Collection "thing=<id>/collection.json". The sidecar goes only after
//      its Parquet is in the ledger, and the Collection goes last.

#include "utc_clock.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

// The one place the dev prefix lives. Needs owner confirmation (#81).
inline constexpr std::string_view kDevPrefix = "dev/opensensor-space-firmware/";
inline constexpr std::size_t kMaxArchiveName = 384;
inline constexpr std::size_t kMaxObjectKey = 512;

inline constexpr std::string_view kParquetContentType =
    "application/vnd.apache.parquet";
inline constexpr std::string_view kJsonContentType = "application/json";
// The Thing Collection file name under "thing=<id>/" (decision 0001, #145).
inline constexpr std::string_view kCollectionFile = "collection.json";

enum class Target : std::uint8_t { Dev, Prod };

struct Destination {
  Target target = Target::Dev;
  // The source.coop product, the first key segment, like "opensensor-space".
  std::string_view product;
  // The footer thing.board slug, lowercase [a-z0-9-], like "m5stack-cores3"
  // or "waveshare-esp32-s3-sim7670g". tools/test_upload.py checks every
  // board's footer slug builds a dev key.
  std::string_view board;
  // Prod only. Ends in '/', never starts with "dev/". Waits on the owner.
  std::string_view prod_prefix;
  // The caller's own Thing id, the lowercase UUID after "thing=". Only the
  // Collection of this Thing is admitted. Empty admits no Collection.
  std::string_view thing = {};
};

// What an admitted archive name is.
enum class ObjectKind : std::uint8_t { Parquet, Sidecar, Collection };

[[nodiscard]] constexpr std::string_view content_type_of(ObjectKind kind) {
  return kind == ObjectKind::Parquet ? kParquetContentType : kJsonContentType;
}

// Parquet and sidecar are created once and never rewritten, so a retry
// sends If-None-Match * and a 412 means already there. The Collection is
// the one object the board rewrites, so it is a plain put.
[[nodiscard]] constexpr bool create_only(ObjectKind kind) {
  return kind != ObjectKind::Collection;
}

enum class [[nodiscard]] NameError : std::uint8_t {
  // Not a finalized dated Parquet, its sidecar or a Thing Collection.
  NotAdmitted,
  // A well formed Collection name for a Thing other than the caller's.
  OtherThing,
  // The output buffer is too small.
  Overflow,
};

// Admits an SD relative archive name for upload. A Parquet must pass
// finalized_dated. "<stem>.json" passes exactly when "<stem>.parquet" passes
// finalized_dated, so a sidecar follows its Parquet. For every name the
// logger writes this is also the BLE and LAN sidecar rule,
// sync::sidecar_parquet_name, which further wants a 32 hex boot id and a NUL
// terminated name. "thing=<own_thing>/collection.json" passes only for the
// caller's own Thing. Everything else, including traversal, absolute paths,
// double slashes and any upper case, is refused. Parquet and sidecar names
// of any Thing pass here.
[[nodiscard]] std::expected<ObjectKind, NameError>
admit_object(std::string_view name, std::string_view own_thing);

// Writes "<stem>.parquet" for an admitted sidecar "<stem>.json" into `out`,
// not NUL terminated, and returns its length. Any other name is refused.
[[nodiscard]] std::expected<std::size_t, NameError>
sidecar_parquet(std::string_view sidecar, std::span<char> out);

enum class KeyError : std::uint8_t {
  BadProduct,
  BadBoard,
  BadPrefix,
  BadName,
  Overflow,
  OutsideTarget,
};

// "<product>/dev/opensensor-space-firmware/<board>/<name>" for Dev and
// "<product>/<prod_prefix><name>" for Prod. `name` is the SD relative
// archive name, used verbatim (decision 16), and must pass admit_object
// with `dest.thing`. Not NUL terminated.
[[nodiscard]] std::expected<std::size_t, KeyError>
object_key(const Destination &dest, std::string_view name, std::span<char> out);

// Second guard, run on the final key right before signing.
[[nodiscard]] bool key_within_target(const Destination &dest,
                                     std::string_view key);

// The same character rules as sync::safe_parquet_name, for a string_view.
[[nodiscard]] bool safe_archive_name(std::string_view name);

// Date and minute of a finalized dated archive file.
struct FileTime {
  std::uint16_t year;
  std::uint8_t month;
  std::uint8_t day;
  std::uint8_t hour;
  std::uint8_t minute;

  [[nodiscard]] constexpr std::uint32_t order() const {
    return (static_cast<std::uint32_t>(year) << 20) |
           (static_cast<std::uint32_t>(month) << 16) |
           (static_cast<std::uint32_t>(day) << 11) |
           (static_cast<std::uint32_t>(hour) << 6) | minute;
  }
};

// Parses "thing=<id>/year=YYYY/month=MM/day=DD/data_HHMM_<boot>_<a>-<b>-<c>
// .parquet". Partials, unsynced, quarantine, bench and any other name give
// nullopt, so they are never uploaded.
[[nodiscard]] std::optional<FileTime> finalized_dated(std::string_view name);

class LedgerView {
public:
  [[nodiscard]] virtual bool contains(std::string_view name) const = 0;

protected:
  ~LedgerView() = default;
};

// Picks the oldest eligible file from an archive listing, one offer at a
// time, in O(1) memory. The ledger is asked only about a better candidate.
// Files in the same minute tie break by name, so counter 10 sorts before 9.
// Order inside one minute does not matter for oldest first.
class NextFile {
public:
  explicit NextFile(const LedgerView &ledger) : ledger_(ledger) {}

  void offer(std::string_view candidate, std::uint64_t file_bytes);

  [[nodiscard]] bool found() const { return size_ > 0; }
  [[nodiscard]] std::string_view name() const { return {name_.data(), size_}; }
  [[nodiscard]] std::uint64_t bytes() const { return bytes_; }

private:
  const LedgerView &ledger_;
  std::array<char, kMaxArchiveName> name_{};
  std::size_t size_ = 0;
  std::uint64_t bytes_ = 0;
  std::uint32_t order_ = 0;
};

// One file of an archive listing, for plan_next.
struct Candidate {
  std::string_view name;
  std::uint64_t bytes = 0;
};

struct PlanInputs {
  // The caller's own Thing id, as Destination::thing.
  std::string_view own_thing;
  // Set by the caller when a file was put in this batch or the Collection
  // changed on SD, cleared after the Collection put. The Collection is
  // rewritten, so the ledger never records it.
  bool collection_due = false;
};

struct NextObject {
  // Points into the candidate list.
  std::string_view name;
  std::uint64_t bytes = 0;
  ObjectKind kind = ObjectKind::Parquet;
  bool if_none_match = true;
  std::string_view content_type;
};

// The next object to put from one archive listing, or nullopt when nothing
// is pending. Oldest first by the Parquet file time, ties by Parquet name.
// A Parquet is pending until the ledger records it. Its sidecar is pending
// only once the ledger records the Parquet and not yet the sidecar, so a
// sidecar never goes before its Parquet, a torn ledger tail included. The
// Collection is returned only when `collection_due` is set and no Parquet or
// sidecar in the list is pending. Names admit_object refuses and empty files
// are skipped. The order of `candidates` does not matter. It does not yet
// filter Parquet and sidecars to `own_thing`, the wiring step in #144 must,
// because a key scoped to one Thing would 403 on a card from another.
[[nodiscard]] std::optional<NextObject>
plan_next(const LedgerView &ledger, std::span<const Candidate> candidates,
          const PlanInputs &in);

// Mirrors utc::Source value for value, pinned below.
enum class ClockSource : std::uint8_t { None, Host, Rtc, Network };
static_assert(static_cast<int>(ClockSource::None) == utc::None &&
              static_cast<int>(ClockSource::Host) == utc::Host &&
              static_cast<int>(ClockSource::Rtc) == utc::Rtc &&
              static_cast<int>(ClockSource::Network) == utc::Network);

// Host and network time only. The RTC can drift or hold a stale battery
// backed value, so it does not count yet (#81 owner note).
[[nodiscard]] constexpr bool utc_trusted(ClockSource source) {
  return source == ClockSource::Host || source == ClockSource::Network;
}

inline constexpr std::uint32_t kBackoffFirstMs = 30000;
inline constexpr std::uint32_t kBackoffMaxMs = 3600000;

// RAM only. A reboot clears a stop, so a revoked key gets one STS attempt
// per boot before it stops again.
struct PolicyState {
  std::uint32_t failures = 0;
  std::uint64_t retry_at_ms = 0;
  bool stopped = false;
  std::uint32_t stopped_key_generation = 0;
};

struct Inputs {
  bool enabled = false;
  ClockSource clock = ClockSource::None;
  bool network_up = false;
  std::uint64_t mono_ms = 0;
  // Bumped whenever a new API key is provisioned.
  std::uint32_t key_generation = 0;
};

enum class Gate : std::uint8_t {
  Disabled,
  Stopped,
  ClockUntrusted,
  Offline,
  BackingOff,
  Run,
};

[[nodiscard]] Gate decide(const PolicyState &state, const Inputs &in);

enum class Outcome : std::uint8_t {
  Uploaded,
  AlreadyUploaded,
  NothingPending,
  Transient,
  AuthRejected,
  RequestRejected,
  OutsideTarget,
};

[[nodiscard]] std::uint32_t backoff_ms(std::uint32_t failures);

// Folds one step's outcome into the state.
void apply(PolicyState &state, Outcome outcome, const Inputs &in);

enum class PutClass : std::uint8_t {
  Created,
  Exists,
  // 403 ExpiredToken, refresh the credentials and retry later.
  Expired,
  Auth,
  Transient,
  Rejected,
};

// `status` 0 means the transport failed before a response.
[[nodiscard]] PutClass classify_put(int status, std::string_view error_code);
// A failed STS exchange. Any 4xx but 408 and 429, including
// InvalidIdentityToken, stops the uploader. Everything else, including a 2xx
// body that did not parse, is transient.
[[nodiscard]] Outcome classify_sts_failure(int status);

} // namespace opensensor::upload
