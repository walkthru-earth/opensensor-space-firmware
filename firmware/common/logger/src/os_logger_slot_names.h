#pragma once

#include "data_file_name.h"
#include "os_crc32.h"
#include "os_logger_paths.h"
#include "sync_codec.h"
#include "utc_clock.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

// Which slot name a telemetry file gets (decision record 0007).
//
// The card cannot tell which names are used, because the owner can swap it.
// So the board keeps one record of used names in NVS, bound to the Thing id.
// A name is given to a file only after the record that holds it was saved, so
// a cut can skip a number and never repeat one. Whenever the board cannot
// prove that a name is free the file gets its boot name, which is always
// unique.
//
// Pure and allocation free. The NVS calls and the file system are behind the
// Store and IO parameters, so the host test runs this same code with cuts,
// failed saves, card swaps and clock jumps.
namespace oslogger::slot_names {

namespace data_name = opensensor::data_name;

// UTC seconds / 900. A u32 lasts far past the year 2100 the clock accepts.
using Slot = std::uint32_t;
[[nodiscard]] constexpr Slot slot_of(std::int64_t utc_seconds) {
  return utc_seconds <= 0
             ? 0
             : static_cast<Slot>(utc_seconds / data_name::kSlotSeconds);
}

inline constexpr std::size_t kMaxRuns = 8;
inline constexpr std::size_t kMaxCounts = 32;
inline constexpr std::size_t kThingBytes = 16;
using ThingBytes = std::array<std::uint8_t, kThingBytes>;

// NVS blob `slots` in namespace `parquet`, little endian: version, run count,
// entry count, 0, the 16 bytes of the Thing id, the floor, 8 runs of two u32,
// 32 slots as u32, their 32 numbers as u8, and a CRC-32 of all before it.
inline constexpr char kKey[] = "slots";
inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kBlobBytes =
    4 + kThingBytes + 4 + kMaxRuns * 8 + kMaxCounts * 5 + 4;
static_assert(kBlobBytes == 252);

// The 16 bytes of a Thing id text. The caller checked it with
// thing_id::valid().
[[nodiscard]] constexpr ThingBytes thing_bytes(std::string_view text) {
  ThingBytes out{};
  std::size_t used = 0;
  for (const char c : text) {
    if (c == '-' || used == 2 * out.size())
      continue;
    const auto digit =
        static_cast<std::uint8_t>(c <= '9' ? c - '0' : c - 'a' + 10);
    out[used / 2] = static_cast<std::uint8_t>((out[used / 2] << 4) | digit);
    ++used;
  }
  return out;
}

// The used names. A slot in no run has no file. A slot in `counts` has files
// up to its number. Any other slot in a run has at most one file when it is
// after the floor, and an unknown number of files otherwise.
class Record {
public:
  struct Run {
    Slot first = 0;
    Slot last = 0;
  };
  struct Count {
    Slot slot = 0;
    std::uint8_t number = 0;
  };

  // What a board without a record starts from: every slot up to `top` may
  // have any number of files.
  [[nodiscard]] static constexpr Record used_up_to(Slot top) {
    Record out;
    out.runs_[0] = {.first = 0, .last = top};
    out.run_count_ = 1;
    out.floor_ = top;
    return out;
  }

  // The number of the next file of `slot`, 1 for data_HHMM. nullopt when no
  // slot name is proven free, so the file takes its boot name.
  [[nodiscard]] constexpr std::optional<std::uint8_t> next(Slot slot) const {
    for (const auto &count : counts())
      if (count.slot == slot) {
        if (count.number >= data_name::kMaxNumber)
          return std::nullopt;
        return static_cast<std::uint8_t>(count.number + 1);
      }
    if (!used(slot))
      return 1;
    if (floor_ && slot <= *floor_)
      return std::nullopt;
    return 2;
  }

  // Marks data_HHMM with this number as used, and with it every lower one.
  constexpr void add(Slot slot, std::uint8_t number) {
    if (number > 1)
      add_count(slot, number);
    add_run(slot);
  }

  [[nodiscard]] constexpr bool used(Slot slot) const {
    return std::ranges::any_of(runs(), [slot](const Run &run) {
      return run.first <= slot && slot <= run.last;
    });
  }
  [[nodiscard]] constexpr std::span<const Run> runs() const {
    return std::span(runs_).first(run_count_);
  }
  [[nodiscard]] constexpr std::span<const Count> counts() const {
    return std::span(counts_).first(count_count_);
  }
  [[nodiscard]] constexpr std::optional<Slot> floor() const { return floor_; }

  void encode(const ThingBytes &thing,
              std::span<std::uint8_t, kBlobBytes> blob) const {
    using opensensor::sync::put_u32;
    std::ranges::fill(blob, std::uint8_t{0});
    blob[0] = kVersion;
    blob[1] = static_cast<std::uint8_t>(run_count_);
    blob[2] = static_cast<std::uint8_t>(count_count_);
    blob[3] = floor_ ? 1 : 0;
    std::ranges::copy(thing, blob.begin() + 4);
    put_u32(blob.data() + kFloorAt, floor_.value_or(0));
    for (std::size_t i = 0; i < run_count_; ++i) {
      put_u32(blob.data() + kRunsAt + 8 * i, runs_[i].first);
      put_u32(blob.data() + kRunsAt + 8 * i + 4, runs_[i].last);
    }
    for (std::size_t i = 0; i < count_count_; ++i) {
      put_u32(blob.data() + kSlotsAt + 4 * i, counts_[i].slot);
      blob[kNumbersAt + i] = counts_[i].number;
    }
    put_u32(blob.data() + kCrcAt,
            opensensor::crc::crc32({blob.data(), kCrcAt}));
  }

  // nullopt for a blob of another size, version or Thing, a wrong CRC and
  // any content add() cannot produce. All of these count as damaged.
  [[nodiscard]] static std::optional<Record>
  decode(const ThingBytes &thing, std::span<const std::uint8_t> blob) {
    using opensensor::sync::get_u32;
    if (blob.size() != kBlobBytes || blob[0] != kVersion ||
        blob[1] > kMaxRuns || blob[2] > kMaxCounts || blob[3] > 1 ||
        get_u32(blob.data() + kCrcAt) !=
            opensensor::crc::crc32({blob.data(), kCrcAt}) ||
        !std::ranges::equal(thing, blob.subspan(4, kThingBytes)))
      return std::nullopt;
    Record out;
    out.run_count_ = blob[1];
    out.count_count_ = blob[2];
    if (blob[3])
      out.floor_ = get_u32(blob.data() + kFloorAt);
    for (std::size_t i = 0; i < out.run_count_; ++i) {
      out.runs_[i] = {.first = get_u32(blob.data() + kRunsAt + 8 * i),
                      .last = get_u32(blob.data() + kRunsAt + 8 * i + 4)};
      if (out.runs_[i].first > out.runs_[i].last ||
          (i != 0 && out.runs_[i].first <= out.runs_[i - 1].last))
        return std::nullopt;
    }
    for (std::size_t i = 0; i < out.count_count_; ++i) {
      out.counts_[i] = {.slot = get_u32(blob.data() + kSlotsAt + 4 * i),
                        .number = blob[kNumbersAt + i]};
      if (out.counts_[i].number < 2 ||
          out.counts_[i].number > data_name::kMaxNumber ||
          !out.used(out.counts_[i].slot))
        return std::nullopt;
    }
    return out;
  }

private:
  static constexpr std::size_t kFloorAt = 4 + kThingBytes;
  static constexpr std::size_t kRunsAt = kFloorAt + 4;
  static constexpr std::size_t kSlotsAt = kRunsAt + kMaxRuns * 8;
  static constexpr std::size_t kNumbersAt = kSlotsAt + kMaxCounts * 4;
  static constexpr std::size_t kCrcAt = kNumbersAt + kMaxCounts;
  static_assert(kCrcAt + 4 == kBlobBytes);

  constexpr void add_count(Slot slot, std::uint8_t number) {
    const auto used = std::span(counts_).first(count_count_);
    if (const auto found = std::ranges::find(used, slot, &Count::slot);
        found != used.end()) {
      found->number = std::max(found->number, number);
      return;
    }
    if (count_count_ < kMaxCounts) {
      counts_[count_count_++] = {.slot = slot, .number = number};
      return;
    }
    // Full. Drop the smallest number, the oldest slot first, and never the
    // slot in use, which is the new entry. The floor then says that the
    // number of the dropped slot is unknown.
    const auto drop =
        std::ranges::min_element(used, [](const Count &a, const Count &b) {
          return a.number != b.number ? a.number < b.number : a.slot < b.slot;
        });
    floor_ = std::max(floor_.value_or(0), drop->slot);
    *drop = {.slot = slot, .number = number};
  }

  constexpr void add_run(Slot slot) {
    if (used(slot))
      return;
    // Runs stay sorted. `at` is the first run after the slot.
    std::size_t at = 0;
    while (at < run_count_ && runs_[at].last < slot)
      ++at;
    const bool joins_before = at > 0 && runs_[at - 1].last + 1 == slot;
    const bool joins_after = at < run_count_ && runs_[at].first == slot + 1;
    if (joins_before) {
      runs_[at - 1].last = slot;
      if (joins_after)
        join(at - 1);
      return;
    }
    if (joins_after) {
      runs_[at].first = slot;
      return;
    }
    // One place more than kMaxRuns, so the new run can take part in the join.
    for (std::size_t i = run_count_; i > at; --i)
      runs_[i] = runs_[i - 1];
    runs_[at] = {.first = slot, .last = slot};
    ++run_count_;
    if (run_count_ <= kMaxRuns)
      return;
    // Full. Join the two nearest. The slots between them were never used and
    // now count as used, which can only skip a name.
    std::size_t nearest = 0;
    for (std::size_t i = 1; i + 1 < run_count_; ++i)
      if (gap(i) < gap(nearest))
        nearest = i;
    join(nearest);
  }
  [[nodiscard]] constexpr Slot gap(std::size_t i) const {
    return runs_[i + 1].first - runs_[i].last;
  }
  // Joins run i and i + 1.
  constexpr void join(std::size_t i) {
    runs_[i].last = runs_[i + 1].last;
    for (std::size_t j = i + 1; j + 1 < run_count_; ++j)
      runs_[j] = runs_[j + 1];
    --run_count_;
  }

  std::array<Run, kMaxRuns + 1> runs_{};
  std::array<Count, kMaxCounts> counts_{};
  std::size_t run_count_ = 0;
  std::size_t count_count_ = 0;
  std::optional<Slot> floor_;
};

// Where the record lives. load fills `blob` and its stored `length`, false
// when there is none or it cannot be read. save writes and commits it all.
struct Store {
  void *context = nullptr;
  bool (*load)(void *, std::span<std::uint8_t, kBlobBytes> blob,
               std::size_t &length) = nullptr;
  bool (*save)(void *, std::span<const std::uint8_t, kBlobBytes>) = nullptr;
};

// How begin() found the record. Damaged waits for restore().
enum class [[nodiscard]] Found : std::uint8_t { Loaded, New, Damaged };
[[nodiscard]] constexpr const char *found_name(Found found) {
  switch (found) {
  case Found::Loaded:
    return "loaded";
  case Found::New:
    return "new";
  case Found::Damaged:
    return "damaged";
  }
  return "unknown";
}

// What is known about a name on the card and in flash.
enum class [[nodiscard]] NameState : std::uint8_t { Free, Taken, Unknown };

// The RAM copy of the record for this boot. It changes only after a save
// worked, so a name it does not hold was never given to a file. About 1 KiB,
// so it lives in the PSRAM writer state and never on a stack.
class Keeper {
public:
  // Loads the record of this Thing. A missing record is damaged unless the
  // Thing id was made in this same boot, because NVS erases a damaged entry
  // and then answers not found. A new Thing saves its empty record at once,
  // so a restart before its first file does not look like a loss.
  Found begin(const Store &store, std::string_view thing, bool new_thing) {
    thing_ = thing_bytes(thing);
    record_ = Record{};
    damaged_ = false;
    if (new_thing) {
      (void)save(store, record_);
      return Found::New;
    }
    std::size_t length = 0;
    if (store.load(store.context, blob_, length) && length == blob_.size())
      if (const auto loaded = Record::decode(thing_, blob_); loaded) {
        record_ = *loaded;
        return Found::Loaded;
      }
    damaged_ = true;
    return Found::Damaged;
  }

  // True until restore(). No slot name is given while it is.
  [[nodiscard]] bool damaged() const { return damaged_; }

  // Ends the damaged state. `top` is the later of the current slot and the
  // newest slot that has a file on the card or in flash. False when the new
  // record could not be saved, the next saved name tries again.
  [[nodiscard]] bool restore(const Store &store, Slot top) {
    record_ = Record::used_up_to(top);
    damaged_ = false;
    return save(store, record_);
  }

  // The number of a new file of `slot`, nullopt for the boot name.
  // `state(number)` looks for that slot name with any extension on the card
  // and in flash. A crosslink suspect stays in place, so its name is taken.
  template <class State>
  [[nodiscard]] std::optional<std::uint8_t> choose(Slot slot,
                                                   State &&state) const {
    if (damaged_)
      return std::nullopt;
    const auto free = record_.next(slot);
    if (!free)
      return std::nullopt;
    for (unsigned number = *free; number <= data_name::kMaxNumber; ++number)
      switch (state(static_cast<std::uint8_t>(number))) {
      case NameState::Free:
        return static_cast<std::uint8_t>(number);
      case NameState::Taken:
        break;
      case NameState::Unknown:
        return std::nullopt;
      }
    return std::nullopt;
  }

  // Saves the name before the caller renames its file. False when the save
  // failed, and then the file takes its boot name.
  [[nodiscard]] bool take(const Store &store, Slot slot, std::uint8_t number) {
    if (damaged_)
      return false;
    next_ = record_;
    next_.add(slot, number);
    if (!save(store, next_))
      return false;
    record_ = next_;
    return true;
  }

  // The number a finished file keeps, right before its rename. `number` came
  // from choose(). nullopt means the boot name: choose() gave none, a file of
  // that name is there by now, or the save failed, which `save_failed` tells.
  template <class Exists>
  [[nodiscard]] std::optional<std::uint8_t>
  finish(const Store &store, Slot slot, std::optional<std::uint8_t> number,
         Exists &&exists, bool &save_failed) {
    save_failed = false;
    if (!number || exists())
      return std::nullopt;
    save_failed = !take(store, slot, *number);
    return save_failed ? std::nullopt : number;
  }

  [[nodiscard]] const Record &record() const { return record_; }

private:
  [[nodiscard]] bool save(const Store &store, const Record &record) {
    record.encode(thing_, blob_);
    return store.save(store.context, blob_);
  }

  Record record_{};
  Record next_{};
  std::array<std::uint8_t, kBlobBytes> blob_{};
  ThingBytes thing_{};
  bool damaged_ = true;
};

inline constexpr std::size_t kSlotStemBytes = 13; // data_HHMM_NN and its NUL

// Writes "data_HHMM" or "data_HHMM_NN" and a NUL.
constexpr void format_stem(std::span<char, kSlotStemBytes> out, Slot slot,
                           std::uint8_t number) {
  const auto minute =
      slot % (24 * 60 / data_name::kSlotMinutes) * data_name::kSlotMinutes;
  std::size_t used = 0;
  const auto two = [&](std::uint32_t value) {
    out[used++] = static_cast<char>('0' + value / 10 % 10);
    out[used++] = static_cast<char>('0' + value % 10);
  };
  for (const char c : data_name::kPrefix)
    out[used++] = c;
  two(minute / 60);
  two(minute % 60);
  if (number > 1) {
    out[used++] = '_';
    two(number);
  }
  out[used] = '\0';
}

// Every file a slot name can stand for: the Parquet, its Item, and what a cut
// or a crosslink check left behind.
inline constexpr std::array<const char *, 4> kExtensions = {
    ".parquet", ".partial", ".json", ".json.partial"};

// Looks for `<folder>/<stem>` with any extension. IO supplies
// `int inspect(const char *path, struct stat *)` with errno, as in
// os_logger_directory.h.
template <class IO, class Info>
[[nodiscard]] NameState
name_state(IO &io, const char *folder, const char *stem, Info &info,
           std::span<char, opensensor::logger::paths::kPathBytes> path) {
  for (const char *extension : kExtensions) {
    const int length = std::snprintf(path.data(), path.size(), "%s/%s%s",
                                     folder, stem, extension);
    if (length < 0 || static_cast<std::size_t>(length) >= path.size())
      return NameState::Unknown;
    errno = 0;
    if (io.inspect(path.data(), &info) == 0)
      return NameState::Taken;
    if (errno != ENOENT)
      return NameState::Unknown;
  }
  return NameState::Free;
}

// The newest slot that has a dated file of `thing` below `root`, of either
// name form. nullopt when there is none. Error with errno set when a folder
// could not be read, so the caller knows it did not see everything.
//
// It reads names only and goes down the newest year, month and day first. An
// empty folder sends it to the one before, so a large archive costs a few
// directory reads. IO supplies open, read and close as in
// os_logger_directory.h.
template <class IO> class NewestSlot {
public:
  explicit NewestSlot(IO &io) : io_(io) {}

  [[nodiscard]] std::expected<std::optional<Slot>, int>
  find(const char *root, const char *thing) {
    const int length =
        std::snprintf(path_, sizeof(path_), "%s/thing=%s", root, thing);
    if (length < 0 || static_cast<std::size_t>(length) >= sizeof(path_))
      return std::unexpected(ENAMETOOLONG);
    error_ = 0;
    const auto found = level(static_cast<std::size_t>(length), 0);
    if (error_ != 0)
      return std::unexpected(error_);
    return found;
  }

private:
  struct Level {
    std::string_view key;
    std::size_t digits;
  };
  static constexpr std::array<Level, 3> kLevels = {
      {{.key = "year=", .digits = 4},
       {.key = "month=", .digits = 2},
       {.key = "day=", .digits = 2}}};

  // Calls visit(name) for each entry of the folder in path_. A folder that is
  // not there has no entries.
  template <class Visit> void each(Visit &&visit) {
    errno = 0;
    auto *folder = io_.open(path_);
    if (!folder) {
      if (errno != ENOENT)
        error_ = errno ? errno : EIO;
      return;
    }
    for (;;) {
      errno = 0;
      const auto *entry = io_.read(folder);
      if (!entry) {
        if (errno != 0)
          error_ = errno;
        break;
      }
      visit(std::string_view{entry->d_name});
    }
    if (io_.close(folder) != 0 && error_ == 0)
      error_ = errno ? errno : EIO;
  }

  // The newest slot below path_, whose length is `length`. `depth` counts the
  // partition keys already in it. At most three levels deep.
  std::optional<Slot> level(std::size_t length, std::size_t depth) {
    if (depth == kLevels.size())
      return newest_in_day();
    const auto &want = kLevels[depth];
    unsigned below = 10000;
    for (;;) {
      std::optional<unsigned> best;
      each([&](std::string_view name) {
        if (name.size() != want.key.size() + want.digits ||
            !name.starts_with(want.key) ||
            !data_name::detail::digits(name.substr(want.key.size())))
          return;
        unsigned value = 0;
        for (const char c : name.substr(want.key.size()))
          value = value * 10 + static_cast<unsigned>(c - '0');
        if (value < below && (!best || value > *best))
          best = value;
      });
      if (error_ != 0 || !best)
        return std::nullopt;
      const int added =
          std::snprintf(path_ + length, sizeof(path_) - length, "/%.*s%0*u",
                        static_cast<int>(want.key.size()), want.key.data(),
                        static_cast<int>(want.digits), *best);
      if (added < 0 ||
          length + static_cast<std::size_t>(added) >= sizeof(path_)) {
        error_ = ENAMETOOLONG;
        return std::nullopt;
      }
      date_[depth] = *best;
      const auto found =
          level(length + static_cast<std::size_t>(added), depth + 1);
      path_[length] = '\0';
      if (error_ != 0 || found)
        return found;
      below = *best;
    }
  }

  std::optional<Slot> newest_in_day() {
    std::optional<unsigned> minute;
    each([&](std::string_view name) {
      const auto dot = name.rfind(".parquet");
      if (dot == std::string_view::npos || dot + 8 != name.size())
        return;
      if (const auto parsed = data_name::parse(name.substr(0, dot));
          parsed && (!minute || parsed->minute > *minute))
        minute = parsed->minute;
    });
    if (error_ != 0 || !minute)
      return std::nullopt;
    const auto days = opensensor::utc::days_from_civil(
        static_cast<int>(date_[0]), date_[1], date_[2]);
    return slot_of(days * 86400 + std::int64_t{*minute} * 60);
  }

  IO &io_;
  int error_ = 0;
  std::array<unsigned, 3> date_{};
  char path_[opensensor::logger::paths::kPathBytes]{};
};

} // namespace oslogger::slot_names
