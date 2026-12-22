#pragma once

// LIST_SINCE policy (docs/shared/ble-sync-protocol.md "LIST_SINCE"). Pure and
// allocation free, so host tests run it on a real directory tree. The logger
// supplies the clock and the IO. It walks the year=, month= and day= folders of
// one Thing and nothing else, since every file name comes from its time
// (decision record 0007).

#include "archive_sync.h"
#include "os_logger_directory.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <sys/stat.h>

namespace opensensor::logger::list_since {

// The cursor has a boot id and a sequence for files without a time. No such
// file is stored any more (decision record 0005), so a reply always carries a
// zero boot id and this value, and a request's are not read.
inline constexpr std::uint64_t kSeqDone = UINT64_MAX;

// How a stored value was read, for CopyCountStore.
enum class Load : std::uint8_t { Found, Missing, Failed };

// Days since 1970-01-01 of a civil date (proleptic Gregorian).
constexpr std::int64_t days_from_civil(std::int64_t year, unsigned month,
                                       unsigned day) {
  year -= month <= 2;
  const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
  const auto year_of_era = static_cast<unsigned>(year - era * 400);
  const unsigned day_of_year =
      (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  const unsigned day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + static_cast<std::int64_t>(day_of_era) - 719468;
}

// YYYYMMDD of a day count. 0 for a year outside 1..9999.
constexpr std::uint32_t civil_day(std::int64_t days) {
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const auto day_of_era = static_cast<unsigned>(days - era * 146097);
  const unsigned year_of_era = (day_of_era - day_of_era / 1460 +
                                day_of_era / 36524 - day_of_era / 146096) /
                               365;
  const unsigned day_of_year =
      day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const unsigned shifted = (5 * day_of_year + 2) / 153;
  const unsigned day = day_of_year - (153 * shifted + 2) / 5 + 1;
  const unsigned month = shifted < 10 ? shifted + 3 : shifted - 9;
  const std::int64_t year =
      static_cast<std::int64_t>(year_of_era) + era * 400 + (month <= 2);
  if (year < 1 || year > 9999)
    return 0;
  return static_cast<std::uint32_t>(year) * 10000 + month * 100 + day;
}

// The UTC day before the one holding `utc_ms`.
constexpr std::uint32_t day_before(std::int64_t utc_ms) {
  constexpr std::int64_t kDayMs = 86400000;
  const std::int64_t days =
      utc_ms >= 0 ? utc_ms / kDayMs : -((-utc_ms + kDayMs - 1) / kDayMs);
  return civil_day(days - 1);
}

// YYYYMMDD of the day= folder a dated file of `utc_us` lands in.
constexpr std::uint32_t day_of_utc_us(std::int64_t utc_us) {
  constexpr std::int64_t kDayUs = 86400000000LL;
  const std::int64_t days =
      utc_us >= 0 ? utc_us / kDayUs : -((-utc_us + kDayUs - 1) / kDayUs);
  return civil_day(days);
}

// The smaller of two days where 0 means unknown.
constexpr std::uint32_t min_known(std::uint32_t a, std::uint32_t b) {
  if (!a)
    return b;
  if (!b)
    return a;
  return a < b ? a : b;
}

// A floor the request may carry back. Only lowering a floor is safe, so a
// day before 2020 becomes 0 (no floor) and one after 2100 becomes its end.
constexpr std::uint32_t cursor_day(std::uint32_t day) {
  if (day < 20200101)
    return 0;
  if (day > 21001231)
    return 21001231;
  return day;
}

namespace detail {
// Parses `digits` decimal digits at text, then requires `end` ('/' or '\0').
constexpr bool number(const char *&text, unsigned digits, std::uint32_t &out) {
  out = 0;
  for (unsigned i = 0; i < digits; ++i, ++text) {
    if (*text < '0' || *text > '9')
      return false;
    out = out * 10 + static_cast<std::uint32_t>(*text - '0');
  }
  return *text == '\0' || *text == '/';
}
constexpr bool starts(const char *text, const char *prefix) {
  while (*prefix)
    if (*text++ != *prefix++)
      return false;
  return true;
}
} // namespace detail

// Whether the walk, started at "thing=<id>", enters `relative` (relative to
// the archive root). Only a year=, month= or day= folder in its place, and
// only when it can hold a day at or after `floor`. No other folder holds a
// finished file. floor 0 enters every dated folder.
constexpr bool enter_dated(const char *relative, std::uint32_t floor) {
  const char *rest = relative;
  while (*rest && *rest != '/')
    ++rest;
  if (*rest != '/')
    return true;
  ++rest;
  std::uint32_t year, month, day;
  if (!detail::starts(rest, "year="))
    return false;
  rest += 5;
  if (!detail::number(rest, 4, year))
    return false;
  if (!*rest++)
    return year >= floor / 10000;
  if (!detail::starts(rest, "month="))
    return false;
  rest += 6;
  if (!detail::number(rest, 2, month))
    return false;
  if (!*rest++)
    return year * 100 + month >= floor / 100;
  if (!detail::starts(rest, "day="))
    return false;
  rest += 4;
  if (!detail::number(rest, 2, day) || *rest != '\0')
    return false;
  return year * 10000 + month * 100 + day >= floor;
}

// What the logger knows when a LIST_SINCE starts.
struct Inputs {
  ossync::ListCursor cursor;
  // FAT volume serial of this mount, 0 when unknown.
  std::uint32_t mount_epoch = 0;
  // UTC day before today, 0 without UTC.
  std::uint32_t yesterday = 0;
  // Lowest day= folder this boot created a dated file in, 0 for none.
  std::uint32_t lowest_dated = 0;
  // Walk what plain LIST walks even for a matching cursor, while the flash
  // fallback root holds files the incremental walk never reads (decision
  // record 0004, list_merge::since_needs_full).
  bool force_full = false;
  // False while the card cannot be walked and the full walk reads the flash
  // root only. The cursor then carries epoch 0, so the card coming back with
  // the same epoch never takes it as current.
  bool card_listable = true;
};

// The epoch after a copy back moved files onto the card. Every cursor of the
// old epoch then gets the full listing, since a copied file may sit behind
// it. It skips 0, which means unknown, and 0 stays 0.
[[nodiscard]] constexpr std::uint32_t next_epoch(std::uint32_t epoch) {
  if (epoch == 0)
    return 0;
  return epoch == UINT32_MAX ? 1 : epoch + 1;
}

// The volume serial moved on by `bumps` copies, as next_epoch() applied that
// many times. A mount reads the serial and the worker shifts it by the
// stored count of files copied back (CopyCounter), so a cursor from before a
// copy stays stale across remounts and reboots.
[[nodiscard]] constexpr std::uint32_t shifted_epoch(std::uint32_t serial,
                                                    std::uint32_t bumps) {
  if (serial == 0)
    return 0;
  // The nonzero epochs form a cycle of UINT32_MAX values.
  const std::uint64_t index =
      (std::uint64_t{serial} - 1 + bumps) % std::uint64_t{UINT32_MAX};
  return static_cast<std::uint32_t>(index + 1);
}

// Copies one store write covers. A drain of the 16 MB boards' flash is about
// 150 files, so it writes the key about ten times.
inline constexpr std::uint32_t kCopyCountBlock = 16;

// Where the count of files copied back lives (NVS `osflash/copies`). load
// is Missing before the first copy of the board's life. save writes and
// commits the value.
struct CopyCountStore {
  void *context = nullptr;
  Load (*load)(void *, std::uint32_t &count) = nullptr;
  bool (*save)(void *, std::uint32_t count) = nullptr;
};

// The count of files copied back from flash over the life of the board. The
// mount epoch is the volume serial shifted by it. The store always holds a
// value above every count a boot used, written a block ahead before a copy,
// so a reset never brings back an epoch that a cursor from before a copy
// carries. Never erased, and it never goes down.
class CopyCounter {
public:
  // The epoch of a volume serial, 0 (unknown) while the count cannot be read.
  [[nodiscard]] std::uint32_t epoch(const CopyCountStore &store,
                                    std::uint32_t serial) {
    return load(store) ? shifted_epoch(serial, count_) : 0;
  }
  // Call before each copy moves a file. False when the count cannot be read
  // or the next block cannot be stored, and the copy then waits, so no file
  // moves without a count a reset cannot lose.
  [[nodiscard]] bool reserve(const CopyCountStore &store) {
    if (!load(store))
      return false;
    if (count_ < stored_)
      return true;
    if (count_ > UINT32_MAX - kCopyCountBlock)
      return false; // never reached, about 4e9 copies
    const std::uint32_t next = count_ + kCopyCountBlock;
    if (!store.save(store.context, next))
      return false;
    stored_ = next;
    return true;
  }
  // A copy moved a file, after reserve() returned true for it.
  void copied() {
    if (count_ < stored_)
      ++count_;
  }
  std::uint32_t count() const { return count_; }

private:
  bool load(const CopyCountStore &store) {
    if (loaded_)
      return true;
    std::uint32_t stored = 0;
    switch (store.load(store.context, stored)) {
    case Load::Missing:
      stored = 0;
      break;
    case Load::Found:
      break;
    case Load::Failed:
      return false;
    }
    count_ = stored_ = stored;
    loaded_ = true;
    return true;
  }

  std::uint32_t count_ = 0;
  std::uint32_t stored_ = 0;
  bool loaded_ = false;
};

struct Plan {
  // Walk what plain LIST walks. The cursor did not match this mount.
  bool full = false;
  // The walk's lowest day, 0 for none.
  std::uint32_t floor = 0;
  ossync::ListSinceResult result;
};

constexpr Plan plan(const Inputs &in) {
  Plan out;
  out.full = in.force_full || !in.card_listable || !in.mount_epoch ||
             in.cursor.mount_epoch != in.mount_epoch;
  const std::uint32_t request_day = out.full ? 0 : in.cursor.day;
  const std::uint32_t floor =
      request_day
          ? min_known(request_day, min_known(in.yesterday, in.lowest_dated))
          : 0;
  out.floor = floor;
  auto &next = out.result.next;
  next.mount_epoch = in.card_listable ? in.mount_epoch : 0;
  next.day = cursor_day(in.yesterday ? min_known(in.yesterday, in.lowest_dated)
                                     : floor);
  next.boot = {};
  next.seq = kSeqDone;
  if (out.full)
    out.result.flags = ossync::kListSinceFull;
  return out;
}

// What this boot wrote that the next LIST_SINCE must know. RAM only, so a
// clock moved back across a reboot is caught by the periodic audit. The
// logger calls dated() before it creates a file and inputs() when a LIST_SINCE
// starts.
class Tracker {
public:
  constexpr void dated(unsigned year, unsigned month, unsigned day) {
    lowest_dated_ =
        min_known(lowest_dated_,
                  static_cast<std::uint32_t>(year) * 10000 + month * 100 + day);
  }
  Inputs inputs(const ossync::ListCursor &cursor, std::uint32_t mount_epoch,
                std::uint32_t yesterday) const {
    Inputs in;
    in.cursor = cursor;
    in.mount_epoch = mount_epoch;
    in.yesterday = yesterday;
    in.lowest_dated = lowest_dated_;
    return in;
  }
  constexpr std::uint32_t lowest_dated() const { return lowest_dated_; }

private:
  std::uint32_t lowest_dated_ = 0;
};

// The incremental LIST_SINCE walk of one thing: its dated folders at or above
// the floor. Same step contract as DirectoryWalk. visit(name, info) sees every
// file in them, with name relative to the archive root, exactly as plain LIST
// names it.
template <class IO> class IncrementalWalk {
public:
  using Walk = opensensor::logger::detail::DirectoryWalk<IO>;
  using Status = typename Walk::Status;

  // `root` must outlive the walk. A missing thing folder is an empty one.
  bool begin(IO &io, const char *root, const char *thing, const Plan &chosen) {
    cancel();
    floor_ = chosen.floor;
    char relative[48];
    const int length =
        std::snprintf(relative, sizeof(relative), "thing=%s", thing);
    if (length < 0 || static_cast<std::size_t>(length) >= sizeof(relative)) {
      errno = ENAMETOOLONG;
      return false;
    }
    return walk_.begin(io, root, relative, 1) || errno == ENOENT;
  }

  template <class Visitor> Status step(unsigned budget, Visitor &visit) {
    auto enter = [this](const char *relative) {
      return enter_dated(relative, floor_);
    };
    return walk_.step(budget, visit, enter);
  }

  void cancel() { walk_.cancel(); }

private:
  Walk walk_;
  std::uint32_t floor_ = 0;
};

} // namespace opensensor::logger::list_since
