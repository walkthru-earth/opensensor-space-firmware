#pragma once

// The upload engine (#144). Runs on the upload task, one step at a time, and
// ties the policy, the target, the STS exchange, the request builder, the
// ledger and the page 11 status together behind three small interfaces, so
// the whole flow runs on the host against fakes for every target kind.
//
//   TargetSource  the committed target the config side stores (up. keys,
//                 NVS osup). The engine copies it into its own StoredTarget
//                 when the commit generation changes and wipes the old copy.
//   StoragePort   the storage worker, the only task that touches files. The
//                 engine asks it for the next object, reads it in chunks,
//                 records it in the ledger and has it render the Thing
//                 Collection, README.md and AGENTS.md. On the device every
//                 call is a job on the worker queue that the upload task
//                 waits for with a timeout (os_upload_task.h).
//   Transport     one HTTPS request at a time, owned by the upload task.
//
// The engine never opens a file, never deletes, renames or rewrites one, and
// keeps every secret out of the status and the step result.

#include "os_upload_extent.h"
#include "os_upload_http.h"
#include "os_upload_ledger.h"
#include "os_upload_policy.h"
#include "os_upload_request.h"
#include "os_upload_sent.h"
#include "os_upload_sigv4.h"
#include "os_upload_status.h"
#include "os_upload_sts.h"
#include "os_upload_target.h"
#include "os_upload_text.h"

#include <os_md5.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

// Credentials closer than this to expiry are refreshed first.
inline constexpr std::int64_t kRefreshMarginSeconds = 300;
inline constexpr std::size_t kResponseMax = 4096;
// One storage read job, the handoff buffer of decision 0006.
inline constexpr std::size_t kChunkBytes = 4096;
// Probe bodies (ble-sync-protocol.md "Test target").
inline constexpr std::size_t kProbeBodyMax = 256;
inline constexpr std::size_t kMaxFirmwareId = 96;

// ---- Storage side ---------------------------------------------------------

enum class [[nodiscard]] StorageError : std::uint8_t {
  // No usable card, so no ledger. The engine waits in wait_storage.
  NotReady,
  // A read, a listing or the ledger append failed.
  Io,
  // The planned file is no longer where the plan found it, such as a flash
  // file the worker has just copied to the card. The engine plans again.
  Gone,
};

// Where a planned file lives. The card is the origin, the internal flash
// volume holds files while no card was usable (decision 0004).
enum class Source : std::uint8_t { Card, Flash };

struct PlannedObject {
  std::array<char, kMaxArchiveName> name{};
  std::size_t size = 0;
  std::uint64_t bytes = 0;
  ObjectKind kind = ObjectKind::Parquet;
  Source source = Source::Card;
  // A File Item to read for its extent, never to put.
  bool read_only = false;
  // A `read_only` Item of a Parquet the store refused, recorded without its
  // extent.
  bool refused = false;

  [[nodiscard]] std::string_view view() const { return {name.data(), size}; }
  // False when `object` does not fit.
  [[nodiscard]] bool set(std::string_view object);
};

struct PlanReply {
  // Empty when nothing of the own Thing is pending.
  std::optional<PlannedObject> next{};
  // Parquet files and File Items still pending in the last complete walk,
  // kQueuedUnknown before the first one.
  std::uint32_t queued = kQueuedUnknown;
  // Names the ledger holds as `taken`, unknown before the first walk (0007).
  std::uint32_t taken = kQueuedUnknown;
  // Names the ledger holds as `refused`, the same way (#340).
  std::uint32_t refused = kQueuedUnknown;
  // The walk has more days to look at. With no `next` the engine asks again
  // on the next step instead of going idle.
  bool more = false;
};

// What the Thing Collection takes from the target (ble-sync-protocol.md
// "Providers and mirrors" and "Endpoint, style and platform"). Views into
// engine memory, valid only during the render call.
struct CollectionContext {
  const ResolvedTarget *target = nullptr;
  Destination destination{};
  // up.host_name and up.host_url, empty when the owner hosts the bucket.
  std::string_view host_name{};
  std::string_view host_url{};
  // up.source_url, the via link of a mirror.
  std::string_view source_url{};
  // up.s3.region as stored, for storage_fields().
  std::string_view region{};
  // The destination's ledger_id. The extent summary belongs to it.
  std::uint32_t ledger = 0;
};

enum class [[nodiscard]] RenderError : std::uint8_t {
  // No uploaded File Item has an extent yet, so there is no Collection.
  NoFile,
  // The builder refused its inputs. The worker logs why.
  Refused,
  NotReady,
  // PSRAM or the stored extent could not be had this time. The batch stays
  // due and the engine backs off, then renders again.
  Unavailable,
};

class StoragePort {
public:
  // The next own Thing object, oldest first, from the card and the flash
  // fallback root. Parquet before its sidecar, never the Collection. The
  // sidecar of a name the store had before or refused is `read_only`.
  // `ledger` is the destination's ledger_id, whose ledger files say what is
  // already up. Files of the slot `utc_s` falls in wait, and so does every file
  // from the order() `wait_from` on. `offer_refused` starts one more offer of
  // the refused files and `first` is the remembered PUT, which goes before
  // every other, see Planner::plan().
  [[nodiscard]] virtual std::expected<PlanReply, StorageError>
  plan(std::string_view own_thing, std::uint32_t ledger, std::int64_t utc_s,
       bool offer_refused, std::uint32_t wait_from, std::string_view first) = 0;
  // Up to `out.size()` bytes of a planned file from `offset`.
  [[nodiscard]] virtual std::expected<std::size_t, StorageError>
  read(const PlannedObject &object, std::uint64_t offset,
       std::span<std::uint8_t> out) = 0;
  // Folds a sidecar extent into the NVS extent summary, then appends and
  // syncs one ledger line. A failed fold leaves the line unwritten, so the
  // file is planned again and its extent is never lost. A file that is refused
  // once more keeps the line it has.
  [[nodiscard]] virtual std::expected<void, StorageError>
  record(const LedgerEntry &entry, std::uint32_t ledger) = 0;
  // Renders the Thing Collection, its README.md or its AGENTS.md. The bytes
  // stay valid until the next call on the port.
  [[nodiscard]] virtual std::expected<std::span<const char>, RenderError>
  render(ObjectKind kind, const CollectionContext &context) = 0;
  // Reads NVS `osup/put` of this Thing into `out`. False when there is none, or
  // a damaged one, which can only make a 412 of our own read as `taken`.
  [[nodiscard]] virtual std::expected<bool, StorageError>
  load_put(std::string_view own_thing, SentPut &out) = 0;
  // Writes `put` to NVS `osup/put`, or erases it when null.
  [[nodiscard]] virtual std::expected<void, StorageError>
  save_put(const SentPut *put) = 0;

protected:
  ~StoragePort() = default;
};

// ---- Target side ----------------------------------------------------------

// A bounded text field of the stored target.
template <std::size_t N> struct TargetText {
  std::array<char, N + 1> data{};
  std::uint16_t size = 0;

  // False, and the field cleared, when `value` is longer than N.
  [[nodiscard]] bool set(std::string_view value) {
    wipe();
    if (value.size() > N)
      return false;
    std::ranges::copy(value, data.begin());
    size = static_cast<std::uint16_t>(value.size());
    return true;
  }
  [[nodiscard]] std::string_view view() const { return {data.data(), size}; }
  // Through a volatile store, so the wipe is never optimised out.
  void wipe() {
    text::secure_zero(data);
    size = 0;
  }
};

// The engine's own copy of the committed target. The config side fills it
// in TargetSource::load from the stored up. keys. Secrets are wiped when the
// generation changes, on forget and when the engine is destroyed.
struct StoredTarget {
  TargetKind kind = TargetKind::S3;
  S3Flavor flavor = S3Flavor::Generic;
  AddressStyle style = AddressStyle::Path;
  CreateOnlyMode create_only = CreateOnlyMode::Auto;
  bool http_lan = false;
  TargetText<kMaxEndpoint> endpoint;
  TargetText<kMaxPublicEndpoint> public_endpoint;
  TargetText<kMaxRegion> region;
  // up.s3.bucket, up.sc.account or up.az.container.
  TargetText<kMaxBucket> bucket;
  // up.sc.product.
  TargetText<kMaxProduct> product;
  // up.az.account.
  TargetText<kMaxAzureAccount> account;
  TargetText<kMaxTargetPrefix> prefix;
  TargetText<96> source_url;
  TargetText<64> host_name;
  TargetText<96> host_url;
  // Secrets.
  TargetText<kAccessKeyIdMax> key_id;
  TargetText<kSecretKeyMax> secret;
  // up.sc.service_account, "<owner>--<name>".
  TargetText<82> service_account;
  // up.sc.key, a `<sck key>`.
  TargetText<40> sc_key;
  TargetText<kMaxSas> sas;
  // up.ca, the decoded PEM. Empty trusts the certificate bundle.
  TargetText<4096> ca_pem;

  [[nodiscard]] Target target() const;
  void wipe();
};

enum class [[nodiscard]] LoadError : std::uint8_t {
  // No complete committed target (page 11 no_target).
  NoTarget,
  // The stored record is damaged or incomplete (err config, stop).
  Damaged,
};

class TargetSource {
public:
  // The up.gen commit counter. Changes with every commit and forget.
  [[nodiscard]] virtual std::uint32_t generation() const = 0;
  // Moves each time the config side checks the stored target again, also
  // when gen stays, such as the same commit sent after a slot failed one
  // read. The engine loads again when either counter moves (#284 review).
  [[nodiscard]] virtual std::uint32_t reloads() const = 0;
  // up.on.
  [[nodiscard]] virtual bool on() const = 0;
  // Copies the committed target into `out`.
  [[nodiscard]] virtual std::expected<void, LoadError>
  load(StoredTarget &out) = 0;

protected:
  ~TargetSource() = default;
};

// ---- Engine ---------------------------------------------------------------

struct EngineConfig {
  // The own Thing UUID. Only its files upload.
  std::string_view thing{};
  // The footer board slug, the Dev tree folder and the STS session name.
  std::string_view board{};
  // Root on the device, the owner prefix layout of decision 0006.
  Tree tree = Tree::Root;
  // 32 lowercase hex, the boot id of the probe names.
  std::string_view boot_id{};
  // The firmware identity in the probe body, at most kMaxFirmwareId bytes of
  // [A-Za-z0-9._+-], anything else is left out.
  std::string_view firmware{};
};

// What the upload task observes before each step.
struct Environment {
  // A Wi-Fi station IP.
  bool network_up = false;
  ClockSource clock = ClockSource::None;
  std::int64_t utc_s = 0;
  std::uint64_t mono_ms = 0;
  // 32 random bits, new for each step.
  std::uint32_t random = 0;
  // The card is mounted and the ledger can be appended.
  bool storage_ready = false;
  // owner.provider and owner.url, for page 11 `collection`.
  std::string_view owner_provider{};
  std::string_view owner_url{};
};

// What one step did, for the UPLOAD log line. Holds no secret.
struct StepResult {
  State state = State::Off;
  // Set when the step sent a request for an object.
  bool attempted = false;
  ObjectKind kind = ObjectKind::Parquet;
  std::uint64_t bytes = 0;
  // Created, Exists, Taken, Refused, Early or Failed for the object above.
  Verdict verdict = Verdict::Failed;
  // Of an Early object, how long it waits.
  std::uint32_t wait_s = 0;
  ErrClass err = ErrClass::None;
  int http = 0;
  // The step ran the test probe.
  bool tested = false;
};

class Engine {
public:
  Engine(const EngineConfig &config, TargetSource &source, Sha256 &hash,
         Transport &transport, StoragePort &storage)
      : config_(config), source_(source), hash_(hash), transport_(transport),
        storage_(storage) {}
  ~Engine();
  Engine(const Engine &) = delete;
  Engine &operator=(const Engine &) = delete;

  // At most one object per call, or the whole test probe.
  StepResult step(const Environment &env);

  // up.retry, a person asks. Clears a stop, the backoff and the wait for a
  // store that takes files later, so the next step runs now, and offers the
  // refused files once more (#340).
  void request_retry() { retry_pending_ = true; }
  // up.test. False while a test is pending or running. Page 11 reads
  // test.state running from the call on.
  [[nodiscard]] bool request_test();
  // The upload task ended, the engine stays for the next one (#297). Wipes
  // the stored target, the STS session and every request buffer, so no
  // buffer of ours holds a secret while upload is off. Copies that
  // esp_http_client freed are not wiped, see decision 0006. The counters since
  // boot, the probe number, a stop or backoff and a wait for the store stay,
  // the next step loads the target again and drops them only for a new commit.
  void park();

  [[nodiscard]] const Status &status() const { return status_; }
  [[nodiscard]] bool has_credentials() const { return creds_.present(); }

private:
  struct PutResult {
    Verdict verdict = Verdict::Failed;
    ErrClass err = ErrClass::None;
    std::uint32_t crc = 0;
    // Failed, but the whole body went out and the store may hold it.
    bool maybe_stored = false;
    // The store itself answered this PUT. False when the key was refused
    // before it, or when no reply came.
    bool answered = false;
    // Of an Early object, the time the store named.
    std::int64_t not_before = 0;
    std::string_view etag{};
    std::optional<ItemExtent> extent{};
  };

  void reload();
  void wipe_secrets();
  [[nodiscard]] CollectionState collection_state(const Environment &env) const;
  [[nodiscard]] State gate(const Environment &env);
  // Puts the next planned file. nullopt when no file is left to put, then
  // step() calls run_collection(), after the frame of run() is gone (#145).
  std::optional<StepResult> run(const Environment &env);
  // Reads the extent of a `read_only` Item from the card and records it. Of a
  // `refused` one only the line.
  [[nodiscard]] std::expected<void, StorageError>
  record_unsent(const PlannedObject &object);
  StepResult run_collection(const Environment &env);
  void run_test(const Environment &env);
  [[nodiscard]] std::optional<ErrClass> resolve(std::int64_t utc_s);
  [[nodiscard]] std::optional<ErrClass> signing_keys(std::int64_t utc_s,
                                                     SigningKeys &keys);
  [[nodiscard]] std::optional<ErrClass> refresh(std::int64_t utc_s);
  PutResult put(ObjectKind kind, std::string_view key, BodySource &body,
                std::uint64_t bytes, std::int64_t utc_s);
  PutResult put_once(ObjectKind kind, std::string_view key, BodySource &body,
                     std::uint64_t bytes, std::int64_t utc_s);
  // The remembered PUT (0007). remember() replaces it, and with `save` it also
  // goes to NVS. forget_put() drops both.
  [[nodiscard]] std::expected<void, StorageError> restore_put();
  void remember(const PlannedObject &object, std::uint32_t crc, bool save);
  void forget_put();
  void end_file_wait();
  void clear_backoff();
  void succeed(std::uint64_t bytes, std::int64_t utc_s);
  // The backoff goes to `policy`, a stop always to policy_.
  void fail(PolicyState &policy, ErrClass err, const Environment &env);
  // True during the backoff of `policy`. Sets retry_s.
  [[nodiscard]] bool backing_off(const PolicyState &policy,
                                 std::uint64_t mono_ms);

  const EngineConfig &config_;
  TargetSource &source_;
  Sha256 &hash_;
  Transport &transport_;
  StoragePort &storage_;

  // The stored target is in memory, and generation_ and reloads_ name it.
  bool loaded_ = false;
  // generation_ and reloads_ name the target policy_ belongs to.
  bool seen_ = false;
  std::uint32_t generation_ = 0;
  std::uint32_t reloads_ = 0;
  std::optional<LoadError> load_error_{};
  StoredTarget stored_{};
  Target target_{};
  ResolvedTarget resolved_{};
  std::array<char, kMaxKeyRoot> root_{};
  std::size_t root_size_ = 0;
  // ledger_id(resolved_), set by resolve().
  std::uint32_t ledger_ = 0;

  PolicyState policy_{};
  // README.md, AGENTS.md and the Collection have a backoff of their own, so a
  // store that fails only them holds no data file up.
  PolicyState collection_policy_{};
  ErrClass collection_err_ = ErrClass::None;
  ErrCode collection_code_{};
  ErrClass stop_err_ = ErrClass::None;
  bool collection_due_ = true;
  // Files from this order() on wait until the monotonic time. RAM only, so a
  // restart asks the store once and hears it again.
  std::uint32_t wait_from_ = kNoWait;
  std::uint64_t files_until_ms_ = 0;
  bool retry_pending_ = false;
  // The next plan starts one more offer of the refused files.
  bool offer_refused_ = false;
  bool test_pending_ = false;
  std::uint32_t tests_ = 0;
  std::uint64_t bytes_put_ = 0;
  Status status_{};
  // The error code of a store reply in this step. fail() copies it, so an
  // error with no reply, such as a local read, shows no older code.
  ErrCode reply_code_{};

  SentPut sent_{};
  // sent_ holds a PUT.
  bool sent_known_ = false;
  // NVS `osup/put` was read, holds something, holds sent_.
  bool sent_loaded_ = false;
  bool sent_stored_ = false;
  bool sent_current_ = false;

  // source.coop STS credentials.
  Credentials creds_{};
  // Content-MD5 of the body, here and not on the stack.
  md5::Stream md5_{};
  PutRequest request_{};
  std::array<char, kMaxObjectKey> key_{};
  std::array<char, kMaxEtag> etag_{};
  std::array<char, kResponseMax> response_{};
  // The STS request with the API key in it. Here and not on the stack, the
  // TLS handshake below it is the deepest path of the task.
  std::array<char, kStsBodyMax> sts_body_{};
  std::array<std::uint8_t, kChunkBytes> chunk_{};
};

// The page 11 `collection` value of a complete target. The config side
// answers it while no upload task runs, the engine while one does.
[[nodiscard]] CollectionState collection_state(std::string_view host_name,
                                               std::string_view host_url,
                                               std::string_view source_url,
                                               std::string_view owner_provider,
                                               std::string_view owner_url);

// "<root>/_probe/thing=<thing>/create/<boot>-<n>.json", or overwrite, without
// "<root>/" when the root is empty. `boot` is 32 lowercase hex and `thing` a
// Thing id. Not NUL terminated.
[[nodiscard]] std::expected<std::size_t, KeyError>
probe_key(std::string_view root, std::string_view thing, bool create,
          std::string_view boot, std::uint32_t n, std::span<char> out);

} // namespace opensensor::upload
