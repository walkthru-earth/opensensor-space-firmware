#pragma once

// Upload policy for the device uploader (#81). Pure functions with no clock,
// file or network access, so every rule is a host test.
//
// Rules
//   1. Only finalized dated archive files, oldest first, the files of a slot
//      in number order, one at a time, and never while the slot is the one in
//      use (decision record 0007).
//   2. Nothing runs until UTC is trusted (host or network time). Wi-Fi
//      association alone never counts as a clock.
//   3. Errors back off exponentially.
//   4. A 401 or 403 stops the uploader until the key changes, so a revoked
//      key never loops.
//   5. The `Dev` tree can never write outside the dev prefix.
//   6. Five object kinds only (#144). A finalized dated Parquet, its STAC
//      File Item sidecar "<stem>.json", and the caller's own Thing
//      Collection "thing=<id>/collection.json" with its README.md and
//      AGENTS.md. The sidecar goes only after the ledger says its Parquet is
//      in the store with our bytes, and the Collection goes last.
//   7. Only the caller's own Thing uploads. A card moved in from another
//      Thing keeps its files on the card and the phone archive.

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

// The contract limits of the key prefix parts (ble-sync-protocol.md, Upload
// target). up.prefix, the source.coop up.sc.product, a footer board slug
// and a Prod prefix with its final '/'.
inline constexpr std::size_t kMaxTargetPrefix = 128;
inline constexpr std::size_t kMaxProduct = 64;
inline constexpr std::size_t kMaxBoard = 32;
inline constexpr std::size_t kMaxProdPrefix = 128;
// The key root below the bucket, "<product>/<prefix>" on source.coop and the
// prefix on every other kind (key_root in os_upload_target.h).
inline constexpr std::size_t kMaxKeyRoot = kMaxProduct + 1 + kMaxTargetPrefix;
// The tree folder after the root, "dev/opensensor-space-firmware/<board>" or
// the Prod prefix without its final '/'.
inline constexpr std::size_t kMaxTreeFolder =
    kDevPrefix.size() + kMaxBoard > kMaxProdPrefix - 1
        ? kDevPrefix.size() + kMaxBoard
        : kMaxProdPrefix - 1;
// "<root>/<tree folder>/<name>", sized for the longest of each part, so no
// key the contract allows can overflow.
inline constexpr std::size_t kMaxObjectKey =
    kMaxKeyRoot + 1 + kMaxTreeFolder + 1 + kMaxArchiveName;
static_assert(kMaxObjectKey == 706);

inline constexpr std::string_view kParquetContentType =
    "application/vnd.apache.parquet";
inline constexpr std::string_view kJsonContentType = "application/json";
// The File Item, a GeoJSON Feature (decision 0006 Object layout).
inline constexpr std::string_view kItemContentType = "application/geo+json";
inline constexpr std::string_view kMarkdownContentType =
    "text/markdown; charset=utf-8";
// The Thing Collection file name under "thing=<id>/" (decision 0001, #145),
// and the two Markdown files the device renders from it and uploads with it.
inline constexpr std::string_view kCollectionFile = "collection.json";
inline constexpr std::string_view kReadmeFile = "README.md";
inline constexpr std::string_view kAgentsFile = "AGENTS.md";

// Which key tree an upload writes to. Every key sits below the target
// prefix (Target::prefix in os_upload_target.h), the root below. `Root` is
// the owner prefix layout of decision 0006, "<key root>/<name>", which the
// upload task uses. `Dev` and `Prod` are the earlier bench and production
// folders below the root, kept for the bench helpers.
enum class Tree : std::uint8_t { Dev, Prod, Root };

struct Destination {
  Tree tree = Tree::Dev;
  // The footer thing.board slug, lowercase [a-z0-9-], like "m5stack-cores3"
  // or "waveshare-esp32-s3-sim7670g". tools/test_upload.py checks every
  // board's footer slug builds a dev key.
  std::string_view board{};
  // Prod only. Ends in '/', never starts with "dev/". Waits on the owner.
  std::string_view prod_prefix{};
  // The caller's own Thing id, the lowercase UUID after "thing=". Only the
  // Collection of this Thing is admitted. Empty admits no Collection.
  std::string_view thing = {};
};

// What an object is. The Collection README.md and AGENTS.md (decision 10 of
// the upload round) are "thing=<id>/README.md" and "thing=<id>/AGENTS.md",
// rendered by the storage worker and never stored on the card.
enum class ObjectKind : std::uint8_t {
  Parquet,
  Sidecar,
  Collection,
  Readme,
  Agents,
  // The test target probes (ble-sync-protocol.md "Test target"), keyed by
  // probe_key and never admitted as archive names.
  CreateProbe,
  OverwriteProbe,
};

[[nodiscard]] constexpr std::string_view content_type_of(ObjectKind kind) {
  switch (kind) {
  case ObjectKind::Parquet:
    return kParquetContentType;
  case ObjectKind::Sidecar:
    return kItemContentType;
  case ObjectKind::Collection:
  case ObjectKind::CreateProbe:
  case ObjectKind::OverwriteProbe:
    return kJsonContentType;
  case ObjectKind::Readme:
  case ObjectKind::Agents:
    return kMarkdownContentType;
  }
  return kParquetContentType;
}

// Parquet and sidecar are created once and never rewritten, so a retry
// sends the target's create only header and a 412 means already there. The
// create probe is sent exactly like them. The Collection, its README.md, its
// AGENTS.md and the overwrite probe are plain puts that overwrite.
[[nodiscard]] constexpr bool create_only(ObjectKind kind) {
  return kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar ||
         kind == ObjectKind::CreateProbe;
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
// finalized_dated, so a sidecar follows its Parquet. This is also the BLE and
// LAN sidecar rule, sync::sidecar_parquet_name.
// "thing=<own_thing>/collection.json" passes only for the
// caller's own Thing, and so do "thing=<own_thing>/README.md" and
// "thing=<own_thing>/AGENTS.md". Everything else, including traversal,
// absolute paths, double slashes and any upper case, is refused. Parquet and
// sidecar names of any Thing pass here, plan_next keeps only the own Thing.
[[nodiscard]] std::expected<ObjectKind, NameError>
admit_object(std::string_view name, std::string_view own_thing);

// Writes "<stem>.parquet" for an admitted sidecar "<stem>.json" into `out`,
// not NUL terminated, and returns its length. Any other name is refused.
[[nodiscard]] std::expected<std::size_t, NameError>
sidecar_parquet(std::string_view sidecar, std::span<char> out);

enum class KeyError : std::uint8_t {
  // The root is not a valid key root, see key_root_ok.
  BadRoot,
  BadBoard,
  BadPrefix,
  BadName,
  Overflow,
  OutsideTarget,
};

// The folder every key of `dest` sits in, without a final slash.
// "<root>/dev/opensensor-space-firmware/<board>" for Dev and
// "<root>/<prod_prefix>" without its final slash for Prod. object_key and
// the Collection partition:glob (glob_location) both build on it.
[[nodiscard]] std::expected<std::size_t, KeyError>
tree_root(const Destination &dest, std::string_view root, std::span<char> out);

// "<root>/dev/opensensor-space-firmware/<board>/<name>" for Dev and
// "<root>/<prod_prefix><name>" for Prod, without "<root>/" when the root is
// empty. `root` is the key root (key_root in os_upload_target.h), so on
// source.coop it starts with the product. `name` is the SD relative archive
// name, used verbatim (decision 16), and must pass admit_object with
// `dest.thing`. Not NUL terminated.
[[nodiscard]] std::expected<std::size_t, KeyError>
object_key(const Destination &dest, std::string_view root,
           std::string_view name, std::span<char> out);

// Second guard, run on the final key right before signing.
[[nodiscard]] bool key_within_target(const Destination &dest,
                                     std::string_view root,
                                     std::string_view key);

// The same character rules as sync::safe_parquet_name, for a string_view.
[[nodiscard]] bool safe_archive_name(std::string_view name);

// The day and slot of a finalized dated archive file. Files of one slot tie,
// and their names then sort in number order, because '.' comes before '_'.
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

// Parses "thing=<id>/year=YYYY/month=MM/day=DD/data_HHMM.parquet" or
// "data_HHMM_NN.parquet" (data_file_name.h). Partials, quarantine, bench and
// any other name give nullopt, so they are never uploaded.
[[nodiscard]] std::optional<FileTime> finalized_dated(std::string_view name);

// True when `file` is of the slot `utc_s` falls in. A slot the clock has not
// reached yet, from a clock that was ahead, is not in use.
[[nodiscard]] bool slot_in_use(const FileTime &file, std::int64_t utc_s);

// A store that takes files only later names one file and a time. This is the
// FileTime::order() of that file, and it and every later one wait. kNoWait
// waits for none, no order() is that high.
inline constexpr std::uint32_t kNoWait = UINT32_MAX;

// True while `file` is not offered, for its slot or for the store.
[[nodiscard]] bool file_waits(const FileTime &file, std::int64_t utc_s,
                              std::uint32_t wait_from);

// The FileTime::order() of a Parquet or its File Item, nullopt for any other
// name.
[[nodiscard]] std::optional<std::uint32_t> file_order(std::string_view name);

class LedgerView {
public:
  // The object needs no PUT and no read any more, whatever the store answered.
  // False for a `taken` Item whose line has no extent, as images before the
  // `unsent` lines wrote it. That Item is still to be read.
  [[nodiscard]] virtual bool contains(std::string_view name) const = 0;
  // The store had this name before (0007). Nobody compared the bytes.
  [[nodiscard]] virtual bool taken(std::string_view name) const = 0;
  // The store never accepts this file for its content (#340).
  [[nodiscard]] virtual bool refused(std::string_view name) const = 0;

protected:
  ~LedgerView() = default;
};

// Picks the oldest eligible file from an archive listing, one offer at a
// time, in O(1) memory. The ledger is asked only about a better candidate.
// Files of one slot tie break by name, which is number order.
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
  // The clock. Files of the slot it is in wait.
  std::int64_t utc_s = 0;
  // Files from this order() on wait for the store.
  std::uint32_t wait_from = kNoWait;
};

struct NextObject {
  // Points into the candidate list.
  std::string_view name;
  std::uint64_t bytes = 0;
  ObjectKind kind = ObjectKind::Parquet;
  bool if_none_match = true;
  std::string_view content_type;
  // A File Item to read for its extent and never to put, because the store had
  // its Parquet or the Item itself already, or refused its Parquet.
  bool read_only = false;
  // A `read_only` Item whose Parquet the store refused. The store does not have
  // that file, so the summary leaves the extent out.
  bool refused = false;
};

// The next object to put from one archive listing, or nullopt when nothing
// is pending. Oldest first by the Parquet file time, ties by Parquet name.
// A Parquet is pending until the ledger records it. Its sidecar is pending
// only once the ledger records the Parquet and not yet the sidecar, so a
// sidecar never goes before its Parquet, a torn ledger tail included. The
// sidecar of a `taken` Parquet may describe other bytes than the store has, so
// it is `read_only`. It is never put, and its extent keeps the summary whole.
// The sidecar of a refused Parquet is `read_only` and `refused`.
// Files of the slot in use and from `wait_from` on are skipped, they are not
// pending yet, but a `read_only` one goes nowhere and does not wait. The
// Collection is returned only when `collection_due` is set and no Parquet or
// sidecar in the list is pending. Names admit_object refuses, empty files,
// README.md and AGENTS.md (they go with the Collection) and every file of
// a Thing other than `own_thing` are skipped, because a key scoped to one
// Thing would 403 on a card from another. No valid `own_thing` admits
// nothing. The order of `candidates` does not matter.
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

// An S3 PUT reply. `status` 0 means the transport failed before a response.
// Throttling codes (SlowDown, Throttling and the like) and
// RequestTimeTooSkewed are transient whatever the status, so a clock step or
// a busy store backs off instead of stopping. os_upload_request.h has the
// per target kind form, classify_response.
[[nodiscard]] PutClass classify_put(int status, std::string_view error_code);
// The store read other bytes than the board hashed, so the transfer or the
// second read of the file was damaged and the same PUT may pass next time.
// BadDigest for Content-MD5, Azure Md5Mismatch, XAmzContentSHA256Mismatch for
// the signed hash. A malformed value (InvalidDigest, Azure InvalidMd5) is
// not one, it would fail again.
[[nodiscard]] bool digest_mismatch(std::string_view error_code);
// The one answer that means a store never accepts this file for its content
// (#340), exactly HTTP 400 with this code for a Parquet or a File Item. The
// upload steps over that file. For every other object, status or code it is an
// error like any other, so a refused key or a wrong setting is never hidden.
inline constexpr std::string_view kObjectNotAccepted = "ObjectNotAccepted";
[[nodiscard]] constexpr bool file_refused(ObjectKind kind, int status,
                                          std::string_view error_code) {
  return (kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar) &&
         status == 400 && error_code == kObjectNotAccepted;
}
// The answer of a store that takes this file, but only later
// (ble-sync-protocol.md "Files that come too early"). Exactly HTTP 429 with
// this code for a Parquet or a File Item, and one <NotBefore>
// of exactly YYYY-MM-DDTHH:MM:SSZ that is after `utc_s` and at most
// kEarlyMaxSeconds away. Returns that time as Unix seconds. nullopt is a reply
// like any other, so a 429 without a good time backs off as before.
inline constexpr std::string_view kObjectTooEarly = "ObjectTooEarly";
inline constexpr std::int64_t kEarlyMaxSeconds = 3 * 86400;
[[nodiscard]] std::optional<std::int64_t>
file_too_early(ObjectKind kind, int status, std::string_view code,
               std::string_view reply, std::int64_t utc_s);
// How long to wait for `not_before`, with up to 30 minutes more, so not every
// board comes at the same moment. `random` is any 32 random bits.
inline constexpr std::uint32_t kEarlySpreadMs = 30 * 60 * 1000;
[[nodiscard]] constexpr std::uint64_t early_wait_ms(std::int64_t not_before,
                                                    std::int64_t utc_s,
                                                    std::uint32_t random) {
  return static_cast<std::uint64_t>(not_before - utc_s) * 1000 +
         random % (kEarlySpreadMs + 1);
}
// True for the error codes that mean slow down and try again later.
[[nodiscard]] bool throttling_code(std::string_view error_code);
// A failed STS exchange. InvalidIdentityToken (a bad or revoked key) stops
// the uploader, as does any other 4xx but 408 and 429. Throttling codes, 408,
// 429, 5xx and everything else, including a 2xx body that did not parse, are
// transient.
[[nodiscard]] Outcome classify_sts_failure(int status,
                                           std::string_view error_code);

} // namespace opensensor::upload
