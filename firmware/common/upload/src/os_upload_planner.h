#pragma once

// The storage worker side of the upload plan (#144, decision 0006 "Storage
// worker handoff"). Pure, so the host test drives it over an in memory
// archive. The worker implements ArchiveFs over FatFs and runs one plan()
// per upload-plan job.
//
// The walk goes one UTC day at a time through the own Thing's
// "thing=<id>/year=YYYY/month=MM/day=DD/" folders, on the card and on the
// flash fallback root (decision 0004) as one archive. A name on both roots is
// planned from the card, the origin. Each job opens one folder or file at a
// time, at most nine in all, and reads one day's ledger file
// (ledger_day_path), so a job stays bounded however large the card is.
//
// After a reset (boot, card mount) the first walk is a census. It counts the
// Parquet files and File Items still pending, day by day, and returns no
// object, so page 11 `queued` has a value once the walk ends. It also counts
// the names the ledger holds as `taken` (0007) and as `refused` (#340). The
// File Item of such a name is offered to be read and not to be put, and it is
// in no count. Then the upload walk starts at the oldest day with something
// pending and moves on only when that day is done. A file finalized or copied
// back lowers the cursor to its day again. Files of the slot in use wait
// (0007), and so do the files a store takes only later. The walk passes them,
// keeps them in `queued` and comes back to their day after its end. When only
// the store holds them it comes back after a change, and not on each call.

#include "os_upload_engine.h"
#include "os_upload_extent.h"
#include "os_upload_policy.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

// Files of one day on both roots. A day with more is refused (io), see
// upload/AGENTS.md. A day of 96 slots holds about 192, a File Item each.
inline constexpr std::size_t kMaxDayFiles = 512;
// Full archive names of one day, one after another.
inline constexpr std::size_t kDayNameBytes = 64 * 1024;
// One day's ledger file. A line per recorded file of the day, each at most
// kLedgerLineMax, so the largest day the planner admits always reads (#281). A
// refused file that went up later and its Item have more than one (#340). These
// fit too, as real names are far shorter than the 384 bytes a line allows for.
inline constexpr std::size_t kDayLedgerBytes = kMaxDayFiles * kLedgerLineMax;
// The years a walk can see, 2000 to 2127.
inline constexpr int kFirstYear = 2000;
inline constexpr int kYears = 128;

struct DirEntry {
  std::string_view name;
  bool directory = false;
  std::uint64_t bytes = 0;
};

class EntrySink {
public:
  virtual void entry(const DirEntry &e) = 0;

protected:
  ~EntrySink() = default;
};

class ArchiveFs {
public:
  // Lists the folder `relative` (no leading or trailing '/') under the
  // archive root of `source`. A missing folder or a missing root lists
  // nothing and is not an error.
  [[nodiscard]] virtual std::expected<void, StorageError>
  list(Source source, std::string_view relative, EntrySink &sink) = 0;
  // Reads the card file `path` (a ledger_day_path) into `out`. A missing
  // file reads 0 bytes. A file longer than `out` is an error.
  [[nodiscard]] virtual std::expected<std::size_t, StorageError>
  read_ledger(std::string_view path, std::span<char> out) = 0;
  // Up to `out.size()` bytes of the archive file `name` from `offset`, 0 at its
  // end. Gone when `source` does not hold it.
  [[nodiscard]] virtual std::expected<std::size_t, StorageError>
  read(Source source, std::string_view name, std::uint64_t offset,
       std::span<std::uint8_t> out) = 0;

protected:
  ~ArchiveFs() = default;
};

// Sees each File Item extent the census finds in the ledger, so the worker
// can rebuild the extent summary of a ledger it has no summary for (#144).
// begin() comes before the first day of a census and end() after the last.
// A census that starts again calls begin() again. A day walked twice folds
// its extents twice, which changes no union.
class CensusSink {
public:
  virtual void begin() = 0;
  virtual void extent(const ItemExtent &extent) = 0;
  virtual void end() = 0;

protected:
  ~CensusSink() = default;
};

// Caller owned memory, PSRAM on the device.
struct PlannerBuffers {
  std::span<Candidate> candidates;
  std::span<Source> sources;
  std::span<char> names;
  std::span<char> ledger;
  std::span<std::string_view> recorded;
  // Flags beside each `recorded` name, if its line says `taken` or `refused`
  // and if its Item is still to be read.
  std::span<std::uint8_t> taken;
};

class Planner {
public:
  explicit Planner(const PlannerBuffers &buffers) : buffers_(buffers) {}

  // `destination` is the target's ledger_id(). A new one starts a new census
  // against its own ledger files. Files of the slot of `utc_s` wait. `sink`
  // may be null. With `offer_refused` a person asked (up.retry) to offer every
  // refused file once more, oldest first, for a store whose rules changed
  // (#340). Without a refused file it does nothing. Else it starts a new census
  // that counts these files as pending, so `refused` starts at 0 and grows with
  // each one the store refuses again. Each file has it once, a reset ends
  // it, and it never starts by itself. Only a remembered PUT that is refused
  // before its turn is offered again in its turn, and counts then. Files from
  // the order() `wait_from` on wait too, until a call has another one. `first`
  // is the remembered PUT, empty for none. Once the census is over it goes
  // before every older file, so the engine never has to remember a second one.
  [[nodiscard]] std::expected<PlanReply, StorageError>
  plan(ArchiveFs &fs, std::string_view own_thing, std::uint32_t destination,
       std::int64_t utc_s, CensusSink *sink = nullptr,
       bool offer_refused = false, std::uint32_t wait_from = kNoWait,
       std::string_view first = {});

  // A new card mount or a boot. Starts a new census.
  void reset();
  // `name` was finalized on either root, or copied back to the card.
  // `new_objects` adds to `queued` once it is known, 2 for a Parquet with
  // its File Item, 0 for a copy back.
  void changed(std::string_view name, std::uint32_t new_objects);
  // The ledger of the day that was planned last has a `refused` line for `name`
  // that no later line replaced. A second refusal then needs no line.
  [[nodiscard]] bool has_refused_line(std::string_view name) const;
  // One more line is in the ledger. A `taken` or `refused` Parquet takes its
  // File Item out of `queued` with it, so an `unsent` Item changes no count.
  void recorded(const LedgerEntry &entry);

  [[nodiscard]] std::uint32_t queued() const { return queued_; }
  [[nodiscard]] std::uint32_t taken() const { return taken_; }
  [[nodiscard]] std::uint32_t refused() const { return refused_; }

  // The File Item of the latest uploaded file of this destination, by the
  // PROFILE.md rule, the latest window start, then the latest end, then the
  // greater name. Known once the census is over. Empty before, and while the
  // ledger on the card holds no Item with an extent.
  [[nodiscard]] std::string_view latest_item() const {
    return {latest_.data(), latest_size_};
  }
  // The mobility latest_item() names, read from the card or the flash fallback
  // root, so the Collection says what its latest file says and not what the
  // setting is now. Empty when there is no such Item, or it is on neither root
  // or cannot be read. Uses the ledger buffer, whose bytes only plan() needs.
  [[nodiscard]] std::optional<ItemMobility> latest_mobility(ArchiveFs &fs);

private:
  struct Day {
    int year = 0;
    int month = 0;
    int day = 0;
    [[nodiscard]] std::uint32_t order() const {
      return (static_cast<std::uint32_t>(year) << 9) |
             (static_cast<std::uint32_t>(month) << 5) |
             static_cast<std::uint32_t>(day);
    }
  };
  struct Loaded {
    std::size_t files = 0;
    std::size_t recorded = 0;
  };

  // The day folder of a Parquet or Item name.
  [[nodiscard]] static std::optional<Day> day_of(std::string_view name);
  [[nodiscard]] static std::expected<std::optional<Day>, StorageError>
  next_day(ArchiveFs &fs, std::string_view thing, std::uint32_t from);
  [[nodiscard]] std::expected<Loaded, StorageError>
  load_day(ArchiveFs &fs, std::string_view thing, const Day &day,
           CensusSink *sink);

  // What holds files back, for file_waits().
  struct Hold {
    std::int64_t utc_s = 0;
    std::uint32_t wait_from = kNoWait;
  };
  // The objects of the loaded day the ledger leaves to upload. With `hold` only
  // those that wait for it.
  [[nodiscard]] static std::uint32_t
  count_pending(const LedgerView &ledger, std::span<const Candidate> candidates,
                std::string_view thing, std::optional<Hold> hold);

  // One Item with an extent is in the ledger.
  void note_latest(std::string_view item, const ItemExtent &extent);

  PlannerBuffers buffers_;
  std::uint32_t ledger_ = 0;
  bool ledger_known_ = false;
  bool census_ = true;
  bool census_begun_ = false;
  std::uint32_t census_from_ = 0;
  std::uint32_t census_count_ = 0;
  std::uint32_t cursor_ = 0;
  std::uint32_t queued_ = kQueuedUnknown;
  std::uint32_t census_taken_ = 0;
  std::uint32_t census_refused_ = 0;
  // The first day whose `taken` and `refused` names this census has not
  // counted. A day it goes back to counts them once.
  std::uint32_t census_taken_from_ = 0;
  std::uint32_t taken_ = kQueuedUnknown;
  std::uint32_t refused_ = kQueuedUnknown;
  // The files and ledger names of the last day load_day read, still in the
  // buffers.
  std::size_t day_files_ = 0;
  std::size_t day_lines_ = 0;
  // A person asked for one more offer, and every refused file up to this name
  // had it. The name is without its suffix, since an Item shares the place of
  // its Parquet.
  bool offering_ = false;
  std::array<char, kMaxArchiveName> offered_{};
  std::size_t offered_size_ = 0;
  // The last plan() gave the remembered PUT, maybe before its turn.
  bool ahead_ = false;
  // The first day this walk passed with files that wait, how many objects
  // those are and how many of them the store holds.
  std::uint32_t held_day_ = UINT32_MAX;
  std::uint32_t held_ = 0;
  std::uint32_t held_by_store_ = 0;
  // `wait_from` of the last plan().
  std::uint32_t wait_from_ = kNoWait;
  // A walk ended and only the store holds files, from this order() on. Nothing
  // is pending until the store takes them or a file changes, so plan() opens no
  // folder. kNoWait when that is not so.
  std::uint32_t rest_from_ = kNoWait;
  // latest_item() and what it is compared by.
  std::array<char, kMaxArchiveName> latest_{};
  std::size_t latest_size_ = 0;
  std::uint32_t latest_order_ = 0;
  std::int64_t latest_end_us_ = 0;
};

} // namespace opensensor::upload
