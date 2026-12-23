// LIST_SINCE policy on a real directory tree. Proves the incremental walk
// reads a bounded number of entries on a 5000+ file archive, and still finds
// every file a later boot or a moved clock adds.

#include <os_logger_list_merge.h>
#include <os_logger_list_since.h>

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <sys/stat.h>

namespace ls = opensensor::logger::list_since;
namespace list_merge = opensensor::logger::list_merge;
using opensensor::logger::detail::DirectoryWalk;

namespace {

// POSIX IO that counts every directory entry read.
struct CountingIO {
  unsigned opened = 0, reads = 0;
  DIR *open(const char *path) {
    DIR *directory = opendir(path);
    if (directory)
      ++opened;
    return directory;
  }
  const struct dirent *read(DIR *directory) {
    ++reads;
    return readdir(directory);
  }
  int inspect(const char *path, struct stat *info) { return stat(path, info); }
  int close(DIR *directory) { return closedir(directory); }
};

std::filesystem::path root_path;
const char *kThing = "11111111-2222-3333-4444-555555555555";

std::string thing_dir() { return std::string("thing=") + kThing; }

// Creates a file and returns its name relative to the archive root.
std::string touch(const std::string &relative) {
  const auto path = root_path / relative;
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path) << "x";
  return relative;
}

std::string dated(unsigned year, unsigned month, unsigned day, unsigned slot) {
  char name[200];
  std::snprintf(name, sizeof(name),
                "%s/year=%04u/month=%02u/day=%02u/data_%02u%02u.parquet",
                thing_dir().c_str(), year, month, day, slot / 4, slot % 4 * 15);
  return name;
}

struct Listing {
  std::set<std::string> names;
  unsigned reads = 0;
};

Listing run(const ls::Plan &plan, unsigned budget = 32) {
  CountingIO io;
  ls::IncrementalWalk<CountingIO> walk;
  const std::string root = root_path.string();
  Listing out;
  [[maybe_unused]] const bool begun =
      walk.begin(io, root.c_str(), kThing, plan);
  assert(begun);
  auto visit = [&](const char *name, const struct stat &info) {
    if (S_ISREG(info.st_mode)) {
      [[maybe_unused]] const bool added = out.names.insert(name).second;
      assert(added);
    }
    return true;
  };
  using Status = ls::IncrementalWalk<CountingIO>::Status;
  for (;;) {
    const unsigned before = io.reads;
    const auto status = walk.step(budget, visit);
    assert(io.reads - before <= budget);
    if (status == Status::Done)
      break;
    assert(status == Status::More);
  }
  out.reads = io.reads;
  return out;
}

// Everything plain LIST would name under this thing.
std::set<std::string> everything() {
  CountingIO io;
  DirectoryWalk<CountingIO> walk;
  const std::string root = root_path.string();
  std::set<std::string> names;
  [[maybe_unused]] const bool begun =
      walk.begin(io, root.c_str(), thing_dir().c_str(), 1);
  assert(begun);
  auto visit = [&](const char *name, const struct stat &) {
    names.insert(name);
    return true;
  };
  while (walk.step(1000, visit) == DirectoryWalk<CountingIO>::Status::More) {
  }
  return names;
}

void check_names_and_dates() {
  static_assert(ls::days_from_civil(1970, 1, 1) == 0);
  static_assert(ls::civil_day(0) == 19700101);
  static_assert(ls::civil_day(ls::days_from_civil(2024, 2, 29)) == 20240229);
  static_assert(ls::civil_day(ls::days_from_civil(2100, 12, 31)) == 21001231);
  static_assert(ls::day_before(0) == 19691231);
  static_assert(ls::day_before(1709251200000LL) == 20240229); // 2024-03-01
  static_assert(ls::day_of_utc_us(1709251199999999LL) == 20240229);
  static_assert(ls::min_known(0, 5) == 5 && ls::min_known(5, 0) == 5 &&
                ls::min_known(4, 5) == 4 && ls::min_known(0, 0) == 0);
  static_assert(ls::cursor_day(20191231) == 0);
  static_assert(ls::cursor_day(21010101) == 21001231);
  static_assert(ls::cursor_day(20260101) == 20260101);
  static_assert(
      ossync::valid_list_day(20240229) && !ossync::valid_list_day(20230229) &&
      !ossync::valid_list_day(20191231) && ossync::valid_list_day(21001231) &&
      !ossync::valid_list_day(21010101) && !ossync::valid_list_day(20260431) &&
      !ossync::valid_list_day(20261301));

  static_assert(ls::enter_dated("thing=a/unsynced", 0) == false);
  static_assert(ls::enter_dated("thing=a/unsynced/boot=x", 20260101) == false);
  static_assert(ls::enter_dated("thing=a/year=2025", 0));
  static_assert(!ls::enter_dated("thing=a/year=2025", 20260101));
  static_assert(ls::enter_dated("thing=a/year=2026", 20260315));
  static_assert(!ls::enter_dated("thing=a/year=2026/month=02", 20260315));
  static_assert(ls::enter_dated("thing=a/year=2026/month=03", 20260315));
  static_assert(
      !ls::enter_dated("thing=a/year=2026/month=03/day=14", 20260315));
  static_assert(ls::enter_dated("thing=a/year=2026/month=03/day=15", 20260315));
  static_assert(ls::enter_dated("thing=a/year=2027/month=01/day=01", 20260315));
  // No other folder holds a finished file, so none is entered.
  for (const char *other :
       {"thing=a/stray", "thing=a/year=20x6", "thing=a/year=2026/odd",
        "thing=a/year=2026/month=3", "thing=a/year=2026/month=03/x",
        "thing=a/year=2026/month=03/day=1x",
        "thing=a/year=2026/month=03/day=15/more"})
    assert(!ls::enter_dated(other, 0) && !ls::enter_dated(other, 20260315));

  std::array<std::uint8_t, 16> boot{};
  for (std::size_t i = 0; i < boot.size(); ++i)
    boot[i] = static_cast<std::uint8_t>(0x11 * i);
  ossync::ListCursor cursor{.mount_epoch = 0x01020304,
                            .day = 20260315,
                            .boot = boot,
                            .seq = 0x1122334455667788ULL};
  std::array<std::uint8_t, ossync::kListCursorBytes> wire{};
  ossync::encode_cursor(cursor, wire);
  assert(wire[0] == 0x04 && wire[3] == 0x01);
  assert(wire[8] == 0x00 && wire[9] == 0x11 && wire[23] == 0xff);
  assert(wire[24] == 0x88 && wire[31] == 0x11);
  const auto back = ossync::decode_cursor(wire);
  assert(back.mount_epoch == cursor.mount_epoch && back.day == cursor.day &&
         back.boot == cursor.boot && back.seq == cursor.seq);
}

// The state the logger keeps per boot and hands to plan().
void check_tracker() {
  ls::Tracker tracker;
  assert(tracker.lowest_dated() == 0);
  tracker.dated(2026, 3, 15);
  tracker.dated(2026, 3, 16);
  assert(tracker.lowest_dated() == 20260315);
  // A clock moved back lowers it.
  tracker.dated(2025, 12, 31);
  assert(tracker.lowest_dated() == 20251231);

  const ossync::ListCursor cursor{
      .mount_epoch = 5, .day = 20260316, .boot = {}, .seq = 30};
  const auto in = tracker.inputs(cursor, 5, 20260317);
  assert(in.cursor.day == 20260316);
  assert(in.mount_epoch == 5 && in.yesterday == 20260317);
  assert(in.lowest_dated == 20251231);
  // The backdated day lowers the floor.
  assert(ls::plan(in).floor == 20251231);
}

ls::Inputs inputs(const ossync::ListCursor &cursor) {
  return {.cursor = cursor,
          .mount_epoch = 0xcafe,
          .yesterday = 20260314,
          .lowest_dated = 20260315};
}

void check_plan() {
  const ossync::ListCursor zero{};
  // Epoch 0 never matches, so the first request is a full listing.
  auto in = inputs(zero);
  in.mount_epoch = 0;
  assert(ls::plan(in).full);
  // A swapped card gives a full listing and the new epoch.
  std::array<std::uint8_t, 16> boot{};
  boot[3] = 7;
  in = inputs({.mount_epoch = 0xbeef, .day = 20260310, .boot = boot, .seq = 3});
  auto plan = ls::plan(in);
  assert(plan.full && plan.result.flags == ossync::kListSinceFull);
  assert(plan.result.next.mount_epoch == 0xcafe);
  assert(plan.result.next.day == 20260314);
  // The boot and the sequence of a request change nothing, and a reply always
  // says that there is nothing without a time.
  const auto quiet = [](const ls::Plan &made) {
    return made.result.next.boot == std::array<std::uint8_t, 16>{} &&
           made.result.next.seq == ls::kSeqDone;
  };
  assert(quiet(plan));
  // A matching epoch uses the cursor.
  in.cursor.mount_epoch = 0xcafe;
  plan = ls::plan(in);
  assert(!plan.full && plan.result.flags == 0 && quiet(plan));
  assert(plan.floor == 20260310);
  // The floor drops to yesterday and to the lowest day this boot dated.
  in.cursor.day = 20260320;
  assert(ls::plan(in).floor == 20260314);
  in.lowest_dated = 20250101;
  assert(ls::plan(in).floor == 20250101);
  assert(ls::plan(in).result.next.day == 20250101);
  // Without UTC the next floor echoes this one.
  in.yesterday = 0;
  in.lowest_dated = 0;
  assert(ls::plan(in).floor == 20260320 &&
         ls::plan(in).result.next.day == 20260320);
  // Day 0 means no floor.
  in.cursor.day = 0;
  assert(ls::plan(in).floor == 0 && ls::plan(in).result.next.day == 0);
}

// Decision record 0004. Files on the flash root carry no card epoch and
// sit outside the incremental walk, so a matching cursor still gets the full
// listing while flash holds any. The next cursor keeps this mount's epoch, so
// once flash is empty the same cursor is incremental again. A copy back that
// moved files onto the card moves the epoch on, which makes every cursor
// taken before it full.
void check_flash_fallback() {
  auto in =
      inputs({.mount_epoch = 0xcafe, .day = 20260310, .boot = {}, .seq = 3});
  assert(!ls::plan(in).full);
  in.force_full = list_merge::since_needs_full(true);
  auto plan = ls::plan(in);
  assert(plan.full && plan.result.flags == ossync::kListSinceFull);
  assert(plan.result.next.mount_epoch == 0xcafe);
  in.force_full = list_merge::since_needs_full(false);
  assert(!ls::plan(in).full);
  // A copy moved the epoch on. The cursor taken before it is full, the
  // cursor the full listing hands out is incremental.
  in.mount_epoch = ls::next_epoch(0xcafe);
  assert(in.mount_epoch == 0xcaff);
  plan = ls::plan(in);
  assert(plan.full && plan.result.next.mount_epoch == 0xcaff);
  in.cursor.mount_epoch = plan.result.next.mount_epoch;
  assert(!ls::plan(in).full);
  // The epoch never wraps to 0, which means unknown, and unknown stays
  // unknown.
  assert(ls::next_epoch(0xffffffffU) == 1);
  assert(ls::next_epoch(0) == 0);
  // A remount reads the volume serial again. The copies of this boot stay
  // counted, so a cursor taken before them never matches after the remount.
  assert(ls::shifted_epoch(0xcafe, 0) == 0xcafe);
  assert(ls::shifted_epoch(0xcafe, 3) == 0xcb01);
  assert(ls::shifted_epoch(0, 5) == 0);
  for (const std::uint32_t serial : {1U, 0xcafeU, 0xfffffffeU, 0xffffffffU}) {
    assert(ls::shifted_epoch(serial, 1) == ls::next_epoch(serial));
    assert(ls::shifted_epoch(serial, 2) ==
           ls::next_epoch(ls::next_epoch(serial)));
  }
  assert(ls::shifted_epoch(0xffffffffU, 0xffffffffU) == 0xffffffffU);
  assert(ls::shifted_epoch(5, 0xffffffffU) == 5);
}

// A pulled card sits out Retry while flash answers, so the full walk reads
// flash only. Its cursor carries epoch 0, never the pulled card's epoch, so
// the same card back with the same epoch never reads that cursor as current
// and the next LIST_SINCE lists the card in full.
void check_card_not_listable() {
  auto in =
      inputs({.mount_epoch = 0xcafe, .day = 20260310, .boot = {}, .seq = 3});
  assert(!ls::plan(in).full);
  assert(ls::plan(in).result.next.mount_epoch == 0xcafe);
  in.card_listable = false;
  auto plan = ls::plan(in);
  assert(plan.full && plan.result.flags == ossync::kListSinceFull);
  assert(plan.result.next.mount_epoch == 0);
  // The rest of the cursor is as the full card walk hands it out.
  assert(plan.result.next.day == 20260314);
  // A forced full walk without the card hands out epoch 0 as well.
  in.force_full = true;
  assert(ls::plan(in).result.next.mount_epoch == 0);
  // The same card is back with epoch 0xcafe. The cursor of the flash only
  // walk does not match it, so the card is listed in full.
  in.force_full = false;
  in.card_listable = true;
  in.cursor = plan.result.next;
  plan = ls::plan(in);
  assert(plan.full && plan.result.next.mount_epoch == 0xcafe);
  // Only the cursor of that full card walk is incremental again.
  in.cursor = plan.result.next;
  assert(!ls::plan(in).full);
}

// A fake NVS key for the count of files copied back.
struct FakeCount {
  ls::Load mode = ls::Load::Missing;
  std::uint32_t value = 0;
  bool fail_save = false;
  unsigned saves = 0, loads = 0;

  ls::CopyCountStore store() {
    return {.context = this,
            .load =
                [](void *context, std::uint32_t &count) {
                  auto &self = *static_cast<FakeCount *>(context);
                  ++self.loads;
                  if (self.mode == ls::Load::Found)
                    count = self.value;
                  return self.mode;
                },
            .save =
                [](void *context, std::uint32_t count) {
                  auto &self = *static_cast<FakeCount *>(context);
                  ++self.saves;
                  if (self.fail_save)
                    return false;
                  self.value = count;
                  self.mode = ls::Load::Found;
                  return true;
                }};
  }
};

// Copies one file back the way the worker does. False when the copy had to
// wait for the store.
bool copy_one(ls::CopyCounter &counter, const ls::CopyCountStore &store) {
  if (!counter.reserve(store))
    return false;
  counter.copied();
  return true;
}

// The copy and reserve run outside assert(), so a build without asserts
// still moves the count the later checks read.
void expect_copy(ls::CopyCounter &counter, const ls::CopyCountStore &store,
                 bool want) {
  [[maybe_unused]] const bool copied = copy_one(counter, store);
  assert(copied == want);
}

void expect_reserve(ls::CopyCounter &counter, const ls::CopyCountStore &store,
                    bool want) {
  [[maybe_unused]] const bool reserved = counter.reserve(store);
  assert(reserved == want);
}

// The count of files copied back survives a reboot, so the shifted epoch of
// a later boot never repeats an epoch a cursor from before a copy carries.
void check_copy_count() {
  FakeCount nvs;
  const auto store = nvs.store();
  constexpr std::uint32_t serial = 0xcafe;
  std::set<std::uint32_t> handed_out;
  std::uint32_t last = 0;
  {
    // First boot, no key yet. The epoch is the volume serial.
    ls::CopyCounter boot;
    assert(boot.epoch(store, serial) == serial);
    handed_out.insert(serial);
    // One store write covers a block of copies.
    for (std::uint32_t i = 0; i < ls::kCopyCountBlock; ++i) {
      expect_copy(boot, store, true);
      handed_out.insert(boot.epoch(store, serial));
    }
    assert(nvs.saves == 1 && nvs.value == ls::kCopyCountBlock);
    assert(boot.count() == ls::kCopyCountBlock);
    expect_copy(boot, store, true);
    assert(nvs.saves == 2 && nvs.value == 2 * ls::kCopyCountBlock);
    last = boot.epoch(store, serial);
    handed_out.insert(last);
    assert(last == ls::shifted_epoch(serial, ls::kCopyCountBlock + 1));
  }
  {
    // A reset. The new boot starts above every count the last boot used,
    // so a cursor taken before any of its copies never matches.
    ls::CopyCounter boot;
    const std::uint32_t epoch = boot.epoch(store, serial);
    assert(epoch == ls::shifted_epoch(serial, 2 * ls::kCopyCountBlock));
    assert(boot.count() == 2 * ls::kCopyCountBlock);
    assert(epoch != last && !handed_out.contains(epoch));
    // Its first copy stores a new block before it moves a file.
    const unsigned saves = nvs.saves;
    expect_copy(boot, store, true);
    assert(nvs.saves == saves + 1 && nvs.value == 3 * ls::kCopyCountBlock);
    assert(!handed_out.contains(boot.epoch(store, serial)));
  }
  {
    // A reset between the reserve and the copy. The next boot starts above
    // the reserved block, so the copy it does again moves the epoch too.
    ls::CopyCounter boot;
    expect_reserve(boot, store, true);
    assert(nvs.value == 4 * ls::kCopyCountBlock);
    ls::CopyCounter after;
    assert(after.count() == 0);
    assert(after.epoch(store, serial) ==
           ls::shifted_epoch(serial, 4 * ls::kCopyCountBlock));
    assert(after.count() == 4 * ls::kCopyCountBlock);
  }
  {
    // A store that cannot be read gives epoch 0, which never matches, and
    // no copy moves a file until the count is known again.
    FakeCount broken;
    broken.mode = ls::Load::Failed;
    const auto failing = broken.store();
    ls::CopyCounter boot;
    assert(boot.epoch(failing, serial) == 0);
    expect_reserve(boot, failing, false);
    assert(broken.saves == 0);
    // The read is tried again, and a key that reads later counts from it.
    broken.mode = ls::Load::Found;
    broken.value = 40;
    assert(boot.epoch(failing, serial) == ls::shifted_epoch(serial, 40));
    expect_reserve(boot, failing, true);
    assert(broken.value == 40 + ls::kCopyCountBlock);
  }
  {
    // A store that cannot be written holds the copy, so no reboot can come
    // back to a count this boot moved past.
    FakeCount full;
    full.fail_save = true;
    const auto failing = full.store();
    ls::CopyCounter boot;
    assert(boot.epoch(failing, serial) == serial);
    expect_copy(boot, failing, false);
    assert(boot.count() == 0 && boot.epoch(failing, serial) == serial);
    full.fail_save = false;
    expect_copy(boot, failing, true);
    assert(boot.count() == 1);
  }
  {
    // A boot with no flash root, because the flash mount failed or the image
    // has the fallback off, still reads the stored count (#217). Copies an
    // earlier boot made moved its epochs, so the serial alone could repeat
    // an epoch a cursor from before those copies carries.
    FakeCount stored;
    stored.mode = ls::Load::Found;
    stored.value = 3 * ls::kCopyCountBlock;
    ls::CopyCounter no_flash;
    const std::uint32_t epoch = no_flash.epoch(stored.store(), serial);
    assert(epoch == ls::shifted_epoch(serial, 3 * ls::kCopyCountBlock));
    assert(epoch != serial);
    assert(stored.saves == 0);
    // Without a key the serial stays the epoch, as on a board that never
    // copied a file.
    FakeCount none;
    ls::CopyCounter fresh;
    assert(fresh.epoch(none.store(), serial) == serial);
  }
  {
    // Serial 0 is unknown whatever the count.
    ls::CopyCounter boot;
    FakeCount empty;
    assert(boot.epoch(empty.store(), 0) == 0);
  }
}

void check_walks() {
  // 2025 dated archive: 365 days x 14 files.
  for (unsigned month = 1; month <= 12; ++month) {
    static constexpr unsigned kDays[] = {31, 28, 31, 30, 31, 30,
                                         31, 31, 30, 31, 30, 31};
    for (unsigned day = 1; day <= kDays[month - 1]; ++day)
      for (unsigned slot = 0; slot < 14; ++slot)
        touch(dated(2025, month, day, slot));
  }
  const auto all = everything();
  assert(all.size() > 5000);
  // Files of another firmware and of other things are never visited.
  for (unsigned i = 0; i < 40; ++i)
    touch(thing_dir() + "/unsynced/boot=1/data_unsynced_1_" +
          std::to_string(i) + "-9-0.parquet");
  touch("thing=other/year=2025/month=12/day=31/data_1200.parquet");
  touch("loose.parquet");

  // A cursor with no floor names every dated file.
  auto in = inputs({.mount_epoch = 0xcafe, .day = 0, .boot = {}, .seq = 0});
  auto plan = ls::plan(in);
  auto listing = run(plan);
  assert(listing.names == all);
  const unsigned full_reads = listing.reads;
  assert(full_reads > 5000);
  // Small budgets resume to the same answer.
  assert(run(plan, 1).names == all);

  // The phone's steady state. Yesterday's floor reads about a hundred
  // entries, not five thousand.
  in = inputs({.mount_epoch = 0xcafe, .day = 20251230, .boot = {}, .seq = 0});
  in.yesterday = 20251230;
  in.lowest_dated = 20251231;
  // The open file of a day is visited too, the logger counts it.
  touch(thing_dir() + "/year=2025/month=12/day=31/data_1200.partial");
  plan = ls::plan(in);
  listing = run(plan);
  assert(listing.reads < 120);
  assert(listing.reads * 40 < full_reads);
  std::set<std::string> expected;
  for (const auto &name : everything())
    if (name.find("/year=2025/month=12/day=30/") != std::string::npos ||
        name.find("/year=2025/month=12/day=31/") != std::string::npos)
      expected.insert(name);
  assert(listing.names == expected && expected.size() == 29);
  std::cout << "LIST_SINCE steady state read " << listing.reads
            << " entries for " << listing.names.size() << " files, plain LIST "
            << full_reads << " entries for " << all.size() << " files\n";

  // New files after that cursor. One lands on a day far behind the floor,
  // since the clock moved back.
  std::set<std::string> added;
  added.insert(touch(dated(2025, 3, 4, 70)));
  added.insert(touch(dated(2025, 12, 31, 71)));
  added.insert(
      touch(thing_dir() + "/year=2025/month=12/day=31/data_1745_02.parquet"));
  in = inputs(plan.result.next);
  in.yesterday = 20251230;
  in.lowest_dated = 20250304;
  plan = ls::plan(in);
  assert(plan.floor == 20250304);
  listing = run(plan);
  for (const auto &name : added)
    assert(listing.names.count(name));

  // A missing thing is an empty one.
  std::filesystem::remove_all(root_path / thing_dir());
  assert(run(plan).names.empty());
}

} // namespace

int main(int argc, char **argv) {
  assert(argc == 2);
  root_path = std::filesystem::path(argv[1]) / "sd";
  std::filesystem::create_directories(root_path);
  check_names_and_dates();
  check_tracker();
  check_plan();
  check_flash_fallback();
  check_card_not_listable();
  check_copy_count();
  check_walks();
}
