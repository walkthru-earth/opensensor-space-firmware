#include "os_upload_policy.h"

#include "os_upload_sts.h"
#include "os_upload_target.h"
#include "os_upload_text.h"

#include <data_file_name.h>
#include <sync_codec.h>

#include <algorithm>
#include <utility>

namespace opensensor::upload {
namespace {

// No "." or ".." segment, the only key text a store could read as a
// relative path. ".." inside a segment, as in "a..b", is a plain name.
bool dot_segment_free(std::string_view key) {
  std::size_t start = 0;
  while (true) {
    const std::size_t slash = key.find('/', start);
    const std::string_view segment = key.substr(
        start, slash == std::string_view::npos ? std::string_view::npos
                                               : slash - start);
    if (segment == "." || segment == "..")
      return false;
    if (slash == std::string_view::npos)
      return true;
    start = slash + 1;
  }
}

bool slug(std::string_view s, std::size_t max) {
  return !s.empty() && s.size() <= max && s.front() != '-' && s.back() != '-' &&
         std::ranges::all_of(s, [](char c) {
           return text::is_lower(c) || text::is_digit(c) || c == '-';
         });
}

bool prefix_ok(std::string_view p) {
  if (p.empty() || p.size() > kMaxProdPrefix || p.back() != '/' ||
      p.front() == '/' || p.starts_with("dev/") ||
      p.find("//") != std::string_view::npos ||
      p.find("..") != std::string_view::npos)
    return false;
  return std::ranges::all_of(p, [](char c) {
    return text::is_lower(c) || text::is_digit(c) || c == '-' || c == '_' ||
           c == '.' || c == '=' || c == '/';
  });
}

// Consumes `literal` from the front of `rest`.
bool take(std::string_view &rest, std::string_view literal) {
  if (!rest.starts_with(literal))
    return false;
  rest.remove_prefix(literal.size());
  return true;
}

// Consumes exactly `n` digits.
std::int64_t take_digits(std::string_view &rest, std::size_t n) {
  if (rest.size() < n)
    return -1;
  const std::int64_t v = text::parse_digits(rest.substr(0, n));
  rest.remove_prefix(n);
  return v;
}

// Consumes up to `stop`, requiring 1 to `max` bytes all matching `ok`.
template <typename Pred>
bool take_until(std::string_view &rest, char stop, std::size_t max, Pred ok) {
  const std::size_t at = rest.find(stop);
  if (at == 0 || at == std::string_view::npos || at > max)
    return false;
  if (!std::ranges::all_of(rest.substr(0, at), ok))
    return false;
  rest.remove_prefix(at + 1);
  return true;
}

bool thing_id_char(char c) {
  return text::is_lower(c) || text::is_digit(c) || c == '-' || c == '_';
}

// The id rule of finalized_dated's "thing=<id>/" segment.
bool thing_id(std::string_view id) {
  return !id.empty() && id.size() <= 64 &&
         std::ranges::all_of(id, thing_id_char);
}

// "thing=<id>/<file>" with a well formed id, the id returned.
std::optional<std::string_view> thing_file(std::string_view name,
                                           std::string_view file) {
  std::string_view rest = name;
  if (!take(rest, "thing=") || !rest.ends_with(file))
    return std::nullopt;
  rest.remove_suffix(file.size());
  if (!rest.ends_with('/'))
    return std::nullopt;
  rest.remove_suffix(1);
  if (!thing_id(rest))
    return std::nullopt;
  return rest;
}

// The sort key of a pending object, its Parquet file time and name.
struct PlanKey {
  std::uint32_t order = 0;
  std::array<char, kMaxArchiveName> parquet{};
  std::size_t size = 0;

  [[nodiscard]] std::string_view view() const { return {parquet.data(), size}; }
};

bool before(std::uint32_t order, std::string_view parquet,
            const PlanKey &best) {
  return order < best.order || (order == best.order && parquet < best.view());
}

// The Parquet name behind a sidecar, written to `out`, and its file time.
struct Stem {
  std::size_t size = 0;
  FileTime time{};
};

// A sidecar "<stem>.json" passes exactly when "<stem>.parquet" passes
// finalized_dated, the rule its Parquet is uploaded by.
[[nodiscard]] std::expected<Stem, NameError>
sidecar_stem(std::string_view sidecar, std::span<char> out) {
  using sync::kParquetSuffix;
  using sync::kSidecarSuffix;
  if (!sidecar.ends_with(kSidecarSuffix) ||
      sidecar.size() - kSidecarSuffix.size() + kParquetSuffix.size() >
          kMaxArchiveName)
    return std::unexpected(NameError::NotAdmitted);
  text::Writer w(out);
  w.put(sidecar.substr(0, sidecar.size() - kSidecarSuffix.size()));
  w.put(kParquetSuffix);
  if (!w.ok())
    return std::unexpected(NameError::Overflow);
  const auto time = finalized_dated(w.view());
  if (!time)
    return std::unexpected(NameError::NotAdmitted);
  return Stem{.size = w.size(), .time = *time};
}

// What admit_object decides, plus the Parquet stem and file time so
// plan_next never parses or builds the same name twice. For a Parquet the
// stem is the name itself and `stem_size` stays 0.
struct Admitted {
  ObjectKind kind = ObjectKind::Parquet;
  std::size_t stem_size = 0;
  FileTime time{};
};

[[nodiscard]] std::expected<Admitted, NameError>
admit(std::string_view name, std::string_view own_thing, std::span<char> stem) {
  if (const auto time = finalized_dated(name))
    return Admitted{.kind = ObjectKind::Parquet, .stem_size = 0, .time = *time};
  constexpr std::array<std::pair<std::string_view, ObjectKind>, 3> kThingFiles =
      {{{kCollectionFile, ObjectKind::Collection},
        {kReadmeFile, ObjectKind::Readme},
        {kAgentsFile, ObjectKind::Agents}}};
  for (const auto &[file, kind] : kThingFiles) {
    if (const auto id = thing_file(name, file)) {
      if (!thing_id(own_thing) || *id != own_thing)
        return std::unexpected(NameError::OtherThing);
      return Admitted{.kind = kind};
    }
  }
  if (const auto s = sidecar_stem(name, stem))
    return Admitted{
        .kind = ObjectKind::Sidecar, .stem_size = s->size, .time = s->time};
  return std::unexpected(NameError::NotAdmitted);
}

// True when `name` sits below "thing=<own_thing>/".
bool own_thing_file(std::string_view name, std::string_view own_thing) {
  std::string_view rest = name;
  return take(rest, "thing=") && take(rest, own_thing) && take(rest, "/");
}

} // namespace

bool safe_archive_name(std::string_view name) {
  if (name.size() < 9 || name.size() > kMaxArchiveName || name.front() == '/' ||
      !name.ends_with(".parquet"))
    return false;
  if (!std::ranges::all_of(name, [](char c) {
        return text::is_digit(c) || text::is_lower(c) || c == '-' || c == '.' ||
               c == '_' || c == '=' || c == '/';
      }))
    return false;
  return name.find("..") == std::string_view::npos &&
         name.find("//") == std::string_view::npos;
}

std::optional<FileTime> finalized_dated(std::string_view name) {
  if (!safe_archive_name(name))
    return std::nullopt;
  std::string_view rest = name;
  if (!take(rest, "thing=") || !take_until(rest, '/', 64, thing_id_char))
    return std::nullopt;
  if (!take(rest, "year="))
    return std::nullopt;
  const std::int64_t year = take_digits(rest, 4);
  if (!take(rest, "/month="))
    return std::nullopt;
  const std::int64_t month = take_digits(rest, 2);
  if (!take(rest, "/day="))
    return std::nullopt;
  const std::int64_t day = take_digits(rest, 2);
  if (!take(rest, "/") || year < 2020 || year > 2099 || month < 1 ||
      month > 12 || day < 1 || day > 31)
    return std::nullopt;
  // safe_archive_name checked the suffix.
  rest.remove_suffix(sync::kParquetSuffix.size());
  const auto file = data_name::parse(rest);
  if (!file)
    return std::nullopt;
  return FileTime{.year = static_cast<std::uint16_t>(year),
                  .month = static_cast<std::uint8_t>(month),
                  .day = static_cast<std::uint8_t>(day),
                  .hour = static_cast<std::uint8_t>(file->minute / 60),
                  .minute = static_cast<std::uint8_t>(file->minute % 60)};
}

bool slot_in_use(const FileTime &file, std::int64_t utc_s) {
  if (utc_s <= 0)
    return false;
  const text::Civil today = text::civil_from_days(utc_s / 86400);
  const std::int64_t slot =
      utc_s % 86400 / data_name::kSlotSeconds * data_name::kSlotMinutes;
  return file.year == today.year && file.month == today.month &&
         file.day == today.day && file.hour * 60 + file.minute == slot;
}

bool file_waits(const FileTime &file, std::int64_t utc_s,
                std::uint32_t wait_from) {
  return file.order() >= wait_from || slot_in_use(file, utc_s);
}

std::optional<std::uint32_t> file_order(std::string_view name) {
  std::array<char, kMaxArchiveName> parquet{};
  if (const auto size = sidecar_parquet(name, parquet))
    name = std::string_view(parquet.data(), *size);
  const auto time = finalized_dated(name);
  return time ? std::optional(time->order()) : std::nullopt;
}

std::expected<std::size_t, NameError> sidecar_parquet(std::string_view sidecar,
                                                      std::span<char> out) {
  const auto s = sidecar_stem(sidecar, out);
  if (!s)
    return std::unexpected(s.error());
  return s->size;
}

std::expected<ObjectKind, NameError> admit_object(std::string_view name,
                                                  std::string_view own_thing) {
  std::array<char, kMaxArchiveName> stem{};
  const auto a = admit(name, own_thing, stem);
  if (!a)
    return std::unexpected(a.error());
  return a->kind;
}

std::expected<std::size_t, KeyError>
tree_root(const Destination &dest, std::string_view root, std::span<char> out) {
  if (!key_root_ok(root))
    return std::unexpected(KeyError::BadRoot);
  if (!slug(dest.board, kMaxBoard))
    return std::unexpected(KeyError::BadBoard);
  if (dest.tree == Tree::Prod && !prefix_ok(dest.prod_prefix))
    return std::unexpected(KeyError::BadPrefix);
  if (dest.tree != Tree::Prod && !dest.prod_prefix.empty())
    return std::unexpected(KeyError::BadPrefix);
  text::Writer w(out.size() > kMaxObjectKey ? out.first(kMaxObjectKey) : out);
  if (dest.tree == Tree::Root) {
    // The key root alone, empty when the owner prefix is empty.
    w.put(root);
    if (!w.ok())
      return std::unexpected(KeyError::Overflow);
    return w.size();
  }
  if (!root.empty()) {
    w.put(root);
    w.put('/');
  }
  if (dest.tree == Tree::Dev) {
    w.put(kDevPrefix);
    w.put(dest.board);
  } else {
    // prefix_ok makes it end in '/', which the root leaves out.
    w.put(dest.prod_prefix.substr(0, dest.prod_prefix.size() - 1));
  }
  if (!w.ok())
    return std::unexpected(KeyError::Overflow);
  return w.size();
}

std::expected<std::size_t, KeyError> object_key(const Destination &dest,
                                                std::string_view root,
                                                std::string_view name,
                                                std::span<char> out) {
  const std::span<char> bounded =
      out.size() > kMaxObjectKey ? out.first(kMaxObjectKey) : out;
  const auto base = tree_root(dest, root, bounded);
  if (!base)
    return std::unexpected(base.error());
  if (!admit_object(name, dest.thing))
    return std::unexpected(KeyError::BadName);
  text::Writer w(bounded.subspan(*base));
  // No leading '/' when the Root tree has an empty key root.
  if (*base > 0)
    w.put('/');
  w.put(name);
  if (!w.ok())
    return std::unexpected(KeyError::Overflow);
  const std::string_view key(bounded.data(), *base + w.size());
  if (!key_within_target(dest, root, key))
    return std::unexpected(KeyError::OutsideTarget);
  return key.size();
}

bool key_within_target(const Destination &dest, std::string_view root,
                       std::string_view key) {
  if (key.empty() || key.size() > kMaxObjectKey || !dot_segment_free(key) ||
      key.find("//") != std::string_view::npos || !key_root_ok(root))
    return false;
  std::string_view rest = key;
  if (!root.empty() && (!take(rest, root) || !take(rest, "/")))
    return false;
  if (dest.tree == Tree::Root)
    return admit_object(rest, dest.thing).has_value();
  if (dest.tree == Tree::Dev)
    return take(rest, kDevPrefix) && take(rest, dest.board) &&
           take(rest, "/") && admit_object(rest, dest.thing).has_value();
  return !rest.starts_with("dev/") && take(rest, dest.prod_prefix) &&
         admit_object(rest, dest.thing).has_value();
}

std::optional<NextObject> plan_next(const LedgerView &ledger,
                                    std::span<const Candidate> candidates,
                                    const PlanInputs &in) {
  std::optional<NextObject> best;
  PlanKey key;
  const Candidate *collection = nullptr;
  std::array<char, kMaxArchiveName> stem{};
  if (!thing_id(in.own_thing))
    return std::nullopt;
  for (const Candidate &c : candidates) {
    if (!own_thing_file(c.name, in.own_thing))
      continue;
    const auto a = admit(c.name, in.own_thing, stem);
    if (!a || c.bytes == 0)
      continue;
    const ObjectKind kind = a->kind;
    if (kind == ObjectKind::Readme || kind == ObjectKind::Agents)
      continue;
    if (kind == ObjectKind::Collection) {
      collection = &c;
      continue;
    }
    const std::string_view stem_parquet =
        kind == ObjectKind::Sidecar
            ? std::string_view(stem.data(), a->stem_size)
            : c.name;
    const std::uint32_t order = a->time.order();
    // Same file, same key. Only one of the pair can be pending at a time.
    if (best && !before(order, stem_parquet, key))
      continue;
    // The ledger is asked only about a better candidate.
    if (ledger.contains(c.name))
      continue;
    if (kind == ObjectKind::Sidecar && !ledger.contains(stem_parquet))
      continue;
    const bool refused =
        kind == ObjectKind::Sidecar && ledger.refused(stem_parquet);
    const bool read_only =
        refused || (kind == ObjectKind::Sidecar &&
                    (ledger.taken(stem_parquet) || ledger.taken(c.name)));
    if (!read_only && file_waits(a->time, in.utc_s, in.wait_from))
      continue;
    best = NextObject{.name = c.name,
                      .bytes = c.bytes,
                      .kind = kind,
                      .if_none_match = create_only(kind),
                      .content_type = content_type_of(kind),
                      .read_only = read_only,
                      .refused = refused};
    key.order = order;
    std::ranges::copy(stem_parquet, key.parquet.begin());
    key.size = stem_parquet.size();
  }
  if (best || !in.collection_due || collection == nullptr)
    return best;
  return NextObject{.name = collection->name,
                    .bytes = collection->bytes,
                    .kind = ObjectKind::Collection,
                    .if_none_match = create_only(ObjectKind::Collection),
                    .content_type = content_type_of(ObjectKind::Collection)};
}

void NextFile::offer(std::string_view candidate, std::uint64_t file_bytes) {
  const auto time = finalized_dated(candidate);
  if (!time || file_bytes == 0)
    return;
  const std::uint32_t order = time->order();
  if (found()) {
    if (order > order_)
      return;
    if (order == order_ && candidate >= name())
      return;
  }
  if (ledger_.contains(candidate))
    return;
  std::ranges::copy(candidate, name_.begin());
  size_ = candidate.size();
  bytes_ = file_bytes;
  order_ = order;
}

Gate decide(const PolicyState &state, const Inputs &in) {
  if (!in.enabled)
    return Gate::Disabled;
  if (state.stopped && state.stopped_key_generation == in.key_generation)
    return Gate::Stopped;
  if (!utc_trusted(in.clock))
    return Gate::ClockUntrusted;
  if (!in.network_up)
    return Gate::Offline;
  if (state.failures > 0 && in.mono_ms < state.retry_at_ms)
    return Gate::BackingOff;
  return Gate::Run;
}

std::uint32_t backoff_ms(std::uint32_t failures) {
  if (failures == 0)
    return 0;
  std::uint64_t delay = kBackoffFirstMs;
  for (std::uint32_t i = 1; i < failures && delay < kBackoffMaxMs; ++i)
    delay *= 2;
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(delay, kBackoffMaxMs));
}

void apply(PolicyState &state, Outcome outcome, const Inputs &in) {
  if (state.stopped && state.stopped_key_generation != in.key_generation)
    state = PolicyState{};
  switch (outcome) {
  case Outcome::Uploaded:
  case Outcome::AlreadyUploaded:
  case Outcome::NothingPending:
    state.failures = 0;
    state.retry_at_ms = 0;
    return;
  case Outcome::Transient:
    if (state.failures < UINT32_MAX)
      ++state.failures;
    state.retry_at_ms = in.mono_ms + backoff_ms(state.failures);
    return;
  case Outcome::AuthRejected:
  case Outcome::RequestRejected:
  case Outcome::OutsideTarget:
    state.stopped = true;
    state.stopped_key_generation = in.key_generation;
    return;
  }
}

std::optional<std::int64_t> file_too_early(ObjectKind kind, int status,
                                           std::string_view code,
                                           std::string_view reply,
                                           std::int64_t utc_s) {
  constexpr std::string_view kOpen = "<NotBefore>";
  constexpr std::string_view kClose = "</NotBefore>";
  constexpr std::size_t kTime = 20;
  if (kind != ObjectKind::Parquet && kind != ObjectKind::Sidecar)
    return std::nullopt;
  if (status != 429 || code != kObjectTooEarly)
    return std::nullopt;
  const std::size_t open = reply.find(kOpen);
  if (open == std::string_view::npos || open != reply.rfind(kOpen))
    return std::nullopt;
  const std::string_view rest = reply.substr(open + kOpen.size());
  if (rest.find(kClose) != kTime)
    return std::nullopt;
  // Of 20 characters only the form with a 'Z' and no fraction parses.
  const auto time = parse_iso8601(rest.substr(0, kTime));
  if (!time || *time <= utc_s || *time - utc_s > kEarlyMaxSeconds)
    return std::nullopt;
  return *time;
}

bool throttling_code(std::string_view code) {
  constexpr std::array<std::string_view, 8> kCodes = {
      "SlowDown",         "Throttling",        "ThrottlingException",
      "RequestThrottled", "TooManyRequests",   "RequestLimitExceeded",
      "ServerBusy",       "OperationTimedOut",
  };
  return std::ranges::find(kCodes, code) != kCodes.end();
}

bool digest_mismatch(std::string_view code) {
  return code == "BadDigest" || code == "Md5Mismatch" ||
         code == "XAmzContentSHA256Mismatch";
}

PutClass classify_put(int status, std::string_view code) {
  if (status >= 200 && status < 300)
    return PutClass::Created;
  if (status == 412)
    return PutClass::Exists;
  // A busy store, a clock step or damaged bytes, back off and try again.
  if (status >= 400 && (throttling_code(code) || digest_mismatch(code) ||
                        code == "RequestTimeTooSkewed"))
    return PutClass::Transient;
  if ((status == 400 || status == 403) &&
      (code == "ExpiredToken" || code == "TokenRefreshRequired"))
    return PutClass::Expired;
  if (status == 401 || status == 403)
    return PutClass::Auth;
  if (status <= 0 || status == 408 || status == 409 || status == 429 ||
      (status >= 500 && status < 600))
    return PutClass::Transient;
  return PutClass::Rejected;
}

Outcome classify_sts_failure(int status, std::string_view code) {
  if (code == "InvalidIdentityToken")
    return Outcome::AuthRejected;
  if (throttling_code(code) || code == "IDPCommunicationError")
    return Outcome::Transient;
  if (status >= 400 && status < 500 && status != 408 && status != 429)
    return Outcome::AuthRejected;
  return Outcome::Transient;
}

} // namespace opensensor::upload
