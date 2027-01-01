#include "os_upload_planner.h"

#include "os_upload_ledger.h"
#include "os_upload_text.h"

#include <sync_codec.h>

#include <algorithm>

namespace opensensor::upload {
namespace {

// "<key>=<digits>" with exactly `width` digits in [low, high].
int folder_value(std::string_view name, std::string_view key, std::size_t width,
                 int low, int high) {
  if (name.size() != key.size() + 1 + width || !name.starts_with(key) ||
      name[key.size()] != '=')
    return -1;
  const auto value = text::parse_digits(name.substr(key.size() + 1));
  if (value < low || value > high)
    return -1;
  return static_cast<int>(value);
}

// Collects the year, month or day folders of one listing as a bit mask.
class FolderMask final : public EntrySink {
public:
  FolderMask(std::string_view key, std::size_t width, int low, int high,
             std::array<std::uint64_t, 2> &mask)
      : key_(key), width_(width), low_(low), high_(high), mask_(mask) {}

  void entry(const DirEntry &e) override {
    if (!e.directory)
      return;
    const int value = folder_value(e.name, key_, width_, low_, high_);
    if (value < 0)
      return;
    const int bit = value - low_;
    mask_[static_cast<std::size_t>(bit / 64)] |= std::uint64_t{1} << (bit % 64);
  }

private:
  std::string_view key_;
  std::size_t width_;
  int low_;
  int high_;
  std::array<std::uint64_t, 2> &mask_;
};

// The lowest set bit at or above `from`, or -1.
int lowest_from(const std::array<std::uint64_t, 2> &mask, int from) {
  for (int bit = std::max(from, 0); bit < 128; ++bit)
    if ((mask[static_cast<std::size_t>(bit / 64)] >> (bit % 64)) & 1U)
      return bit;
  return -1;
}

// Day files of both roots, card first. A flash name the card also holds is
// dropped, so the origin copy is the one planned.
class DayFiles final : public EntrySink {
public:
  DayFiles(const PlannerBuffers &b, std::string_view folder)
      : b_(b), folder_(folder) {}

  void source(Source s) { source_ = s; }
  [[nodiscard]] bool overflow() const { return overflow_; }
  [[nodiscard]] std::size_t count() const { return count_; }

  void entry(const DirEntry &e) override {
    if (e.directory || overflow_)
      return;
    const std::size_t size = folder_.size() + 1 + e.name.size();
    if (size > kMaxArchiveName)
      return; // admit_object refuses such a name anyway
    // A flash name the card holds is dropped before the room check, so a
    // full day in the middle of a copy back still fits (#281 nit 4).
    const auto same = [&](std::string_view name) {
      return name.size() == size && name.starts_with(folder_) &&
             name[folder_.size()] == '/' &&
             name.substr(folder_.size() + 1) == e.name;
    };
    if (source_ == Source::Flash)
      for (std::size_t i = 0; i < count_; ++i)
        if (b_.sources[i] == Source::Card && same(b_.candidates[i].name))
          return;
    if (count_ == b_.candidates.size() || count_ == b_.sources.size() ||
        used_ + size > b_.names.size()) {
      overflow_ = true;
      return;
    }
    char *at = b_.names.data() + used_;
    std::ranges::copy(folder_, at);
    at[folder_.size()] = '/';
    std::ranges::copy(e.name, at + folder_.size() + 1);
    const std::string_view name(at, size);
    used_ += size;
    b_.candidates[count_] = {.name = name, .bytes = e.bytes};
    b_.sources[count_] = source_;
    ++count_;
  }

private:
  const PlannerBuffers &b_;
  std::string_view folder_;
  Source source_ = Source::Card;
  std::size_t used_ = 0;
  std::size_t count_ = 0;
  bool overflow_ = false;
};

// PlannerBuffers::taken. An Item with kUnread has a `taken` line with no extent
// and no line after it that settles it.
constexpr std::uint8_t kTaken = 1;
constexpr std::uint8_t kUnread = 2;
constexpr std::uint8_t kRefused = 4;
// A later line of the same name wins over such a one, so an Item that is read
// or sent and a refused file that is offered once more do not come up for ever.
constexpr std::uint8_t kOpen = kUnread | kRefused;

// "<stem>" of a Parquet or its Item. Names of one Thing sort by time, and '.'
// sorts before '_', so these do too.
std::string_view stem_of(std::string_view name) {
  return name.substr(0, name.rfind('.'));
}

// The names of one day's ledger, exact matches only. With `offered`, a refused
// file after that name counts as one with no line.
class DayLedger final : public LedgerView {
public:
  DayLedger(std::span<const std::string_view> names,
            std::span<const std::uint8_t> taken,
            std::optional<std::string_view> offered)
      : names_(names), taken_(taken), offered_(offered) {}
  [[nodiscard]] bool contains(std::string_view name) const override {
    return (flags(name) & kUnread) == 0;
  }
  [[nodiscard]] bool taken(std::string_view name) const override {
    return is(name, kTaken);
  }
  [[nodiscard]] bool refused(std::string_view name) const override {
    return is(name, kRefused);
  }

private:
  // A name with no line has every flag set.
  static constexpr std::uint8_t kNoLine = 0xff;
  [[nodiscard]] std::uint8_t flags(std::string_view name) const {
    const auto at = std::ranges::find(names_, name);
    if (at == names_.end())
      return kNoLine;
    const std::uint8_t f =
        taken_[static_cast<std::size_t>(at - names_.begin())];
    return (f & kRefused) != 0 && offered_ && stem_of(name) > *offered_
               ? kNoLine
               : f;
  }
  [[nodiscard]] bool is(std::string_view name, std::uint8_t flag) const {
    const std::uint8_t f = flags(name);
    return f != kNoLine && (f & flag) != 0;
  }

  std::span<const std::string_view> names_;
  std::span<const std::uint8_t> taken_;
  std::optional<std::string_view> offered_;
};

} // namespace

void Planner::note_latest(std::string_view item, const ItemExtent &extent) {
  std::array<char, kMaxArchiveName> parquet{};
  const auto size = sidecar_parquet(item, parquet);
  if (!size)
    return;
  const auto time = finalized_dated({parquet.data(), *size});
  if (!time)
    return;
  const std::uint32_t order = time->order();
  if (latest_size_ > 0) {
    if (order != latest_order_) {
      if (order < latest_order_)
        return;
    } else if (extent.end_us != latest_end_us_) {
      if (extent.end_us < latest_end_us_)
        return;
    } else if (item <= latest_item())
      return;
  }
  std::ranges::copy(item, latest_.begin());
  latest_size_ = item.size();
  latest_order_ = order;
  latest_end_us_ = extent.end_us;
}

std::optional<ItemMobility> Planner::latest_mobility(ArchiveFs &fs) {
  if (latest_size_ == 0)
    return std::nullopt;
  const auto chunk =
      std::span(reinterpret_cast<std::uint8_t *>(buffers_.ledger.data()),
                std::min(buffers_.ledger.size(), kChunkBytes));
  for (const Source source : {Source::Card, Source::Flash}) {
    ExtentScan scan;
    std::uint64_t offset = 0;
    auto got = fs.read(source, latest_item(), offset, chunk);
    while (got && *got > 0) {
      scan.feed(chunk.first(*got));
      offset += *got;
      got = fs.read(source, latest_item(), offset, chunk);
    }
    if (got && scan.finish())
      return scan.mobility();
  }
  return std::nullopt;
}

void Planner::reset() {
  latest_size_ = 0;
  census_ = true;
  census_begun_ = false;
  census_from_ = 0;
  census_count_ = 0;
  cursor_ = 0;
  queued_ = kQueuedUnknown;
  census_taken_ = 0;
  census_refused_ = 0;
  census_taken_from_ = 0;
  taken_ = kQueuedUnknown;
  refused_ = kQueuedUnknown;
  held_day_ = UINT32_MAX;
  held_ = held_by_store_ = 0;
  rest_from_ = kNoWait;
  offering_ = false;
  offered_size_ = 0;
  // The card may be another one, with other lines.
  day_lines_ = 0;
}

bool Planner::has_refused_line(std::string_view name) const {
  const DayLedger ledger(buffers_.recorded.first(day_lines_),
                         buffers_.taken.first(day_lines_), std::nullopt);
  return ledger.refused(name);
}

std::optional<Planner::Day> Planner::day_of(std::string_view name) {
  const auto kind = admit_object(name, {});
  if (!kind || (*kind != ObjectKind::Parquet && *kind != ObjectKind::Sidecar))
    return std::nullopt;
  // "thing=<id>/year=YYYY/month=MM/day=DD/<file>".
  const std::string_view rest = name.substr(name.find('/') + 1);
  const int year = folder_value(rest.substr(0, 9), "year", 4, kFirstYear,
                                kFirstYear + kYears - 1);
  const int month = folder_value(rest.substr(10, 8), "month", 2, 1, 12);
  const int day = folder_value(rest.substr(19, 6), "day", 2, 1, 31);
  if (year < 0 || month < 0 || day < 0)
    return std::nullopt;
  return Day{.year = year, .month = month, .day = day};
}

void Planner::changed(std::string_view name, std::uint32_t new_objects) {
  const auto day = day_of(name);
  if (!day)
    return;
  const Day d = *day;
  rest_from_ = kNoWait;
  if (d.order() < cursor_) {
    // The walk goes back and passes days with waiting files again. It starts at
    // the first of them, so it counts each of them once.
    cursor_ = std::min(d.order(), held_day_);
    held_day_ = UINT32_MAX;
    held_ = held_by_store_ = 0;
  }
  // A census still walking may have passed this day already.
  if (census_)
    census_from_ = std::min(census_from_, d.order());
  if (queued_ != kQueuedUnknown)
    queued_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        std::uint64_t{queued_} + new_objects, UINT32_MAX - 1));
}

void Planner::recorded(const LedgerEntry &entry) {
  if (entry.extent)
    note_latest(entry.name, *entry.extent);
  if (entry.unsent())
    return;
  const bool stays = entry.taken() || entry.refused();
  const std::string_view stem = stem_of(entry.name);
  const bool later = entry.refused() &&
                     stem > std::string_view(offered_.data(), offered_size_);
  // The file without an answer went before its turn. The refused files before
  // it still wait for theirs, so this one is offered again and counted then.
  const bool again = later && ahead_ && offering_;
  if (stays && !again) {
    std::uint32_t &count = entry.taken() ? taken_ : refused_;
    if (count < kQueuedUnknown - 1)
      ++count;
  }
  // `queued` has the Item of a Parquet while the Item has no line, and it
  // leaves with a Parquet that stays here. The Item of a refused one has a
  // line, and it joins when that Parquet goes up after all.
  std::uint32_t gone = 1;
  if (entry.name.ends_with(sync::kParquetSuffix)) {
    // The day it was planned from is still loaded.
    const auto files = buffers_.candidates.first(day_files_);
    const auto item = std::ranges::find_if(files, [&](const Candidate &c) {
      return c.bytes > 0 && c.name.ends_with(sync::kSidecarSuffix) &&
             stem_of(c.name) == stem_of(entry.name);
    });
    if (item != files.end()) {
      const bool line = std::ranges::contains(
          buffers_.recorded.first(day_lines_), item->name);
      if (stays && !line)
        gone = 2;
      else if (!stays && line && has_refused_line(entry.name))
        gone = 0;
    }
  }
  if (again)
    --gone;
  else if (later) {
    std::ranges::copy(stem, offered_.begin());
    offered_size_ = stem.size();
  }
  if (queued_ != kQueuedUnknown)
    queued_ -= std::min(queued_, gone);
}

std::uint32_t Planner::count_pending(const LedgerView &ledger,
                                     std::span<const Candidate> candidates,
                                     std::string_view thing,
                                     std::optional<Hold> hold) {
  std::array<char, kMaxArchiveName> stem{};
  std::uint32_t pending = 0;
  for (const Candidate &c : candidates) {
    const auto kind = admit_object(c.name, thing);
    if (!kind || c.bytes == 0 || ledger.contains(c.name))
      continue;
    std::string_view parquet = c.name;
    if (*kind == ObjectKind::Sidecar) {
      const auto size = sidecar_parquet(c.name, stem);
      if (!size)
        continue;
      parquet = std::string_view(stem.data(), *size);
      // Such an Item is only read, so it is not pending.
      if (ledger.taken(parquet) || ledger.taken(c.name) ||
          ledger.refused(parquet))
        continue;
      // An Item whose Parquet is gone is never offered, so it does not count.
      if (!ledger.contains(parquet) &&
          std::ranges::none_of(candidates, [&](const Candidate &other) {
            return other.bytes != 0 && other.name == parquet;
          }))
        continue;
    } else if (*kind != ObjectKind::Parquet)
      continue;
    if (hold) {
      const auto time = finalized_dated(parquet);
      if (!time || !file_waits(*time, hold->utc_s, hold->wait_from))
        continue;
    }
    ++pending;
  }
  return pending;
}

std::expected<std::optional<Planner::Day>, StorageError>
Planner::next_day(ArchiveFs &fs, std::string_view thing, std::uint32_t from) {
  const Day start{.year = static_cast<int>(from >> 9),
                  .month = static_cast<int>((from >> 5) & 0x0fU),
                  .day = static_cast<int>(from & 0x1fU)};
  std::array<char, 6 + 64 + 1 + 9 + 1 + 8 + 1 + 6> path{};
  const auto list_mask = [&](std::string_view folder, std::string_view key,
                             std::size_t width, int low, int high,
                             std::array<std::uint64_t, 2> &mask)
      -> std::expected<void, StorageError> {
    mask = {};
    FolderMask sink(key, width, low, high, mask);
    for (const Source s : {Source::Card, Source::Flash}) {
      if (const auto r = fs.list(s, folder, sink); !r)
        return std::unexpected(r.error());
    }
    return {};
  };
  text::Writer base(path);
  base.put("thing=");
  base.put(thing);
  if (!base.ok())
    return std::unexpected(StorageError::Io);
  const std::size_t thing_size = base.size();

  std::array<std::uint64_t, 2> years{};
  if (const auto r = list_mask(base.view(), "year", 4, kFirstYear,
                               kFirstYear + kYears - 1, years);
      !r)
    return std::unexpected(r.error());
  for (int y = lowest_from(years, start.year - kFirstYear); y >= 0;
       y = lowest_from(years, y + 1)) {
    const int year = kFirstYear + y;
    text::Writer yw(path);
    yw.put(std::string_view(path.data(), thing_size));
    yw.put("/year=");
    yw.put_uint(static_cast<std::uint64_t>(year));
    const std::size_t year_size = yw.size();
    std::array<std::uint64_t, 2> months{};
    if (const auto r = list_mask(yw.view(), "month", 2, 1, 12, months); !r)
      return std::unexpected(r.error());
    const int first_month = year == start.year ? std::max(start.month, 1) : 1;
    for (int m = lowest_from(months, first_month - 1); m >= 0;
         m = lowest_from(months, m + 1)) {
      const int month = m + 1;
      text::Writer mw(path);
      mw.put(std::string_view(path.data(), year_size));
      mw.put("/month=");
      mw.put(static_cast<char>('0' + month / 10));
      mw.put(static_cast<char>('0' + month % 10));
      std::array<std::uint64_t, 2> days{};
      if (const auto r = list_mask(mw.view(), "day", 2, 1, 31, days); !r)
        return std::unexpected(r.error());
      const int first_day = year == start.year && month == start.month
                                ? std::max(start.day, 1)
                                : 1;
      const int d = lowest_from(days, first_day - 1);
      if (d >= 0)
        return Day{.year = year, .month = month, .day = d + 1};
    }
  }
  return std::optional<Day>{};
}

std::expected<Planner::Loaded, StorageError>
Planner::load_day(ArchiveFs &fs, std::string_view thing, const Day &day,
                  CensusSink *sink) {
  std::array<char, 6 + 64 + 1 + 9 + 1 + 8 + 1 + 6> folder{};
  text::Writer w(folder);
  w.put("thing=");
  w.put(thing);
  w.put("/year=");
  w.put_uint(static_cast<std::uint64_t>(day.year));
  w.put("/month=");
  w.put(static_cast<char>('0' + day.month / 10));
  w.put(static_cast<char>('0' + day.month % 10));
  w.put("/day=");
  w.put(static_cast<char>('0' + day.day / 10));
  w.put(static_cast<char>('0' + day.day % 10));
  if (!w.ok())
    return std::unexpected(StorageError::Io);
  day_files_ = 0;
  day_lines_ = 0;
  DayFiles files(buffers_, w.view());
  for (const Source s : {Source::Card, Source::Flash}) {
    files.source(s);
    if (const auto r = fs.list(s, w.view(), files); !r)
      return std::unexpected(r.error());
  }
  if (files.overflow())
    return std::unexpected(StorageError::Io);
  day_files_ = files.count();

  // The day's ledger, "upload/ledger/<ledger>/<folder>.log".
  std::array<char, kLedgerRoot.size() + 9 + sizeof(folder) + 4 + 1> path{};
  const auto p = ledger_folder_path(ledger_, w.view(), path);
  if (!p)
    return std::unexpected(StorageError::Io);
  const auto read =
      fs.read_ledger(std::string_view(path.data(), *p), buffers_.ledger);
  if (!read)
    return std::unexpected(read.error());
  // Complete lines only. A torn last line has no newline and is ignored, a
  // bad line is skipped, exactly as LedgerScan does.
  std::size_t kept = 0;
  // Lines with kOpen.
  std::size_t open = 0;
  std::string_view text(buffers_.ledger.data(), *read);
  while (!text.empty()) {
    const auto end = text.find('\n');
    if (end == std::string_view::npos)
      break;
    const auto entry = parse_ledger_line(text.substr(0, end));
    text.remove_prefix(end + 1);
    if (!entry)
      continue;
    if (entry->extent) {
      note_latest(entry->name, *entry->extent);
      if (sink)
        sink->extent(*entry->extent);
    }
    const bool settles = !entry->taken() || entry->extent ||
                         !entry->name.ends_with(sync::kSidecarSuffix);
    const auto flags = static_cast<std::uint8_t>(
        (entry->taken() ? kTaken : 0) | (entry->refused() ? kRefused : 0) |
        (settles ? 0 : kUnread));
    const auto known = buffers_.recorded.first(open > 0 ? kept : 0);
    if (const auto at = std::ranges::find(known, entry->name);
        at != known.end()) {
      std::uint8_t &old =
          buffers_.taken[static_cast<std::size_t>(at - known.begin())];
      if ((old & kOpen) == 0)
        continue;
      if ((old & kRefused) != 0 && !entry->refused() &&
          entry->name.ends_with(sync::kParquetSuffix)) {
        // The Item beside it was not sent and has no extent on its line.
        for (std::size_t i = 0; i < kept; ++i)
          if (buffers_.taken[i] == 0 &&
              stem_of(known[i]) == stem_of(entry->name)) {
            buffers_.taken[i] = kUnread;
            ++open;
          }
      }
      old = static_cast<std::uint8_t>((old & kTaken) | flags);
      open -= (old & kOpen) == 0 ? 1 : 0;
      continue;
    }
    if (kept == buffers_.recorded.size() || kept == buffers_.taken.size())
      return std::unexpected(StorageError::Io);
    buffers_.recorded[kept] = entry->name;
    buffers_.taken[kept++] = flags;
    open += (flags & kOpen) != 0 ? 1 : 0;
  }
  day_lines_ = kept;
  return Loaded{.files = files.count(), .recorded = kept};
}

std::expected<PlanReply, StorageError>
Planner::plan(ArchiveFs &fs, std::string_view own_thing,
              std::uint32_t destination, std::int64_t utc_s, CensusSink *sink,
              bool offer_refused, std::uint32_t wait_from,
              std::string_view first) {
  if (!ledger_known_ || destination != ledger_) {
    // Another destination, so another ledger. Its files are counted and
    // walked from the start (decision 0006, one active target).
    reset();
    ledger_ = destination;
    ledger_known_ = true;
  }
  if (offer_refused && refused_ != 0) {
    reset();
    offering_ = true;
  }
  if (wait_from != wait_from_) {
    // The walk may have passed days whose files waited for another time. It
    // goes back to them, so its counts are all of one time.
    wait_from_ = wait_from;
    cursor_ = std::min(cursor_, held_day_);
    held_day_ = UINT32_MAX;
    held_ = held_by_store_ = 0;
  }
  if (rest_from_ != kNoWait && rest_from_ == wait_from)
    return PlanReply{.queued = queued_, .taken = taken_, .refused = refused_};
  rest_from_ = kNoWait;
  ahead_ = false;
  const bool census = census_;
  if (census && !census_begun_) {
    census_begun_ = true;
    if (sink)
      sink->begin();
  }
  const auto offer =
      [&](const NextObject &next) -> std::expected<PlanReply, StorageError> {
    PlannedObject object;
    if (!object.set(next.name))
      return std::unexpected(StorageError::Io);
    object.bytes = next.bytes;
    object.kind = next.kind;
    object.read_only = next.read_only;
    object.refused = next.refused;
    for (std::size_t i = 0; i < day_files_; ++i)
      if (buffers_.candidates[i].name.data() == next.name.data())
        object.source = buffers_.sources[i];
    return PlanReply{.next = object,
                     .queued = queued_,
                     .taken = taken_,
                     .refused = refused_};
  };
  // The ledger of the day just loaded. During up.retry the refused files that
  // were not asked yet count as ones with no line.
  const auto lines_of = [&](const Loaded &loaded) {
    return DayLedger(buffers_.recorded.first(loaded.recorded),
                     buffers_.taken.first(loaded.recorded),
                     offering_ ? std::optional(std::string_view(offered_.data(),
                                                                offered_size_))
                               : std::nullopt);
  };
  if (const auto day = census ? std::nullopt : day_of(first)) {
    const auto loaded = load_day(fs, own_thing, *day, nullptr);
    if (!loaded)
      return std::unexpected(loaded.error());
    const auto files = buffers_.candidates.first(loaded->files);
    const auto at = std::ranges::find(files, first, &Candidate::name);
    if (at != files.end()) {
      // The rules of every other file, so an Item goes only after its Parquet
      // and the store can want both later. The slot in use does not count, the
      // file went out before.
      const auto next = plan_next(
          lines_of(*loaded),
          files.subspan(static_cast<std::size_t>(at - files.begin()), 1),
          {.own_thing = own_thing, .wait_from = wait_from});
      if (next && !next->read_only) {
        ahead_ = true;
        return offer(*next);
      }
    }
  }
  const std::uint32_t from = census ? census_from_ : cursor_;
  const auto day = next_day(fs, own_thing, from);
  if (!day)
    return std::unexpected(day.error());
  if (!*day) {
    if (census) {
      // The census is complete. The upload walk starts from the beginning,
      // the days with nothing pending pass quickly.
      census_ = false;
      queued_ = census_count_;
      taken_ = census_taken_;
      refused_ = census_refused_;
      cursor_ = 0;
      if (sink)
        sink->end();
      return PlanReply{.queued = queued_,
                       .taken = taken_,
                       .refused = refused_,
                       .more = true};
    }
    // Every day is done, but for the files that wait, whose day the next walk
    // starts at. Files the rules never upload no longer count.
    cursor_ = held_day_;
    queued_ = held_;
    if (held_ > 0 && held_ == held_by_store_)
      rest_from_ = wait_from;
    held_day_ = UINT32_MAX;
    held_ = held_by_store_ = 0;
    return PlanReply{.queued = queued_, .taken = taken_, .refused = refused_};
  }
  const Day d = **day;
  const auto loaded = load_day(fs, own_thing, d, census ? sink : nullptr);
  if (!loaded)
    return std::unexpected(loaded.error());
  const DayLedger ledger = lines_of(*loaded);
  const auto candidates =
      std::span<const Candidate>(buffers_.candidates.data(), loaded->files);
  const PlanInputs in{.own_thing = own_thing,
                      .collection_due = false,
                      .utc_s = utc_s,
                      .wait_from = wait_from};

  if (census) {
    // Count by planning as if each object were put. A Parquet counts, and
    // so does its sidecar, which the next round would offer.
    const std::uint32_t pending =
        count_pending(ledger, candidates, own_thing, std::nullopt);
    if (d.order() >= census_taken_from_) {
      for (const Candidate &c : candidates) {
        census_taken_ += ledger.taken(c.name) ? 1 : 0;
        census_refused_ += ledger.refused(c.name) ? 1 : 0;
      }
      census_taken_from_ = d.order() + 1;
    }
    census_count_ = std::min<std::uint64_t>(
        std::uint64_t{census_count_} + pending, UINT32_MAX - 1);
    census_from_ = d.order() + 1;
    return PlanReply{.more = true};
  }

  const auto next = plan_next(ledger, candidates, in);
  if (!next) {
    const auto held =
        count_pending(ledger, candidates, own_thing,
                      Hold{.utc_s = utc_s, .wait_from = wait_from});
    if (held > 0) {
      held_day_ = std::min(held_day_, d.order());
      held_ += held;
      if (wait_from != kNoWait)
        held_by_store_ += count_pending(ledger, candidates, own_thing,
                                        Hold{.wait_from = wait_from});
    }
    cursor_ = d.order() + 1;
    return PlanReply{
        .queued = queued_, .taken = taken_, .refused = refused_, .more = true};
  }
  cursor_ = d.order();
  return offer(*next);
}

} // namespace opensensor::upload
