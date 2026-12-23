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
#include <numeric>
#include <optional>
#include <span>
#include <string_view>

// Which slot name a telemetry file gets (decision record 0007).
//
// The card cannot tell which names are used, because the owner can swap it.
// So the board keeps one record of used names in NVS, bound to the Thing id.
// A name is given to a file only after the record that holds it was saved, so
// a cut can skip a number and never repeat one. Whenever the board cannot
// prove which numbers of a slot are used, the file takes a random free number
// from 10 to 89 of it. A slot with no number left up to 99 is an error, and
// the file is kept without a name.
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
inline constexpr std::size_t kMaxCounts = 33;
inline constexpr std::size_t kThingBytes = 16;
using ThingBytes = std::array<std::uint8_t, kThingBytes>;

// NVS blob `slots` in namespace `parquet`, little endian: version, run count,
// entry count, the floor number (0 without a floor), the floor as u32, 8 runs
// of two u24, 33 entries of a u24 slot and its u8 number, and a CRC-32. The CRC
// covers all before it and then the 16 bytes of the Thing id, so the record of
// another Thing reads as damaged. A u24 slot lasts past the year 2400.
//
// The size is 6 NVS data entries, 8 with their two headers. NVS is nearly full
// on a CoreS3 (ble-sync-protocol.md "NVS budget"), and one byte more costs an
// entry. Never cut the 33. After a lost record a dropped slot takes a random
// number again, so fewer entries repeat more names.
inline constexpr char kKey[] = "slots";
inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kBlobBytes =
    4 + 4 + kMaxRuns * 6 + kMaxCounts * 4 + 4;
static_assert(kBlobBytes == 192);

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
// after the floor. Up to the floor its files go up to the floor number, the
// highest one that was ever dropped from `counts`, or are unknown after a
// lost record.
class Record {
public:
  static constexpr std::uint8_t kUnknown = 255;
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
    out.floor_number_ = kUnknown;
    return out;
  }

  // The highest number of `slot` that may be used, 0 when it has no file.
  // nullopt when that is unknown.
  [[nodiscard]] constexpr std::optional<std::uint8_t> highest(Slot slot) const {
    if (const auto found = std::ranges::find(counts(), slot, &Count::slot);
        found != counts().end())
      return found->number;
    if (!used(slot))
      return 0;
    if (floor_number_ == 0 || slot > floor_)
      return 1;
    if (floor_number_ == kUnknown)
      return std::nullopt;
    return floor_number_;
  }

  // Marks data_HHMM with this number as used, and with it every lower one.
  constexpr void add(Slot slot, std::uint8_t taken) {
    if (taken > 1)
      add_count(slot, taken);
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
  [[nodiscard]] constexpr Slot floor() const { return floor_; }
  // 0 without a floor, kUnknown after a lost record.
  [[nodiscard]] constexpr std::uint8_t floor_number() const {
    return floor_number_;
  }

  void encode(const ThingBytes &thing,
              std::span<std::uint8_t, kBlobBytes> blob) const {
    using opensensor::sync::put_u32;
    std::ranges::fill(blob, std::uint8_t{0});
    blob[0] = kVersion;
    blob[1] = static_cast<std::uint8_t>(run_count_);
    blob[2] = static_cast<std::uint8_t>(count_count_);
    blob[3] = floor_number_;
    put_u32(blob.data() + kFloorAt, floor_);
    for (std::size_t i = 0; i < run_count_; ++i) {
      put_slot(blob, kRunsAt + 6 * i, runs_[i].first);
      put_slot(blob, kRunsAt + 6 * i + 3, runs_[i].last);
    }
    for (std::size_t i = 0; i < count_count_; ++i) {
      put_slot(blob, kCountsAt + 4 * i, counts_[i].slot);
      blob[kCountsAt + 4 * i + 3] = counts_[i].number;
    }
    put_u32(blob.data() + kCrcAt, seal(thing, blob.first<kCrcAt>()));
  }

  // nullopt for a blob of another size, version or Thing, a wrong CRC and
  // any content add() cannot produce. All of these count as damaged.
  [[nodiscard]] static std::optional<Record>
  decode(const ThingBytes &thing, std::span<const std::uint8_t> blob) {
    using opensensor::sync::get_u32;
    if (blob.size() != kBlobBytes || blob[0] != kVersion ||
        blob[1] > kMaxRuns || blob[2] > kMaxCounts ||
        (blob[3] > data_name::kMaxNumber && blob[3] != kUnknown) ||
        get_u32(blob.data() + kCrcAt) != seal(thing, blob.first<kCrcAt>()))
      return std::nullopt;
    Record out;
    out.run_count_ = blob[1];
    out.count_count_ = blob[2];
    out.floor_number_ = blob[3];
    out.floor_ = get_u32(blob.data() + kFloorAt);
    for (std::size_t i = 0; i < out.run_count_; ++i) {
      out.runs_[i] = {.first = get_slot(blob, kRunsAt + 6 * i),
                      .last = get_slot(blob, kRunsAt + 6 * i + 3)};
      if (out.runs_[i].first > out.runs_[i].last ||
          (i != 0 && out.runs_[i].first <= out.runs_[i - 1].last))
        return std::nullopt;
    }
    for (std::size_t i = 0; i < out.count_count_; ++i) {
      out.counts_[i] = {.slot = get_slot(blob, kCountsAt + 4 * i),
                        .number = blob[kCountsAt + 4 * i + 3]};
      if (out.counts_[i].number < 2 ||
          out.counts_[i].number > data_name::kMaxNumber ||
          !out.used(out.counts_[i].slot))
        return std::nullopt;
    }
    return out;
  }

private:
  static constexpr std::size_t kFloorAt = 4;
  static constexpr std::size_t kRunsAt = kFloorAt + 4;
  static constexpr std::size_t kCountsAt = kRunsAt + kMaxRuns * 6;
  static constexpr std::size_t kCrcAt = kCountsAt + kMaxCounts * 4;
  static_assert(kCrcAt + 4 == kBlobBytes);

  static constexpr void put_slot(std::span<std::uint8_t> blob, std::size_t at,
                                 Slot slot) {
    for (std::size_t i = 0; i < 3; ++i)
      blob[at + i] = static_cast<std::uint8_t>(slot >> (8 * i));
  }
  [[nodiscard]] static constexpr Slot
  get_slot(std::span<const std::uint8_t> blob, std::size_t at) {
    return blob[at] | static_cast<Slot>(blob[at + 1]) << 8 |
           static_cast<Slot>(blob[at + 2]) << 16;
  }
  [[nodiscard]] static std::uint32_t seal(const ThingBytes &thing,
                                          std::span<const std::uint8_t> body) {
    using namespace opensensor::crc;
    return crc32_finish(crc32_update(crc32_update(kCrc32Init, body), thing));
  }

  constexpr void add_count(Slot slot, std::uint8_t taken) {
    const auto held = std::span(counts_).first(count_count_);
    if (const auto found = std::ranges::find(held, slot, &Count::slot);
        found != held.end()) {
      found->number = std::max(found->number, taken);
      return;
    }
    if (count_count_ < kMaxCounts) {
      counts_[count_count_++] = {.slot = slot, .number = taken};
      return;
    }
    // Full. Drop the smallest number, the oldest slot first, and never the
    // slot in use, which is the new entry. The floor keeps the highest number
    // that was dropped, so the next one is still free.
    const auto drop =
        std::ranges::min_element(held, [](const Count &a, const Count &b) {
          return a.number != b.number ? a.number < b.number : a.slot < b.slot;
        });
    floor_ = std::max(floor_, drop->slot);
    floor_number_ = std::max(floor_number_, drop->number);
    *drop = {.slot = slot, .number = taken};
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
  Slot floor_ = 0;
  std::uint8_t floor_number_ = 0;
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

// Why a file has no number.
enum class [[nodiscard]] NameError : std::uint8_t {
  UsedUp,  // no number is left up to 99
  Storage, // the card or the flash could not say whether a name is there
};
[[nodiscard]] constexpr const char *name_error(NameError error) {
  return error == NameError::UsedUp ? "slot-full" : "storage";
}

// The number of a file, and whether it is a random one because the board
// could not prove which numbers are used.
struct Choice {
  std::uint8_t number = 1;
  bool random = false;
};

// What is known about a name on the card and in flash. Unproven is free on the
// root the file goes to, while the other root could not say.
enum class [[nodiscard]] NameState : std::uint8_t {
  Free,
  Taken,
  Unproven,
  Unknown,
};

// The state of a name from both roots. Only the root the file goes to can stop
// it, so a bad internal flash never stops the card.
[[nodiscard]] constexpr NameState both_roots(NameState target,
                                             NameState other) {
  using enum NameState;
  if (target != Free)
    return target;
  return other == Unknown ? Unproven : other;
}

// The RAM copy of the record for this boot. It holds every name this boot
// gave to a file, also after a failed save, which the next save then carries.
// About 1 KiB, so it lives in the PSRAM writer state and never on a stack.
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

  // True until restore(). Every name is a random one while it is.
  [[nodiscard]] bool damaged() const { return damaged_; }

  // Ends the damaged state. `top` is the later of the current slot and the
  // newest slot that has a file on the card or in flash. The names this boot
  // gave while damaged go along, their card may be out by now. False when the
  // new record could not be saved, the next name saves it again.
  [[nodiscard]] bool restore(const Store &store, Slot top) {
    // More slots than the counts hold, so the dropped ones become unknown.
    if (record_.floor_number() != 0)
      top = std::max(top, record_.floor());
    next_ = Record::used_up_to(top);
    for (const auto &count : record_.counts())
      next_.add(count.slot, count.number);
    record_ = next_;
    damaged_ = false;
    return save(store, record_);
  }

  // The number of a new file of `slot`. `state(number)` looks for that name
  // with any extension on the card and in flash. A crosslink suspect stays in
  // place, so its name is taken. `random` is any 32 random bits. An unproven
  // name is not given, the file takes a random number instead.
  template <class State>
  [[nodiscard]] std::expected<Choice, NameError>
  choose(Slot slot, std::uint32_t random, State &&state) const {
    const auto known = record_.highest(slot);
    if (damaged_ || !known)
      return choose_random(known.value_or(0), random, state);
    bool proven = true;
    const auto next =
        first_free(*known + 1U, data_name::kMaxNumber, state, proven);
    if (!proven)
      return choose_random(*known, random, state);
    if (!next)
      return std::unexpected(next.error());
    return Choice{.number = *next};
  }

  // Fixes the number of a finished file, right before its rename. It saves
  // the record with the name in it. When that save fails the next boot will
  // not know the name, so the file takes a random one, and `save_failed` is
  // set. `choice` came from choose().
  template <class State>
  [[nodiscard]] std::expected<Choice, NameError>
  finish(const Store &store, Slot slot, Choice choice, std::uint32_t random,
         State &&state, bool &save_failed) {
    save_failed = false;
    if (damaged_) {
      // Nothing is saved before restore(), which carries this name.
      record_.add(slot, choice.number);
      return choice;
    }
    next_ = record_;
    next_.add(slot, choice.number);
    if (save(store, next_)) {
      record_ = next_;
      return choice;
    }
    save_failed = true;
    if (!choice.random) {
      const auto other = choose_random(choice.number, random, state);
      if (!other)
        return std::unexpected(other.error());
      choice = *other;
    }
    record_.add(slot, choice.number);
    return choice;
  }

  [[nodiscard]] const Record &record() const { return record_; }

private:
  // The first number from `first` to `last` that is free where the file goes.
  // `proven` turns false when the other root could not say.
  template <class State>
  [[nodiscard]] static std::expected<std::uint8_t, NameError>
  first_free(unsigned first, unsigned last, State &state, bool &proven) {
    for (unsigned number = first; number <= last; ++number)
      switch (state(static_cast<std::uint8_t>(number))) {
      case NameState::Unproven:
        proven = false;
        [[fallthrough]];
      case NameState::Free:
        return static_cast<std::uint8_t>(number);
      case NameState::Taken:
        break;
      case NameState::Unknown:
        return std::unexpected(NameError::Storage);
      }
    return std::unexpected(NameError::UsedUp);
  }

  // A free number from 10 to 89 and above `used`, from a random start. The
  // numbers up to 99 are only for a slot with none of those left.
  template <class State>
  [[nodiscard]] static std::expected<Choice, NameError>
  choose_random(std::uint8_t used, std::uint32_t random, State &state) {
    bool proven = true; // a random number is for a name without proof
    const unsigned first =
        std::max<unsigned>(data_name::kRandomFirst, used + 1U);
    if (first <= data_name::kRandomLast) {
      const unsigned start =
          first + random % (data_name::kRandomLast - first + 1U);
      auto number = first_free(start, data_name::kRandomLast, state, proven);
      if (!number && number.error() == NameError::UsedUp && start > first)
        number = first_free(first, start - 1, state, proven);
      if (number)
        return Choice{.number = *number, .random = true};
      if (number.error() != NameError::UsedUp)
        return std::unexpected(number.error());
    }
    const auto number =
        first_free(std::max<unsigned>(data_name::kRandomLast + 1U, first),
                   data_name::kMaxNumber, state, proven);
    if (!number)
      return std::unexpected(number.error());
    return Choice{.number = *number, .random = true};
  }

  [[nodiscard]] bool save(const Store &store, const Record &content) {
    content.encode(thing_, blob_);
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
                           std::uint8_t piece) {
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
  if (piece > 1) {
    out[used++] = '_';
    two(piece);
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

// The newest slot that has a dated file of `thing` below `root`.
// nullopt when there is none. Error with errno set when a folder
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
    std::size_t digits = 0;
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
        const auto digits = name.substr(want.key.size());
        const unsigned value = std::accumulate(
            digits.begin(), digits.end(), 0U, [](unsigned sum, char c) {
              return sum * 10 + static_cast<unsigned>(c - '0');
            });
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
