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
constexpr const char *kOther = "7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46";
constexpr const char *kBoot = "0f3a9c2e5b7d41e8a6c3f0b2d9e4a713";
// 2026-10-24 13:00 UTC.
constexpr std::int64_t kNoon = 1792846800;
constexpr Slot kSlot = sn::slot_of(kNoon);
static_assert(kNoon % 86400 == 13 * 3600);

// ---- The two name forms.
static_assert(dn::is_slot("data_1300") && dn::is_slot("data_2345_99"));
static_assert(dn::parse("data_1300")->number == 1);
static_assert(dn::parse("data_1315_02")->number == 2);
static_assert(dn::parse("data_1315_02")->minute == 13 * 60 + 15);
static_assert(!dn::parse("data_1300_01") && !dn::parse("data_1300_1"));
static_assert(!dn::parse("data_1300_00") && !dn::parse("data_1300_100"));
static_assert(!dn::parse("data_1310") && !dn::parse("data_2400"));
static_assert(!dn::parse("data_1360") && !dn::parse("data_1300_"));
static_assert(!dn::parse("data_1300-02") && !dn::parse("data_130"));
static_assert(!dn::parse("data_unsynced") && !dn::parse("Data_1300"));
constexpr std::string_view kBootName =
    "data_1310_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-7";
static_assert(dn::parse(kBootName)->form == dn::Form::Boot);
static_assert(dn::parse(kBootName)->minute == 13 * 60 + 10);
static_assert(dn::parse(kBootName)->number == 0);
static_assert(dn::parse(kBootName)->boot == kBoot);
static_assert(dn::parse(kBootName)->first == "2881");
static_assert(dn::parse(kBootName)->last == "2970");
static_assert(dn::parse(kBootName)->counter == "7");
static_assert(!dn::parse("data_1310_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-7"));
static_assert(
    !dn::parse("data_1310_0F3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-7"));
static_assert(!dn::parse("data_1310_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-"));
static_assert(!dn::parse("data_1310_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_-2-3"));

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
      CHECK(name && name->form == dn::Form::Slot);
      CHECK(name->number == number && name->minute == (slot - midnight) * 15);
      const auto file = text + ".parquet";
      CHECK(before < file);
      before = file;
    }
}

// ---- NVS with every way to fail.
struct Nvs {
  std::optional<std::vector<std::uint8_t>> blob;
  bool save_fails = false;
  unsigned saves = 0;
  sn::Store store() {
    return {
        this,
        [](void *context, std::span<std::uint8_t, sn::kBlobBytes> out,
           std::size_t &length) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (!nvs.blob || nvs.blob->size() > out.size())
            return false;
          length = nvs.blob->size();
          std::copy(nvs.blob->begin(), nvs.blob->end(), out.begin());
          return true;
        },
        [](void *context, std::span<const std::uint8_t, sn::kBlobBytes> in) {
          auto &nvs = *static_cast<Nvs *>(context);
          if (nvs.save_fails)
            return false;
          ++nvs.saves;
          nvs.blob.emplace(in.begin(), in.end());
          return true;
        }};
  }
};

constexpr auto kAllFree = [](std::uint8_t) { return sn::NameState::Free; };
constexpr auto kNoFile = [] { return false; };

// Gives one file of `slot` its name, as create_file() and finalize_file() do.
// 0 is the boot name.
unsigned give(sn::Keeper &keeper, Nvs &nvs, Slot slot) {
  bool failed = false;
  return keeper
      .finish(nvs.store(), slot, keeper.choose(slot, kAllFree), kNoFile, failed)
      .value_or(0);
}

void test_record_rules() {
  sn::Record record;
  CHECK(record.next(kSlot) == 1 && !record.used(kSlot));
  record.add(kSlot, 1);
  CHECK(record.next(kSlot) == 2);
  record.add(kSlot, 2);
  CHECK(record.next(kSlot) == 3);
  CHECK(record.next(kSlot + 1) == 1);
  // 99 is the last number.
  record.add(kSlot, 98);
  CHECK(record.next(kSlot) == 99);
  record.add(kSlot, 99);
  CHECK(!record.next(kSlot));
  // A lower number never takes a higher one back.
  record.add(kSlot, 3);
  CHECK(!record.next(kSlot));
  // Slots in a row are one run, also when they come backwards.
  sn::Record run;
  for (const Slot slot : {5U, 6U, 4U, 9U, 8U})
    run.add(slot, 1);
  CHECK(run.runs().size() == 2);
  run.add(7, 1);
  CHECK(run.runs().size() == 1);
  CHECK(run.runs()[0].first == 4 && run.runs()[0].last == 9);
  CHECK(run.next(3) == 1 && run.next(10) == 1 && run.next(7) == 2);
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
  CHECK(record.next(401) == 2);
  for (const Slot slot : {100U, 200U, 300U, 400U, 403U, 500U, 600U, 700U, 800U})
    CHECK(record.used(slot) && record.next(slot) == 2);
  CHECK(record.next(150) == 1);
}

void test_full_counts_raise_the_floor() {
  sn::Record record;
  // 32 slots with two files, but the oldest one has three.
  for (Slot slot = 1000; slot < 1000 + sn::kMaxCounts; ++slot)
    record.add(slot, slot == 1000 ? 3 : 2);
  CHECK(record.counts().size() == sn::kMaxCounts && !record.floor());
  record.add(2000, 2);
  // The smallest number goes, the oldest slot first, so 1001 and not 1000.
  CHECK(record.counts().size() == sn::kMaxCounts && record.floor() == 1001U);
  CHECK(record.next(1000) == 4); // still counted
  CHECK(!record.next(1001));     // unknown, so the boot name
  CHECK(record.next(1002) == 3);
  CHECK(record.next(2000) == 3); // the slot in use never goes
  // Used, not counted and not after the floor may have any number of files.
  record.add(900, 1);
  CHECK(!record.next(900));
  record.add(1500, 1);
  CHECK(record.next(1500) == 2);
  CHECK(record.next(899) == 1); // never used
  // A slot in use that is older than all others stays too.
  record.add(10, 2);
  CHECK(record.next(10) == 3 && record.floor() == 1002U);
}

void test_blob() {
  sn::Record record;
  for (Slot slot = 0; slot < 60; ++slot)
    record.add(kSlot + slot * 3, slot % 3 == 0 ? 5 : 2);
  const auto thing = sn::thing_bytes(kThing);
  std::array<std::uint8_t, sn::kBlobBytes> blob{};
  record.encode(thing, blob);
  const auto back = sn::Record::decode(thing, blob);
  CHECK(back && back->floor() == record.floor());
  CHECK(back->runs().size() == record.runs().size());
  for (Slot slot = kSlot - 2; slot < kSlot + 200; ++slot)
    CHECK(back->next(slot) == record.next(slot));
  // One flipped bit anywhere, another size or another Thing is damage.
  for (std::size_t i = 0; i < blob.size(); ++i) {
    auto bad = blob;
    bad[i] ^= 0x10;
    CHECK(!sn::Record::decode(thing, bad));
  }
  CHECK(!sn::Record::decode(thing, std::span(blob).first(blob.size() - 1)));
  CHECK(!sn::Record::decode(sn::thing_bytes(kOther), blob));
  // Content add() cannot produce is damage too, with a good CRC.
  const auto sealed = [&](std::size_t at, std::uint8_t value) {
    auto bad = blob;
    bad[at] = value;
    opensensor::sync::put_u32(
        bad.data() + bad.size() - 4,
        opensensor::crc::crc32({bad.data(), bad.size() - 4}));
    return sn::Record::decode(thing, bad).has_value();
  };
  CHECK(sealed(4, blob[4]));
  CHECK(!sealed(0, 2));                      // version
  CHECK(!sealed(1, sn::kMaxRuns + 1));       // run count
  CHECK(!sealed(2, sn::kMaxCounts + 1));     // entry count
  CHECK(!sealed(sn::kBlobBytes - 5, 1));     // number 1 is never counted
  CHECK(!sealed(sn::kBlobBytes - 5, 100));   // past 99
  CHECK(!sealed(4 + 16 + 4 + 3, 0xff));      // first run after its end
  CHECK(!sealed(4 + 16 + 4 + 64 + 3, 0xff)); // counted slot in no run
  std::array<std::uint8_t, sn::kThingBytes> want = {
      0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x49, 0x78,
      0x86, 0x95, 0xa4, 0xb3, 0xc2, 0xd1, 0xe0, 0xf0};
  CHECK(thing == want);
}

void test_missing_record() {
  // A new Thing starts empty and saves at once, so a restart before its first
  // file does not look like a lost record.
  Nvs nvs;
  sn::Keeper keeper;
  CHECK(keeper.begin(nvs.store(), kThing, true) == sn::Found::New);
  CHECK(nvs.saves == 1 && !keeper.damaged());
  CHECK(keeper.begin(nvs.store(), kThing, false) == sn::Found::Loaded);
  CHECK(give(keeper, nvs, kSlot) == 1);

  // An old Thing without a record is damaged until restore().
  Nvs lost;
  CHECK(keeper.begin(lost.store(), kThing, false) == sn::Found::Damaged);
  CHECK(keeper.damaged() && !keeper.choose(kSlot, kAllFree));
  CHECK(!keeper.take(lost.store(), kSlot, 1) && lost.saves == 0);
  CHECK(keeper.restore(lost.store(), kSlot) && !keeper.damaged());
  CHECK(give(keeper, lost, kSlot) == 0);
  CHECK(give(keeper, lost, kSlot - 500) == 0);
  CHECK(give(keeper, lost, kSlot + 1) == 1);
  CHECK(give(keeper, lost, kSlot + 1) == 2);
  CHECK(keeper.begin(lost.store(), kThing, false) == sn::Found::Loaded);
  CHECK(give(keeper, lost, kSlot) == 0 && give(keeper, lost, kSlot + 1) == 3);

  // A blob of the wrong size, a damaged one and one of another Thing too.
  Nvs small;
  small.blob.emplace(20, std::uint8_t{1});
  CHECK(keeper.begin(small.store(), kThing, false) == sn::Found::Damaged);
  lost.blob->at(30) ^= 1;
  CHECK(keeper.begin(lost.store(), kThing, false) == sn::Found::Damaged);
  CHECK(keeper.begin(nvs.store(), kOther, false) == sn::Found::Damaged);
  // A factory reset starts over with an empty record for the new Thing.
  CHECK(keeper.begin(nvs.store(), kOther, true) == sn::Found::New);
  CHECK(give(keeper, nvs, kSlot) == 1);
}

void test_failed_save() {
  Nvs nvs;
  sn::Keeper keeper;
  (void)keeper.begin(nvs.store(), kThing, true);
  nvs.save_fails = true;
  bool failed = false;
  const auto number = keeper.choose(kSlot, kAllFree);
  CHECK(number == 1);
  CHECK(!keeper.finish(nvs.store(), kSlot, number, kNoFile, failed) && failed);
  // The name went to no file, so the next one still gets it.
  nvs.save_fails = false;
  CHECK(give(keeper, nvs, kSlot) == 1);
  CHECK(give(keeper, nvs, kSlot) == 2);
  // A restore that cannot be saved still names files safely, and the next
  // save writes the whole record.
  Nvs full;
  full.save_fails = true;
  CHECK(keeper.begin(full.store(), kThing, false) == sn::Found::Damaged);
  CHECK(!keeper.restore(full.store(), kSlot));
  CHECK(give(keeper, full, kSlot + 1) == 0);
  full.save_fails = false;
  CHECK(give(keeper, full, kSlot + 1) == 1);
  CHECK(keeper.begin(full.store(), kThing, false) == sn::Found::Loaded);
  CHECK(give(keeper, full, kSlot) == 0);
}

void test_names_on_the_card() {
  Nvs nvs;
  sn::Keeper keeper;
  (void)keeper.begin(nvs.store(), kThing, true);
  // 1 and 2 are on the card although the record does not know them.
  const auto two_taken = [](std::uint8_t number) {
    return number <= 2 ? sn::NameState::Taken : sn::NameState::Free;
  };
  bool failed = false;
  const auto number = keeper.choose(kSlot, two_taken);
  CHECK(number == 3);
  CHECK(keeper.finish(nvs.store(), kSlot, number, kNoFile, failed) == 3);
  CHECK(give(keeper, nvs, kSlot) == 4);
  CHECK(!keeper.choose(kSlot + 1,
                       [](std::uint8_t) { return sn::NameState::Taken; }));
  // A card that cannot answer proves nothing.
  CHECK(!keeper.choose(kSlot + 1,
                       [](std::uint8_t) { return sn::NameState::Unknown; }));
  // The name appeared between create and close. No record, no error.
  const auto saves = nvs.saves;
  CHECK(!keeper.finish(nvs.store(), kSlot + 1, 1, [] { return true; }, failed));
  CHECK(!failed && nvs.saves == saves);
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
  // A boot name counts, whatever its window was.
  touch(thing / "year=2026/month=10/day=24" /
        "data_1410_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-0.parquet");
  CHECK(find(io) == kSlot + 4);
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
  std::set<std::pair<Slot, unsigned>> given;
  unsigned twice = 0, boot_names = 0, files = 0;
  int store = 0;

  enum class Cut { None, BeforeSave, BeforeRename };

  sn::Found start(bool new_thing = false) {
    return keeper.begin(nvs.store(), kThing, new_thing);
  }
  void restore_if_damaged(Slot now) {
    if (!keeper.damaged())
      return;
    Slot top = now;
    for (const auto &[slot, number] : stores[store])
      top = std::max(top, slot);
    for (const auto &[slot, number] : stores[3]) // the flash
      top = std::max(top, slot);
    (void)keeper.restore(nvs.store(), top);
  }
  // The number, 0 for a boot name and -1 for a file that never finished.
  int file(Slot slot, Slot now, Cut cut = Cut::None) {
    restore_if_damaged(now);
    const auto number = keeper.choose(slot, [&](std::uint8_t n) {
      const std::pair key{slot, unsigned{n}};
      return stores[store].contains(key) || suspects[store].contains(key) ||
                     stores[3].contains(key)
                 ? sn::NameState::Taken
                 : sn::NameState::Free;
    });
    if (cut == Cut::BeforeSave)
      return -1;
    bool failed = false;
    const auto kept = keeper.finish(nvs.store(), slot, number, kNoFile, failed);
    if (cut == Cut::BeforeRename)
      return -1;
    ++files;
    if (!kept) {
      ++boot_names;
      return 0;
    }
    twice += !given.insert({slot, *kept}).second;
    stores[store].insert({slot, *kept});
    return *kept;
  }
  int file(Slot slot) { return file(slot, slot); }
};

void test_cases() {
  using Cut = Board::Cut;
  { // FLUSH, a restart and a card swap in one slot.
    Board board;
    (void)board.start(true);
    CHECK(board.file(kSlot) == 1 && board.file(kSlot) == 2);
    CHECK(board.start() == sn::Found::Loaded);
    CHECK(board.file(kSlot) == 3);
    board.store = 1; // the card is empty, the record is not
    CHECK(board.file(kSlot) == 4);
    board.store = 0;
    CHECK(board.file(kSlot) == 5 && board.file(kSlot + 1) == 1);
    board.store = 3; // the flash
    CHECK(board.file(kSlot + 1) == 2);
    CHECK(board.twice == 0 && board.boot_names == 0);
  }
  { // Cuts. Before the save the name is still free. After it, it is skipped.
    Board board;
    (void)board.start(true);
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
    (void)board.start(true);
    board.suspects[0].insert({kSlot, 1});
    CHECK(board.file(kSlot) == 2);
  }
  { // The clock was far ahead, then right, then set back.
    Board board;
    (void)board.start(true);
    CHECK(board.file(kSlot) == 1);
    CHECK(board.file(kSlot + 90000) == 1 && board.file(kSlot + 90001) == 1);
    CHECK(board.file(kSlot + 1) == 1 && board.file(kSlot + 2) == 1);
    CHECK(board.file(kSlot) == 2);
    CHECK(board.file(kSlot + 90000) == 2);
    CHECK(board.twice == 0 && board.boot_names == 0);
  }
  { // The record is lost, the Thing is not. The card holds a later file.
    Board board;
    (void)board.start(true);
    CHECK(board.file(kSlot + 10) == 1 && board.file(kSlot) == 1);
    board.nvs.blob.reset();
    CHECK(board.start() == sn::Found::Damaged);
    CHECK(board.file(kSlot) == 0 && board.file(kSlot + 10) == 0);
    CHECK(board.file(kSlot + 11) == 1 && board.twice == 0);
  }
  { // Rows held before the first UTC get a file of their own older slot.
    Board board;
    board.nvs.blob.reset();
    (void)board.start();
    CHECK(board.file(kSlot - 1, kSlot) == 0 && board.file(kSlot) == 0);
    CHECK(board.file(kSlot + 1) == 1);
  }
  { // The update of a board that has boot names on its card.
    Board board;
    CHECK(board.start() == sn::Found::Damaged);
    CHECK(board.file(kSlot) == 0 && board.file(kSlot + 1) == 1);
    CHECK(board.boot_names == 1);
  }
  { // Past 99.
    Board board;
    (void)board.start(true);
    for (int i = 1; i <= 99; ++i)
      CHECK(board.file(kSlot) == i);
    CHECK(board.file(kSlot) == 0 && board.file(kSlot) == 0);
    CHECK(board.file(kSlot + 1) == 1 && board.twice == 0);
  }
}

// The model of the decision record on the real code: three cards and the
// flash, restarts, clock jumps, cuts and failed saves, with fault rates far
// above a real board. `damage` also loses the record at random.
struct Totals {
  unsigned files = 0, twice = 0, boot_names = 0;
};
Totals random_worlds(unsigned worlds, bool damage, double rate) {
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
    (void)board.start(true);
    std::int64_t minute = 30'000'000, offset = 0;
    for (int step = 0; step < 3000; ++step) {
      const auto slot = static_cast<Slot>((minute + offset) / 15);
      if (damage && chance(0.0002 * rate)) {
        if (chance(0.5))
          board.nvs.blob.reset();
        else
          board.nvs.blob->at(
              static_cast<std::size_t>(within(0, sn::kBlobBytes - 1))) ^= 0x40;
        CHECK(board.start() == sn::Found::Damaged);
      }
      board.nvs.save_fails = chance(0.0005 * rate);
      if (chance(0.004 * rate)) { // a cut, then a restart
        (void)board.file(slot, slot,
                         chance(0.5) ? Board::Cut::BeforeSave
                                     : Board::Cut::BeforeRename);
        board.nvs.save_fails = false;
        CHECK(board.start() == sn::Found::Loaded);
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
        CHECK(damage || board.start() == sn::Found::Loaded);
        if (damage)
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
    totals.boot_names += board.boot_names;
  }
  return totals;
}

void test_random_run() {
  // Fault rates of the model in record 0007, and ten times as many.
  for (const double rate : {0.1, 1.0}) {
    const auto intact = random_worlds(150, false, rate);
    std::printf("slot names, record intact, rate %.1f: %u files, %u twice, "
                "%u boot names\n",
                rate, intact.files, intact.twice, intact.boot_names);
    CHECK(intact.files > 400000);
    CHECK(intact.twice == 0);
    // Boot names stay rare at the lower rate.
    CHECK(intact.boot_names > 0);
    CHECK(rate > 0.5 || intact.boot_names * 1000 < intact.files);
  }
  // With the record lost at random one hole is left, a clock that was ahead
  // and the file of that time on another card.
  const auto damaged = random_worlds(150, true, 1.0);
  std::printf("slot names, record lost at random: %u files, %u twice, "
              "%u boot names\n",
              damaged.files, damaged.twice, damaged.boot_names);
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
  test_failed_save();
  test_names_on_the_card();
  test_name_state(root);
  test_newest_slot(root);
  test_cases();
  test_random_run();
}
