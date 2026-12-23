#pragma once

#include "os_logger_directory.h"
#include "os_logger_paths.h"
#include "os_logger_slot_names.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <expected>
#include <optional>
#include <span>

// From a slot to a finished file (decision record 0007). open_name() picks the
// name of a new file, publish() saves the name and renames the .partial.
//
// Everything outside is behind Port, so the host test runs this same code on
// real folders with a failing card, flash or NVS. Port supplies open, read,
// close and inspect as in os_logger_directory.h, and
//   int rename(const char *from, const char *to)
//   bool exists(const char *path)
//   std::uint32_t random()
//   void error()                       // adds one to the error count
//   void print(const char *format, ...)
namespace oslogger::slot_names {

using PathBuffer = std::span<char, opensensor::logger::paths::kPathBytes>;

// The root a file goes to, and the other one when it can be asked.
struct Roots {
  const char *target = nullptr;
  const char *other = nullptr; // null when it is not usable
  bool on_card = true;         // the target is the card
};

// A file for the card also asks the flash and the other way round. The target
// itself always counts. A probe write goes to the card while the governor is
// still in Retry, where the card is not listable.
[[nodiscard]] constexpr Roots roots_for(bool on_card, const char *card,
                                        bool card_listable, const char *flash,
                                        bool flash_ready) {
  if (on_card)
    return {.target = card, .other = flash_ready ? flash : nullptr};
  return {.target = flash,
          .other = card_listable ? card : nullptr,
          .on_card = false};
}

[[nodiscard]] constexpr const char *root_name(bool card) {
  return card ? "card" : "flash";
}

// Writes `<partition>/data_HHMM[_NN]`. A slot with no number left gets
// kFullSuffix, a name no reader takes. False when it does not fit.
[[nodiscard]] inline bool write_stem(std::span<char> out, const char *partition,
                                     Slot slot,
                                     const std::optional<Choice> &name) {
  char stem[kSlotStemBytes]{};
  format_stem(stem, slot, name ? name->number : 1);
  const int length =
      std::snprintf(out.data(), out.size(), "%s/%s%s", partition, stem,
                    name ? "" : opensensor::logger::detail::kFullSuffix);
  return length > 0 && static_cast<std::size_t>(length) < out.size();
}

template <class Port> class NameFiles {
public:
  // `path` is the buffer of the lookups, it is too large for the worker stack.
  NameFiles(Port &port, Keeper &keeper, const Store &store, const Roots &roots,
            PathBuffer path)
      : port_(port), keeper_(keeper), store_(store), roots_(roots),
        path_(path) {}

  // The name of a new file. Without a record it makes one first. Storage when
  // the root of the file cannot say which names are there, UsedUp when the
  // slot has no number left.
  [[nodiscard]] std::expected<Choice, NameError>
  open_name(const char *thing, const char *partition, Slot slot) {
    restore(thing, slot);
    const auto name = keeper_.choose(slot, port_.random(), [&](auto number) {
      return state(partition, slot, number);
    });
    if (name && name->random) {
      port_.print("PARQUET NAMES random=%u slot=%lu\n", unsigned(name->number),
                  static_cast<unsigned long>(slot));
    } else if (!name && name.error() == NameError::Storage) {
      port_.error();
      port_.print("PARQUET ERROR operation=name reason=%s errno=%d\n",
                  name_error(name.error()), errno);
    }
    return name;
  }

  // Finishes the closed file `partial`. The record with its name is saved
  // before the rename, so a cut between the two skips a number and never
  // repeats one. After a failed save the file takes a random number. `stem`
  // and `name` then change, and `ready` gets the final path.
  enum class [[nodiscard]] Error : std::uint8_t { UsedUp, Storage, Rename };
  [[nodiscard]] std::expected<void, Error>
  publish(const char *partial, std::span<char> stem, Slot slot,
          std::optional<Choice> &name, std::span<char> ready) {
    if (!name)
      return std::unexpected(Error::UsedUp);
    const char *base = std::strrchr(stem.data(), '/');
    char partition[160];
    const int length =
        base ? std::snprintf(partition, sizeof(partition), "%.*s",
                             static_cast<int>(base - stem.data()), stem.data())
             : -1;
    if (length < 0 || static_cast<std::size_t>(length) >= sizeof(partition))
      return std::unexpected(Error::Storage);
    bool save_failed = false;
    const auto kept = keeper_.finish(
        store_, slot, *name, port_.random(),
        [&](auto number) { return state(partition, slot, number); },
        save_failed);
    if (save_failed)
      log_record("save-failed", false);
    if (!kept)
      return std::unexpected(
          kept.error() == NameError::UsedUp ? Error::UsedUp : Error::Storage);
    name = *kept;
    if (!write_stem(stem, partition, slot, name))
      return std::unexpected(Error::Storage);
    return rename_finished(partial, stem.data(), ready);
  }

  // Renames `partial` to `<target>/<stem>.parquet`, never over a file.
  [[nodiscard]] std::expected<void, Error>
  rename_finished(const char *partial, const char *stem,
                  std::span<char> ready) {
    const int length = std::snprintf(ready.data(), ready.size(),
                                     "%s/%s.parquet", roots_.target, stem);
    if (length <= 0 || static_cast<std::size_t>(length) >= ready.size() ||
        port_.exists(ready.data()) || port_.rename(partial, ready.data()) != 0)
      return std::unexpected(Error::Rename);
    return {};
  }

private:
  void log_record(const char *what, bool saved) {
    const auto &record = keeper_.record();
    if (!saved)
      port_.error();
    port_.print(
        "PARQUET %s operation=name-record state=%s saved=%u runs=%u "
        "counts=%u floor=%lu base=%u\n",
        saved ? "NAMES" : "ERROR", what, saved ? 1U : 0U,
        unsigned(record.runs().size()), unsigned(record.counts().size()),
        static_cast<unsigned long>(record.floor()), record.lost_number() + 1U);
  }

  // Makes the missing record from the newest file of both roots. A root that
  // cannot be read leaves it pending, so every name stays random until the
  // next file tries again.
  void restore(const char *thing, Slot now) {
    if (!keeper_.pending())
      return;
    std::optional<Slot> newest;
    for (const bool target : {true, false}) {
      const char *root = target ? roots_.target : roots_.other;
      if (!root)
        continue;
      NewestSlot<Port> search{port_};
      const auto found = search.find(root, thing);
      if (!found) {
        port_.error();
        port_.print("PARQUET ERROR operation=name-record state=pending "
                    "root=%s errno=%d\n",
                    root_name(target == roots_.on_card), found.error());
        return;
      }
      newest = std::max(newest, *found); // no value is the smallest
    }
    const auto done = keeper_.restore(store_, now, newest, port_.random());
    log_record(done.first ? "first" : "restored", done.saved);
  }

  // Whether `<partition>/data_HHMM[_NN]` is on the card or in flash with any
  // extension. The record already holds the names of a card that is out. An
  // error of the other root is printed and leaves the name unproven.
  [[nodiscard]] NameState state(const char *partition, Slot slot,
                                std::uint8_t candidate) {
    char name[opensensor::logger::paths::kRelativeBytes];
    if (!write_stem(name, partition, slot, Choice{.number = candidate}))
      return NameState::Unknown;
    struct stat info{};
    const auto target = name_state(port_, roots_.target, name, info, path_);
    if (target != NameState::Free || !roots_.other)
      return target; // before another call changes errno
    const auto other = name_state(port_, roots_.other, name, info, path_);
    if (other == NameState::Unknown) {
      port_.error();
      port_.print("PARQUET ERROR operation=name-check root=%s errno=%d\n",
                  root_name(!roots_.on_card), errno);
    }
    return both_roots(target, other);
  }

  Port &port_;
  Keeper &keeper_;
  const Store &store_;
  Roots roots_;
  PathBuffer path_;
};

} // namespace oslogger::slot_names
