// The slot name rule and the record of used names (decision record 0007),
// run on the code the board runs.
#include "os_logger_slot_names.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace sn = oslogger::slot_names;
namespace dn = opensensor::data_name;
using sn::Slot;

// Host asserts stay on with NDEBUG and name the line.
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {
constexpr const char *kThing = "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0";
constexpr auto kMade = oslogger::thing_id::Origin::Created;
constexpr auto kKept = oslogger::thing_id::Origin::Stored;
constexpr const char *kOther = "7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46";
// 2026-10-24 13:00 UTC.
constexpr std::int64_t kNoon = 1792846800;
constexpr Slot kSlot = sn::slot_of(kNoon);
static_assert(kNoon % 86400 == 13 * 3600);

// ---- The name.
static_assert(dn::parse("data_1300") && dn::parse("data_2345_99"));
static_assert(dn::parse("data_1300")->number == 1);
static_assert(dn::parse("data_1315_02")->number == 2);
static_assert(dn::parse("data_1315_02")->minute == 13 * 60 + 15);
static_assert(!dn::parse("data_1300_01") && !dn::parse("data_1300_1"));
static_assert(!dn::parse("data_1300_00") && !dn::parse("data_1300_100"));
static_assert(!dn::parse("data_1310") && !dn::parse("data_2400"));
static_assert(!dn::parse("data_1360") && !dn::parse("data_1300_"));
static_assert(!dn::parse("data_1300-02") && !dn::parse("data_130"));
static_assert(!dn::parse("data_unsynced") && !dn::parse("Data_1300"));
// A name with a boot id is no data file name.
static_assert(!dn::parse("data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-0"));

std::string stem(Slot slot, unsigned number) {
  char text[sn::kSlotStemBytes];
  sn::format_stem(text, slot, static_cast<std::uint8_t>(number));
  return text;
}

void test_names() {
  CHECK(stem(kSlot, 1) == "data_1300");
  CHECK(stem(kSlot, 2) == "data_1300_02");
  CHECK(stem(kSlot + 43, 99) == "data_2345_99");
  CHECK(stem(kSlot + 44, 1) == "data_0000");
  // Every name the board can write reads back, and byte order is time order.
  std::string before;
  const Slot midnight = kSlot - 52;
  for (Slot slot = midnight; slot < midnight + 96; ++slot)
    for (unsigned number = 1; number <= 99; ++number) {
      const auto text = stem(slot, number);
      const auto name = dn::parse(text);
      CHECK(name.has_value());
      CHECK(name->number == number && name->minute == (slot - midnight) * 15);
      const auto file = text + ".parquet";
      CHECK(before < file);
      before = file;
    }
}

// ---- NVS with every way to fail.
struct Nvs {
  std::optional<std::vector<std::uint8_t>> blob;
  bool marked = false;
  bool save_fails = false, mark_fails = false;
  std::optional<sn::Load> load_answer, mark_answer; // a read that fails
  unsigned saves = 0, marks = 0;
  void lose_page() { // both keys on one page
    blob.reset();
    marked = false;
  }
  sn::Store store() {
    return {
        this,
        [](void *context, std::span<std::uint8_t, sn::kBlobBytes> out,
           std::size_t &length) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (nvs.load_answer)
            return *nvs.load_answer;
          if (!nvs.blob)
            return sn::Load::Missing;
          if (nvs.blob->size() > out.size())
            return sn::Load::Failed;
          length = nvs.blob->size();
          std::copy(nvs.blob->begin(), nvs.blob->end(), out.begin());
          return sn::Load::Found;
        },
        [](void *context, std::span<const std::uint8_t, sn::kBlobBytes> in) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (nvs.save_fails)
            return false;
          ++nvs.saves;
          nvs.blob.emplace(in.begin(), in.end());
          return true;
        },
        [](void *context) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (nvs.mark_answer)
            return *nvs.mark_answer;
          return nvs.marked ? sn::Load::Found : sn::Load::Missing;
        },
        [](void *context) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (nvs.mark_fails)
            return false;
          ++nvs.marks;
          return nvs.marked = true;
        }};
  }
};

constexpr auto kAllFree = [](std::uint8_t) { return sn::NameState::Free; };

// Gives one file of `slot` its name, as create_file() and finalize_file() do.
// 0 when no number is left.
sn::Choice give(sn::Keeper &keeper, Nvs &nvs, Slot slot,
                std::uint32_t random = 0) {
  bool failed = false;
  const auto choice = keeper.choose(slot, random, kAllFree);
  if (!choice)
    return {.number = 0};
  return keeper.finish(nvs.store(), slot, *choice, random, kAllFree, failed)
      .value_or(sn::Choice{.number = 0});
}
bool plain(const sn::Choice &choice, unsigned number) {
  return !choice.random && choice.number == number;
}
bool random_one(const sn::Choice &choice) {
  return choice.random && choice.number >= dn::kRandomFirst &&
         choice.number <= dn::kRandomLast;
}

void test_record_rules() {
  sn::Record record;
  CHECK(record.highest(kSlot) == 0 && !record.used(kSlot));
  record.add(kSlot, 1);
  CHECK(record.highest(kSlot) == 1);
  record.add(kSlot, 2);
  CHECK(record.highest(kSlot) == 2);
  CHECK(record.highest(kSlot + 1) == 0);
  // 99 is the last number.
  record.add(kSlot, 98);
  CHECK(record.highest(kSlot) == 98);
  record.add(kSlot, 99);
  CHECK(record.highest(kSlot) == 99);
  // A lower number never takes a higher one back.
  record.add(kSlot, 3);
  CHECK(record.highest(kSlot) == 99);
  // Slots in a row are one run, also when they come backwards.
  sn::Record run;
  for (const Slot slot : {5U, 6U, 4U, 9U, 8U})
    run.add(slot, 1);
  CHECK(run.runs().size() == 2);
  run.add(7, 1);
  CHECK(run.runs().size() == 1);
  CHECK(run.runs()[0].first == 4 && run.runs()[0].last == 9);
  CHECK(run.highest(3) == 0 && run.highest(10) == 0 && run.highest(7) == 1);
}

void test_full_runs_join_the_nearest() {
  sn::Record record;
  // Gaps of 100, and one of 3 between 400 and 403.
  for (const Slot slot : {100U, 200U, 300U, 400U, 403U, 500U, 600U, 700U})
    record.add(slot, 1);
  CHECK(record.runs().size() == sn::kMaxRuns);
  record.add(800, 1);
  CHECK(record.runs().size() == sn::kMaxRuns);
  CHECK(record.runs()[3].first == 400 && record.runs()[3].last == 403);
  // A slot in the joined gap never had a file. It skips a name, no more.
  CHECK(record.highest(401) == 1);
  for (const Slot slot : {100U, 200U, 300U, 400U, 403U, 500U, 600U, 700U, 800U})
    CHECK(record.used(slot) && record.highest(slot) == 1);
  CHECK(record.highest(150) == 0);
}

void test_full_counts_raise_the_floor() {
  sn::Record record;
  // All slots with two files, but the oldest one has three.
  for (Slot slot = 1000; slot < 1000 + sn::kMaxCounts; ++slot)
    record.add(slot, slot == 1000 ? 3 : 2);
  CHECK(record.counts().size() == sn::kMaxCounts && record.floor_number() == 0);
  record.add(2000, 2);
  // The smallest number goes, the oldest slot first, so 1001 and not 1000.
  CHECK(record.counts().size() == sn::kMaxCounts && record.floor() == 1001U &&
        record.floor_number() == 2);
  CHECK(record.highest(1000) == 3); // still counted
  CHECK(record.highest(1001) == 2); // the highest dropped number
  CHECK(record.highest(1002) == 2);
  CHECK(record.highest(2000) == 2); // the slot in use never goes
  // Used, not counted and not after the floor can have that many files.
  record.add(900, 1);
  CHECK(record.highest(900) == 2);
  record.add(1500, 1);
  CHECK(record.highest(1500) == 1);
  CHECK(record.highest(899) == 0); // never used
  // A slot in use that is older than all others stays too.
  record.add(10, 2);
  CHECK(record.highest(10) == 2 && record.floor() == 1002U);
}

void test_blob() {
  sn::Record record;
  for (Slot slot = 0; slot < 60; ++slot)
    record.add(kSlot + slot * 3, slot % 3 == 0 ? 5 : 2);
  const auto thing = sn::thing_bytes(kThing);
  std::array<std::uint8_t, sn::kBlobBytes> blob{};
  record.encode(thing, blob);
  const auto back = sn::Record::decode(thing, blob);
  CHECK(back && back->floor() == record.floor() &&
        back->floor_number() == record.floor_number());
  CHECK(back->runs().size() == record.runs().size());
  for (Slot slot = kSlot - 2; slot < kSlot + 200; ++slot)
    CHECK(back->highest(slot) == record.highest(slot));
  // One flipped bit anywhere, another size or another Thing is damage.
  for (std::size_t i = 0; i < blob.size(); ++i) {
    auto bad = blob;
    bad[i] ^= 0x10;
    CHECK(!sn::Record::decode(thing, bad));
  }
  CHECK(!sn::Record::decode(thing, std::span(blob).first(blob.size() - 1)));
  CHECK(!sn::Record::decode(sn::thing_bytes(kOther), blob));
  // Content add() cannot produce is damage too, with a good CRC.
  const auto seal = [&](const auto &bytes) {
    std::vector<std::uint8_t> all(bytes.begin(), bytes.end() - 4);
    all.insert(all.end(), thing.begin(), thing.end());
    return opensensor::crc::crc32(all);
  };
  CHECK(opensensor::sync::get_u32(blob.data() + blob.size() - 4) == seal(blob));
  const auto sealed = [&](std::size_t at, std::uint8_t value) {
    auto bad = blob;
    bad[at] = value;
    opensensor::sync::put_u32(bad.data() + bad.size() - 4, seal(bad));
    return sn::Record::decode(thing, bad).has_value();
  };
  // The CRC also covers the Thing id, so seal with it.
  CHECK(sealed(4, blob[4]));
  CHECK(!sealed(0, 2));                    // version
  CHECK(!sealed(1, sn::kMaxRuns + 1));     // run count
  CHECK(!sealed(2, sn::kMaxCounts + 1));   // entry count
  CHECK(sealed(3, 99) && !sealed(3, 100)); // floor number
  CHECK(!sealed(3, 255));
  CHECK(sealed(7, 58) && !sealed(7, 59));  // lost number
  CHECK(!sealed(sn::kBlobBytes - 5, 1));   // number 1 is never counted
  CHECK(!sealed(sn::kBlobBytes - 5, 100)); // past 99
  CHECK(!sealed(4 + 8 + 2, 0xff));         // first run after its end
  CHECK(!sealed(4 + 8 + 48 + 2, 0xff));    // counted slot in no run
  // The largest slot the 3 bytes hold comes back whole.
  sn::Record last;
  last.add(0xffffff, 2);
  last.encode(thing, blob);
  const auto far = sn::Record::decode(thing, blob);
  CHECK(far && far->highest(0xffffff) == 2 && far->highest(0xfffffe) == 0);
  std::array<std::uint8_t, sn::kThingBytes> want = {
      0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x49, 0x78,
      0x86, 0x95, 0xa4, 0xb3, 0xc2, 0xd1, 0xe0, 0xf0};
  CHECK(thing == want);
}

// Restores with base number 10 + random.
sn::Keeper::Restored restore(sn::Keeper &keeper, Nvs &nvs, Slot now,
                             std::optional<Slot> newest = std::nullopt,
                             std::uint32_t random = 0) {
  return keeper.restore(nvs.store(), now, newest, random);
}

void test_missing_record() {
  // A new Thing starts empty and saves at once, so a restart before its first
  // file finds its record.
  Nvs nvs;
  sn::Keeper keeper;
  CHECK(keeper.begin(nvs.store(), kThing, kMade) == sn::Found::New);
  CHECK(nvs.saves == 1 && nvs.marked && !keeper.pending());
  CHECK(keeper.begin(nvs.store(), kThing, kKept) == sn::Found::Loaded);
  CHECK(plain(give(keeper, nvs, kSlot), 1));
  CHECK(nvs.marks == 1); // written once

  // The first boot after the update. The Thing id is old, and neither key was
  // ever written. No file has a slot name, so every name is free.
  Nvs updated;
  CHECK(keeper.begin(updated.store(), kThing, kKept) == sn::Found::None);
  CHECK(keeper.pending());
  const auto first = restore(keeper, updated, kSlot);
  CHECK(first.first && first.saved && !keeper.pending() && updated.marked);
  CHECK(keeper.record().floor_number() == 0);
  CHECK(plain(give(keeper, updated, kSlot), 1));
  CHECK(plain(give(keeper, updated, kSlot - 500), 1));
  CHECK(plain(give(keeper, updated, kSlot), 2));
  CHECK(keeper.begin(updated.store(), kThing, kKept) == sn::Found::Loaded);

  // From here on a missing record is a loss, whatever else is there.
  const auto lost_after = [&](auto &&damage) {
    Nvs lost;
    (void)keeper.begin(lost.store(), kThing, kMade);
    CHECK(plain(give(keeper, lost, kSlot), 1));
    damage(lost);
    const auto found = keeper.begin(lost.store(), kThing, kKept);
    CHECK(keeper.pending() && lost.saves == 2);
    const auto done = restore(keeper, lost, kSlot, kSlot + 3, 7);
    CHECK(!done.first && done.saved && lost.marked);
    // The base number 17 for every slot up to the newest file, then it counts
    // on. Later slots get plain names.
    CHECK(plain(give(keeper, lost, kSlot), 17));
    CHECK(plain(give(keeper, lost, kSlot), 18));
    CHECK(plain(give(keeper, lost, kSlot + 3), 17));
    CHECK(plain(give(keeper, lost, kSlot - 500), 17));
    CHECK(plain(give(keeper, lost, kSlot + 4), 1));
    CHECK(plain(give(keeper, lost, kSlot + 4), 2));
    CHECK(keeper.begin(lost.store(), kThing, kKept) == sn::Found::Loaded);
    CHECK(plain(give(keeper, lost, kSlot), 19));
    CHECK(plain(give(keeper, lost, kSlot + 4), 3));
    return found;
  };
  using enum sn::Found;
  CHECK(lost_after([](Nvs &n) { n.blob.reset(); }) == Damaged);
  CHECK(lost_after([](Nvs &n) { n.blob->at(30) ^= 1; }) == Damaged);
  CHECK(lost_after([](Nvs &n) { n.blob.emplace(20, std::uint8_t{1}); }) ==
        Damaged);
  // A page with both keys. The file with a slot name tells it from an update.
  CHECK(lost_after([](Nvs &n) { n.lose_page(); }) == None);

  // An NVS that does not answer is no proof of a first boot.
  for (const bool mark : {false, true}) {
    Nvs mute;
    (mark ? mute.mark_answer : mute.load_answer) = sn::Load::Failed;
    CHECK(keeper.begin(mute.store(), kThing, kKept) == Damaged);
    CHECK(!restore(keeper, mute, kSlot).first);
  }

  // Only the mark is gone. The record counts, and the next save marks again.
  Nvs bare;
  (void)keeper.begin(bare.store(), kThing, kMade);
  CHECK(plain(give(keeper, bare, kSlot), 1));
  bare.marked = false;
  CHECK(keeper.begin(bare.store(), kThing, kKept) == Loaded);
  CHECK(plain(give(keeper, bare, kSlot), 2) && bare.marked);

  // A record without its mark is not safe yet, so the save counts as failed.
  Nvs unmarked;
  unmarked.mark_fails = true;
  CHECK(keeper.begin(unmarked.store(), kThing, kMade) == New);
  CHECK(random_one(give(keeper, unmarked, kSlot)));
  unmarked.mark_fails = false;
  CHECK(plain(give(keeper, unmarked, kSlot + 1), 1) && unmarked.marked);

  // The base goes from 10 to 59.
  std::set<unsigned> bases;
  for (std::uint32_t random = 0; random < 200; ++random) {
    Nvs gone;
    gone.marked = true;
    (void)keeper.begin(gone.store(), kThing, kKept);
    (void)restore(keeper, gone, kSlot, std::nullopt, random);
    bases.insert(give(keeper, gone, kSlot).number);
  }
  CHECK(bases.size() == 50 && *bases.begin() == 10 && *bases.rbegin() == 59);

  // The record of another Thing.
  CHECK(keeper.begin(nvs.store(), kOther, kKept) == Damaged);
  // A factory reset starts over with an empty record for the new Thing.
  CHECK(keeper.begin(nvs.store(), kOther, kMade) == New);
  CHECK(plain(give(keeper, nvs, kSlot), 1));
}

// Names given while a folder could not be read.
void test_pending_names() {
  for (const bool lost : {false, true}) {
    Nvs nvs;
    nvs.marked = lost;
    sn::Keeper keeper;
    (void)keeper.begin(nvs.store(), kThing, kKept);
    // A second draw is above the first, and nothing is saved yet.
    CHECK(random_one(give(keeper, nvs, kSlot + 9, 7)));
    const auto second = give(keeper, nvs, kSlot + 9, 0);
    CHECK(random_one(second) && second.number == 18 && nvs.saves == 0);
    CHECK(restore(keeper, nvs, kSlot).first == !lost);
    CHECK(plain(give(keeper, nvs, kSlot + 9), 19));
    CHECK(plain(give(keeper, nvs, kSlot + 1), 1));
    CHECK(plain(give(keeper, nvs, kSlot), lost ? 10 : 1));
    CHECK(keeper.begin(nvs.store(), kThing, kKept) == sn::Found::Loaded);
    CHECK(plain(give(keeper, nvs, kSlot + 9), 20));
  }
  // A name of the pending time below the base number. Its count goes on with
  // each file, also when the card with the last one is out (#328).
  {
    Nvs nvs;
    nvs.marked = true;
    sn::Keeper keeper;
    (void)keeper.begin(nvs.store(), kThing, kKept);
    CHECK(give(keeper, nvs, kSlot, 0).number == 10);
    CHECK(keeper.restore(nvs.store(), kSlot, kSlot, 49).saved);
    CHECK(keeper.record().lost_number() == 58);
    for (unsigned number = 11; number <= 70; ++number) {
      CHECK(plain(give(keeper, nvs, kSlot), number));
      CHECK(keeper.begin(nvs.store(), kThing, kKept) == sn::Found::Loaded);
    }
  }
  // After a loss one pass over old slots needs no count, however long it is.
  sn::Record long_pass;
  long_pass.lose(kSlot, 58);
  for (Slot slot = kSlot - 96 * 60; slot <= kSlot; ++slot) {
    CHECK(long_pass.highest(slot) == 58);
    long_pass.add(slot, 59);
    CHECK(long_pass.highest(slot) == 59);
  }
  CHECK(long_pass.counts().empty() && long_pass.runs().size() == 1);
  CHECK(long_pass.highest(kSlot + 1) == 0);
  // More slots than the counts hold. The floor covers the dropped ones.
  for (const bool lost : {false, true}) {
    Nvs nvs;
    nvs.marked = lost;
    sn::Keeper keeper;
    (void)keeper.begin(nvs.store(), kThing, kKept);
    for (Slot i = 1; i <= sn::kMaxCounts + 2; ++i)
      CHECK(give(keeper, nvs, kSlot + i, 27).number == 37);
    (void)restore(keeper, nvs, kSlot);
    CHECK(plain(give(keeper, nvs, kSlot + 1), 38));
    CHECK(plain(give(keeper, nvs, kSlot + 2), 38));
    CHECK(plain(give(keeper, nvs, kSlot + sn::kMaxCounts + 2), 38));
    CHECK(plain(give(keeper, nvs, kSlot + sn::kMaxCounts + 3), 1));
  }
}

void test_random_numbers() {
  Nvs nvs;
  sn::Keeper keeper;
  (void)keeper.begin(nvs.store(), kThing, kKept); // no record yet
  // Every start is from 10 to 89, and every number of that range comes up.
  std::set<unsigned> seen;
  for (std::uint32_t random = 0; random < 1000; ++random) {
    const auto choice = keeper.choose(kSlot, random, kAllFree);
    CHECK(choice && random_one(*choice));
    seen.insert(choice->number);
  }
  CHECK(seen.size() == 80);
  // One free number is found from any start, and 90 to 99 only when no lower
  // one is left. After that the slot is used up.
  for (const unsigned free : {10U, 47U, 89U, 90U, 99U, 100U})
    for (std::uint32_t random = 0; random < 80; ++random) {
      const auto choice = keeper.choose(kSlot, random, [&](std::uint8_t n) {
        return n >= free && (free > 89 || n == free) ? sn::NameState::Free
                                                     : sn::NameState::Taken;
      });
      if (free == 100)
        CHECK(!choice && choice.error() == sn::NameError::UsedUp);
      else
        CHECK(choice && choice->random && choice->number == free);
    }
}

void test_failed_save() {
  Nvs nvs;
  sn::Keeper keeper;
  (void)keeper.begin(nvs.store(), kThing, kMade);
  CHECK(plain(give(keeper, nvs, kSlot), 1));
  nvs.save_fails = true;
  bool failed = false;
  const auto choice = keeper.choose(kSlot, 3, kAllFree);
  CHECK(choice && plain(*choice, 2));
  const auto kept =
      keeper.finish(nvs.store(), kSlot, *choice, 3, kAllFree, failed);
  CHECK(failed && kept && random_one(*kept) && kept->number == 13);
  // This boot remembers the name, and the next save carries it.
  nvs.save_fails = false;
  CHECK(plain(give(keeper, nvs, kSlot + 1), 1));
  CHECK(keeper.begin(nvs.store(), kThing, kKept) == sn::Found::Loaded);
  CHECK(plain(give(keeper, nvs, kSlot), 14));
  // A random number is always above the one the file could not take.
  nvs.save_fails = true;
  const auto high =
      keeper.finish(nvs.store(), kSlot, {.number = 88}, 500, kAllFree, failed);
  CHECK(failed && high && high->number == 89);
  const auto last =
      keeper.finish(nvs.store(), kSlot, {.number = 99}, 0, kAllFree, failed);
  CHECK(failed && !last && last.error() == sn::NameError::UsedUp);
  // A restore that cannot be saved still names files safely, and the next
  // save writes the whole record.
  Nvs full;
  full.save_fails = full.marked = true;
  CHECK(keeper.begin(full.store(), kThing, kKept) == sn::Found::Damaged);
  CHECK(!restore(keeper, full, kSlot).saved);
  CHECK(random_one(give(keeper, full, kSlot + 1)));
  full.save_fails = false;
  CHECK(plain(give(keeper, full, kSlot + 2), 1));
  CHECK(keeper.begin(full.store(), kThing, kKept) == sn::Found::Loaded);
  CHECK(plain(give(keeper, full, kSlot), 10));
  CHECK(plain(give(keeper, full, kSlot + 1), 11));
}

void test_names_on_the_card() {
  Nvs nvs;
  sn::Keeper keeper;
  (void)keeper.begin(nvs.store(), kThing, kMade);
  // 1 and 2 are on the card although the record does not know them.
  const auto two_taken = [](std::uint8_t number) {
    return number <= 2 ? sn::NameState::Taken : sn::NameState::Free;
  };
  bool failed = false;
  const auto choice = keeper.choose(kSlot, 0, two_taken);
  CHECK(choice && plain(*choice, 3));
  CHECK(plain(
      keeper.finish(nvs.store(), kSlot, *choice, 0, two_taken, failed).value(),
      3));
  CHECK(plain(give(keeper, nvs, kSlot), 4));
  const auto none = keeper.choose(
      kSlot + 1, 0, [](std::uint8_t) { return sn::NameState::Taken; });
  CHECK(!none && none.error() == sn::NameError::UsedUp);
  // A card that cannot answer proves nothing, for a random number too.
  const auto unknown = [](std::uint8_t) { return sn::NameState::Unknown; };
  const auto silent = keeper.choose(kSlot + 1, 0, unknown);
  CHECK(!silent && silent.error() == sn::NameError::Storage);
  Nvs gone;
  (void)keeper.begin(gone.store(), kThing, kKept);
  const auto old = keeper.choose(kSlot + 1, 0, unknown);
  CHECK(!old && old.error() == sn::NameError::Storage);

  // Only the root the file goes to can stop it.
  using enum sn::NameState;
  for (const auto other : {Free, Taken, Unknown}) {
    CHECK(sn::both_roots(Taken, other) == Taken);
    CHECK(sn::both_roots(Unknown, other) == Unknown);
  }
  CHECK(sn::both_roots(Free, Free) == Free);
  CHECK(sn::both_roots(Free, Taken) == Taken);
  CHECK(sn::both_roots(Free, Unknown) == Unproven);
  // The other root is bad, so the file takes a random number above the known.
  Nvs half;
  (void)keeper.begin(half.store(), kThing, kMade);
  CHECK(plain(give(keeper, half, kSlot), 1));
  const auto unproven = [](std::uint8_t number) {
    return number == 10 ? Taken : Unproven;
  };
  const auto drawn = keeper.choose(kSlot, 0, unproven);
  CHECK(drawn && random_one(*drawn) && drawn->number == 11);
  const auto kept =
      keeper.finish(half.store(), kSlot, *drawn, 0, unproven, failed);
  CHECK(!failed && kept && kept->number == 11);
  CHECK(plain(give(keeper, half, kSlot), 12)); // the root is back
  CHECK(plain(give(keeper, half, kSlot + 1), 1));
}

// ---- The file system side, on a real folder.
struct HostIo {
  std::string fail_open, fail_inspect;
  unsigned opens = 0;
  DIR *open(const char *path) {
    ++opens;
    if (!fail_open.empty() && std::string{path}.ends_with(fail_open)) {
      errno = EIO;
      return nullptr;
    }
    return ::opendir(path);
  }
  const struct dirent *read(DIR *folder) { return ::readdir(folder); }
  int close(DIR *folder) { return ::closedir(folder); }
  int inspect(const char *path, struct stat *info) {
    if (!fail_inspect.empty() && std::string{path}.ends_with(fail_inspect)) {
      errno = EIO;
      return -1;
    }
    return ::stat(path, info);
  }
};

namespace fs = std::filesystem;
void touch(const fs::path &path) {
  fs::create_directories(path.parent_path());
  std::ofstream{path} << 'x';
}

void test_name_state(const fs::path &root) {
  const auto folder = root / "state";
  fs::create_directories(folder);
  HostIo io;
  struct stat info{};
  std::array<char, opensensor::logger::paths::kPathBytes> path{};
  const auto state = [&](const char *name) {
    return sn::name_state(io, folder.c_str(), name, info,
                          std::span<char, path.size()>{path});
  };
  CHECK(state("data_1300") == sn::NameState::Free);
  for (const char *extension :
       {".parquet", ".partial", ".json", ".json.partial"}) {
    const auto file = folder / (std::string{"data_1300"} + extension);
    touch(file);
    CHECK(state("data_1300") == sn::NameState::Taken);
    CHECK(state("data_1300_02") == sn::NameState::Free);
    fs::remove(file);
  }
  touch(folder / "data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-0.parquet");
  CHECK(state("data_1300") == sn::NameState::Free);
  io.fail_inspect = "data_1300.json";
  CHECK(state("data_1300") == sn::NameState::Unknown);
  // A folder that is not there yet holds no name.
  CHECK(sn::name_state(io, (folder / "none").c_str(), "data_1300", info,
                       std::span<char, path.size()>{path}) ==
        sn::NameState::Unknown);
  io.fail_inspect.clear();
  CHECK(sn::name_state(io, (folder / "none").c_str(), "data_1300", info,
                       std::span<char, path.size()>{path}) ==
        sn::NameState::Free);
}

void test_newest_slot(const fs::path &root) {
  const auto card = root / "newest";
  const auto find = [&](HostIo &io) {
    sn::NewestSlot newest{io};
    return newest.find(card.c_str(), kThing);
  };
  HostIo io;
  CHECK(find(io) && !*find(io)); // no folder of this Thing
  const auto thing = card / (std::string{"thing="} + kThing);
  touch(thing / "year=2026/month=10/day=23/data_2345.parquet");
  touch(thing / "year=2026/month=10/day=24/data_1300_02.parquet");
  touch(thing / "year=2026/month=10/day=24/data_1300.parquet");
  touch(thing / "year=2026/month=09/day=30/data_2300.parquet");
  touch(thing / "year=2025/month=12/day=31/data_2300.parquet");
  touch(card / (std::string{"thing="} + kOther) /
        "year=2027/month=01/day=01/data_0000.parquet");
  // These are no finished dated file.
  touch(thing / "year=2026/month=10/day=24/data_1500.partial");
  touch(thing / "year=2026/month=10/day=24/data_1500.json");
  touch(thing / "unsynced/boot=x/data_unsynced_1.parquet");
  fs::create_directories(thing / "year=2026/month=11/day=02");
  fs::create_directories(thing / "year=2099");
  CHECK(find(io) == kSlot);
  // A name of another form is no data file.
  touch(thing / "year=2026/month=10/day=24" /
        "data_1410_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-0.parquet");
  CHECK(find(io) == kSlot);
  // A clock that was ahead wins, and then the older years are not read.
  touch(thing / "year=2099/month=02/day=28/data_0015.parquet");
  io.opens = 0;
  CHECK(
      find(io) ==
      sn::slot_of(opensensor::utc::days_from_civil(2099, 2, 28) * 86400 + 900));
  CHECK(io.opens == 4);
  // A folder that cannot be read is an error, never "nothing there".
  io.fail_open = "month=02";
  CHECK(!find(io) && find(io).error() == EIO);
}

// ---- Each case of the record, on stores that keep every name they got.
struct Board {
  using Files = std::set<std::pair<Slot, unsigned>>;
  Nvs nvs;
  sn::Keeper keeper;
  std::map<int, Files> stores; // finished files by store
  std::map<int, Files> suspects;
  Files given, since_loss, since_boot;
  // `again` counts the names given twice since the last loss, with those of
  // the boot that waited for the new record.
  unsigned twice = 0, again = 0, used_up = 0, random_names = 0, files = 0;
  std::mt19937 draw{1};
  int store = 0;
  bool root_fails = false; // the root the file does not go to

  enum class Cut { None, BeforeSave, BeforeRename };

  sn::Found start(oslogger::thing_id::Origin origin = kKept) {
    since_boot.clear();
    return keeper.begin(nvs.store(), kThing, origin);
  }
  void restore_if_pending(Slot now) {
    if (!keeper.pending() || root_fails)
      return;
    std::optional<Slot> newest;
    for (const int root : {store, 3}) // the card in the slot and the flash
      for (const auto &[slot, number] : stores[root])
        newest = std::max(newest, std::optional{slot});
    if (!keeper.restore(nvs.store(), now, newest, draw()).first)
      since_loss = since_boot;
  }
  // The number of the file, 0 when the slot is used up and -1 for a file that
  // never finished.
  int file(Slot slot, Slot now, Cut cut = Cut::None) {
    restore_if_pending(now);
    const auto state = [&](std::uint8_t n) {
      const std::pair key{slot, unsigned{n}};
      return stores[store].contains(key) || suspects[store].contains(key) ||
                     stores[3].contains(key)
                 ? sn::NameState::Taken
             : root_fails ? sn::NameState::Unproven
                          : sn::NameState::Free;
    };
    const auto choice = keeper.choose(slot, draw(), state);
    if (cut == Cut::BeforeSave)
      return -1;
    used_up += !choice;
    if (!choice)
      return 0;
    bool failed = false;
    const auto kept =
        keeper.finish(nvs.store(), slot, *choice, draw(), state, failed);
    if (cut == Cut::BeforeRename)
      return -1;
    if (!kept)
      return 0;
    ++files;
    random_names += kept->random;
    twice += !given.insert({slot, kept->number}).second;
    again += !since_loss.insert({slot, kept->number}).second;
    since_boot.insert({slot, kept->number});
    stores[store].insert({slot, kept->number});
    return kept->number;
  }
  int file(Slot slot) { return file(slot, slot); }
};

void test_cases() {
  using Cut = Board::Cut;
  { // FLUSH, a restart and a card swap in one slot.
    Board board;
    (void)board.start(kMade);
    CHECK(board.file(kSlot) == 1 && board.file(kSlot) == 2);
    CHECK(board.start() == sn::Found::Loaded);
    CHECK(board.file(kSlot) == 3);
    board.store = 1; // the card is empty, the record is not
    CHECK(board.file(kSlot) == 4);
    board.store = 0;
    CHECK(board.file(kSlot) == 5 && board.file(kSlot + 1) == 1);
    board.store = 3; // the flash
    CHECK(board.file(kSlot + 1) == 2);
    CHECK(board.twice == 0 && board.random_names == 0);
  }
  { // Cuts. Before the save the name is still free. After it, it is skipped.
    Board board;
    (void)board.start(kMade);
    CHECK(board.file(kSlot, kSlot, Cut::BeforeSave) == -1);
    (void)board.start();
    CHECK(board.file(kSlot) == 1);
    CHECK(board.file(kSlot, kSlot, Cut::BeforeRename) == -1);
    (void)board.start();
    CHECK(board.file(kSlot) == 3);
    (void)board.start(); // a cut after the rename changes nothing
    CHECK(board.file(kSlot) == 4 && board.twice == 0);
  }
  { // A crosslink suspect stays in place and keeps its name.
    Board board;
    (void)board.start(kMade);
    board.suspects[0].insert({kSlot, 1});
    CHECK(board.file(kSlot) == 2);
  }
  { // The clock was far ahead, then right, then set back.
    Board board;
    (void)board.start(kMade);
    CHECK(board.file(kSlot) == 1);
    CHECK(board.file(kSlot + 90000) == 1 && board.file(kSlot + 90001) == 1);
    CHECK(board.file(kSlot + 1) == 1 && board.file(kSlot + 2) == 1);
    CHECK(board.file(kSlot) == 2);
    CHECK(board.file(kSlot + 90000) == 2);
    CHECK(board.twice == 0 && board.random_names == 0);
  }
  { // The record is lost, the Thing is not. The card holds a later file.
    Board board;
    (void)board.start(kMade);
    CHECK(board.file(kSlot + 10) == 1 && board.file(kSlot) == 1);
    board.nvs.blob.reset();
    CHECK(board.start() == sn::Found::Damaged);
    const int base = board.file(kSlot);
    CHECK(base >= 10 && base <= 59 && board.file(kSlot + 10) == base);
    CHECK(board.file(kSlot) == base + 1);
    CHECK(board.file(kSlot + 11) == 1 && board.twice == 0);
    CHECK(board.random_names == 0);
  }
  { // The first boot after the update. Rows held before the first UTC get a
    // file of their own older slot.
    Board board;
    CHECK(board.start() == sn::Found::None);
    CHECK(board.file(kSlot - 1, kSlot) == 1 && board.file(kSlot) == 1);
    CHECK(board.file(kSlot) == 2 && board.file(kSlot + 1) == 1);
  }
  { // Past 99.
    Board board;
    (void)board.start(kMade);
    for (int i = 1; i <= 99; ++i)
      CHECK(board.file(kSlot) == i);
    CHECK(board.file(kSlot) == 0 && board.file(kSlot) == 0);
    CHECK(board.file(kSlot + 1) == 1 && board.twice == 0);
  }
}

// The model of the decision record on the real code: three cards and the
// flash, restarts, clock jumps, cuts and failed saves, with fault rates far
// above a real board. It starts from a new Thing, from the first boot after an
// update, or from a board that wrote files for ten days and then lost its
// record. `damage` also loses the record at random.
enum class Start { New, Updated, Lost };
struct Totals {
  unsigned files = 0, twice = 0, again = 0, random_names = 0, used_up = 0;
};
void lose_record(Board &board, unsigned how) {
  if (how == 0)
    board.nvs.blob.reset();
  else if (how == 1)
    board.nvs.blob->at(board.draw() % sn::kBlobBytes) ^= 0x40;
  else
    board.nvs.lose_page();
}
// With `waits` a root cannot be read at first, so the new record waits while
// the board writes files on two cards. The run then passes the same slots
// again.
Totals random_worlds(unsigned worlds, Start from, bool damage, double rate,
                     bool waits = false) {
  Totals totals;
  for (unsigned seed = 0; seed < worlds; ++seed) {
    std::mt19937 random{seed};
    const auto chance = [&](double p) {
      return std::uniform_real_distribution<>{}(random) < p;
    };
    const auto within = [&](int low, int high) {
      return std::uniform_int_distribution<>{low, high}(random);
    };
    Board board;
    board.draw.seed(seed + 1000);
    std::int64_t minute = 30'000'000, offset = 0;
    CHECK(board.start(from == Start::Updated ? kKept : kMade) ==
          (from == Start::Updated ? sn::Found::None : sn::Found::New));
    if (from == Start::Lost) {
      for (int step = 0; step < 960; ++step, minute += 15) {
        if (step % 100 == 0)
          board.store = within(0, 3);
        for (int files = within(1, 3); files > 0; --files)
          CHECK(board.file(static_cast<Slot>(minute / 15)) > 0);
      }
      lose_record(board, seed % 3);
      CHECK(board.start() ==
            (seed % 3 == 2 ? sn::Found::None : sn::Found::Damaged));
      board.random_names = 0;
    }
    if (waits) {
      board.root_fails = true;
      for (int step = within(1, 60); step > 0; --step) {
        board.store = within(0, 1);
        CHECK(board.file(static_cast<Slot>(minute / 15 + within(0, 20))) >= 10);
      }
      board.root_fails = false;
      CHECK(board.keeper.pending());
      // Restores the record, so a restart from here on finds it.
      CHECK(board.file(static_cast<Slot>(minute / 15)) > 0);
      board.random_names = 0;
    }
    for (int step = 0; step < 3000; ++step) {
      const auto slot = static_cast<Slot>((minute + offset) / 15);
      if (damage && board.nvs.blob && chance(0.0002 * rate)) {
        lose_record(board, static_cast<unsigned>(within(0, 2)));
        CHECK(board.start() != sn::Found::Loaded);
      }
      board.nvs.save_fails = chance(0.0005 * rate);
      if (chance(0.004 * rate)) { // a cut, then a restart
        (void)board.file(slot, slot,
                         chance(0.5) ? Board::Cut::BeforeSave
                                     : Board::Cut::BeforeRename);
        board.nvs.save_fails = false;
        CHECK(damage || step == 0 || board.start() == sn::Found::Loaded);
        if (damage || step == 0)
          (void)board.start();
        minute += within(0, 3);
        continue;
      }
      (void)board.file(slot);
      const auto event = std::uniform_real_distribution<>{}(random) / rate;
      if (event < 0.03) { // FLUSH
        minute += within(0, 3);
      } else if (event < 0.05) { // restart
        board.nvs.save_fails = false;
        // A restore whose save failed is lost with the restart.
        CHECK(damage || step == 0 || board.start() == sn::Found::Loaded);
        if (damage || step == 0)
          (void)board.start();
        minute += within(0, 3);
      } else if (event < 0.06) { // another card, or the flash
        board.store = within(0, 3);
        minute += within(0, 5);
      } else if (event < 0.07) { // the clock jumps, or is right again
        constexpr int kJumps[] = {-3, -20, -90, -1440, 30, 600, 1440};
        const auto jump = within(0, 9);
        offset = jump < 7 ? offset + kJumps[jump] : 0;
      } else if (event < 0.075) { // off for some hours or days
        minute += within(60, 4000);
      } else {
        minute += 15;
      }
    }
    totals.files += board.files;
    totals.twice += board.twice;
    totals.again += board.again;
    totals.random_names += board.random_names;
    totals.used_up += board.used_up;
  }
  return totals;
}
Totals report(const char *name, const Totals &all) {
  std::printf("slot names, %s: %u files, %u twice, %u of them since the last "
              "loss, %u random numbers, %u without a number\n",
              name, all.files, all.twice, all.again, all.random_names,
              all.used_up);
  return all;
}

// One old day is passed `passes` times on two cards, with every save working.
void test_old_day_twice() {
  const auto run = [](Start from, unsigned passes) {
    Totals all;
    for (unsigned seed = 0; seed < 300; ++seed) {
      Board board;
      board.draw.seed(seed);
      (void)board.start(from == Start::Updated ? kKept : kMade);
      if (from == Start::Lost) {
        // The day was there before the loss, on a third card.
        for (Slot slot = kSlot - 96; slot <= kSlot; ++slot)
          CHECK(board.file(slot, kSlot) == 1);
        board.nvs.blob.reset();
        CHECK(board.start() == sn::Found::Damaged);
      }
      for (unsigned pass = 0; pass < passes; ++pass) {
        board.store = 1 + static_cast<int>(pass % 2);
        for (Slot slot = kSlot - 96; slot < kSlot; ++slot)
          CHECK(board.file(slot, kSlot) > 0);
      }
      all.files += board.files;
      all.twice += board.twice;
      all.again += board.again;
      all.random_names += board.random_names;
    }
    return all;
  };
  CHECK(report("an old day twice, new Thing", run(Start::New, 2)).twice == 0);
  CHECK(
      report("an old day twice, updated board", run(Start::Updated, 2)).twice ==
      0);
  CHECK(report("an old day twice, lost record", run(Start::Lost, 2)).twice ==
        0);
  // Ten passes fit above the highest base number.
  const auto ten =
      report("an old day ten times, lost record", run(Start::Lost, 10));
  CHECK(ten.twice == 0 && ten.used_up == 0);
}

void test_random_run() {
  // Fault rates of the model in record 0007, and ten times as many. The record
  // stays intact, and a new Thing and an updated board repeat no name.
  for (const auto from : {Start::New, Start::Updated})
    for (const double rate : {0.1, 1.0}) {
      const auto intact =
          report(from == Start::New ? "new Thing" : "updated board",
                 random_worlds(150, from, false, rate));
      CHECK(intact.files > 400000);
      CHECK(intact.twice == 0 && intact.used_up == 0);
      // Only a failed save needs one.
      CHECK(intact.random_names > 0);
      CHECK(intact.random_names * 1000 < intact.files);
    }
  // The record was lost once, or is lost at random. Names from before a loss
  // can repeat. None that was given since does.
  const auto once =
      report("record lost once", random_worlds(150, Start::Lost, false, 1.0));
  CHECK(once.again == 0 && once.used_up == 0);
  CHECK(once.twice * 1000 < once.files);
  // The same, while the new record first had to wait for a root.
  for (const auto from : {Start::Updated, Start::Lost}) {
    const auto waited =
        report(from == Start::Lost ? "lost record that waited"
                                   : "updated board that waited",
               random_worlds(150, from, false, 1.0, true));
    CHECK(waited.files > 400000 && waited.again == 0);
    CHECK(waited.used_up * 1000 < waited.files);
  }
  const auto damaged = report("record lost at random",
                              random_worlds(150, Start::New, true, 1.0));
  CHECK(damaged.again == 0 && damaged.used_up == 0);
  CHECK(damaged.twice * 1000 < damaged.files);
}
} // namespace

int main(int argc, char **argv) {
  CHECK(argc == 2);
  const fs::path root{argv[1]};
  test_names();
  test_record_rules();
  test_full_runs_join_the_nearest();
  test_full_counts_raise_the_floor();
  test_blob();
  test_missing_record();
  test_pending_names();
  test_random_numbers();
  test_failed_save();
  test_names_on_the_card();
  test_name_state(root);
  test_newest_slot(root);
  test_cases();
  test_old_day_twice();
  test_random_run();
}
