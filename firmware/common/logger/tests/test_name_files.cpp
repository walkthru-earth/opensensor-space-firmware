// The way of a file from its slot to its final name (decision record 0007), on
// the code the worker runs: real folders for card and flash, the real NVS calls
// on a fake nvs.h, and a port that can fail each step.
#include "os_logger_name_files.h"
#include "os_logger_name_store.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace sn = oslogger::slot_names;
namespace fs = std::filesystem;
using oslogger::thing_id::Origin;
using sn::Slot;
using Error = sn::NameError;

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {
constexpr const char *kThing = "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0";
constexpr Slot kSlot = sn::slot_of(1792846800); // 2026-10-24 13:00 UTC
const std::string kDay =
    std::string{"thing="} + kThing + "/year=2026/month=10/day=24";

std::string read_file(const fs::path &path) {
  std::ifstream in{path};
  return {std::istreambuf_iterator<char>{in}, {}};
}
void write_file(const fs::path &path, const std::string &text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream{path} << text;
}

// The record NVS holds now, as the next boot would read it.
std::optional<sn::Record> stored_record() {
  std::array<std::uint8_t, sn::kBlobBytes> blob{};
  std::size_t length = 0;
  if (sn::kNvsStore.load(nullptr, blob, length) != sn::Load::Found)
    return std::nullopt;
  return sn::Record::decode(sn::thing_bytes(kThing), blob);
}

struct Port {
  std::string bad_root; // every call below it answers EIO
  std::uint32_t draw = 0;
  unsigned errors = 0;
  std::vector<std::string> lines;
  std::function<void()> on_rename; // runs right before the rename
  bool rename_fails = false;

  bool bad(const char *path) const {
    if (bad_root.empty() || !std::string{path}.starts_with(bad_root))
      return false;
    errno = EIO;
    return true;
  }
  DIR *open(const char *path) { return bad(path) ? nullptr : ::opendir(path); }
  const struct dirent *read(DIR *folder) { return ::readdir(folder); }
  int close(DIR *folder) { return ::closedir(folder); }
  int inspect(const char *path, struct stat *info) {
    return bad(path) ? -1 : ::stat(path, info);
  }
  bool exists(const char *path) { return fs::exists(path); }
  int rename(const char *from, const char *to) {
    if (on_rename)
      on_rename();
    if (rename_fails || bad(from))
      return -1;
    return std::rename(from, to);
  }
  std::uint32_t random() { return draw; }
  void error() { ++errors; }
  __attribute__((format(printf, 2, 3))) void print(const char *format, ...) {
    char line[256];
    va_list values;
    va_start(values, format);
    std::vsnprintf(line, sizeof(line), format, values);
    va_end(values);
    lines.emplace_back(line);
  }
  unsigned count(const std::string &text) const {
    return static_cast<unsigned>(std::ranges::count_if(
        lines, [&](const std::string &line) { return line.contains(text); }));
  }
};

// One board: its folders, its NVS (the fake is global) and the steps of
// create_file() and finalize_file() in os_logger.cpp.
struct Board {
  fs::path card, flash;
  Port port;
  sn::Keeper keeper;
  bool card_listable = true, flash_ready = true;
  std::array<char, opensensor::logger::paths::kPathBytes> lookup{};
  std::string card_text, flash_text;

  explicit Board(const fs::path &root)
      : card(root / "card"), flash(root / "flash"), card_text(card.string()),
        flash_text(flash.string()) {
    fs::remove_all(root);
    fs::create_directories(card);
    fs::create_directories(flash);
    fake_nvs::reset();
    // Every board has its Thing id in the same namespace.
    fake_nvs::put("parquet", "thing", fake_nvs::Type::Str, 1);
  }
  sn::Found boot(Origin origin = Origin::Stored) {
    port.lines.clear();
    port.errors = 0;
    return keeper.begin(sn::kNvsStore, kThing, origin);
  }

  struct File {
    bool on_card = true;
    std::string partial;
    std::array<char, 256> stem{};
    std::optional<sn::Choice> name;
    std::string ready; // the final path
  };
  sn::NameFiles<Port> files(bool on_card) {
    return {port, keeper, sn::kNvsStore,
            sn::roots_for(on_card, card_text.c_str(), card_listable,
                          flash_text.c_str(), flash_ready),
            lookup};
  }
  // nullopt when no file could be created.
  std::optional<File> open(const std::string &rows, Slot slot = kSlot,
                           bool on_card = true) {
    File file;
    file.on_card = on_card;
    const auto name = files(on_card).open_name(kThing, kDay.c_str(), slot);
    if (name)
      file.name = *name;
    else if (name.error() == Error::Storage)
      return std::nullopt;
    CHECK(sn::write_stem(file.stem, kDay.c_str(), slot, file.name));
    file.partial = ((on_card ? card : flash) /
                    (std::string{file.stem.data()} + ".partial"))
                       .string();
    CHECK(!fs::exists(file.partial));
    write_file(file.partial, rows);
    return file;
  }
  auto close(File &file, Slot slot = kSlot) {
    std::array<char, opensensor::logger::paths::kPathBytes> ready{};
    const auto done =
        files(file.on_card)
            .publish(file.partial.c_str(), file.stem, slot, file.name, ready);
    file.ready = ready.data();
    return done;
  }
  // Writes one whole file and returns its final name.
  std::string file(const std::string &rows, Slot slot = kSlot,
                   bool on_card = true) {
    auto made = open(rows, slot, on_card);
    CHECK(made.has_value());
    CHECK(close(*made, slot).has_value());
    CHECK(read_file(made->ready) == rows && !fs::exists(made->partial));
    CHECK(made->ready == ((on_card ? card : flash) /
                          (std::string{made->stem.data()} + ".parquet"))
                             .string());
    return fs::path{made->ready}.filename().string();
  }
};

unsigned number_of(const std::string &name) {
  return opensensor::data_name::parse(name.substr(0, name.rfind('.')))->number;
}

// ---- The NVS calls.
void test_store(const fs::path &root) {
  Board board{root};
  std::array<std::uint8_t, sn::kBlobBytes> blob{}, back{};
  blob[0] = 7;
  blob[sn::kBlobBytes - 1] = 9;
  std::size_t length = 0;
  const auto &store = sn::kNvsStore;
  CHECK(store.load(nullptr, back, length) == sn::Load::Missing);
  CHECK(store.marked(nullptr) == sn::Load::Missing);
  // A set or a commit that fails is no save, and nothing is stored.
  auto &nvs = fake_nvs::state;
  for (bool *fault : {&nvs.fail_set, &nvs.fail_commit, &nvs.fail_open}) {
    *fault = true;
    CHECK(!store.save(nullptr, blob) && !store.mark(nullptr));
    *fault = false;
    CHECK(store.load(nullptr, back, length) == sn::Load::Missing);
    CHECK(store.marked(nullptr) == sn::Load::Missing);
  }
  CHECK(store.save(nullptr, blob) && store.mark(nullptr));
  CHECK(store.load(nullptr, back, length) == sn::Load::Found);
  CHECK(length == sn::kBlobBytes && back == blob);
  CHECK(store.marked(nullptr) == sn::Load::Found);
  // Any other error is not "not there".
  nvs.fail_get = ESP_FAIL;
  CHECK(store.load(nullptr, back, length) == sn::Load::Failed);
  CHECK(store.marked(nullptr) == sn::Load::Failed);
  nvs.fail_get = ESP_OK;
  nvs.fail_open = true;
  CHECK(store.load(nullptr, back, length) == sn::Load::Failed);
  nvs.fail_open = false;
  CHECK(nvs.committed.contains({"parquet", "slots"}) &&
        nvs.committed.contains({"parquet", "named"}));
  CHECK(!nvs.opened);
}

// ---- The save goes before the rename.
void test_save_before_rename(const fs::path &root) {
  Board board{root};
  CHECK(board.boot(Origin::Created) == sn::Found::New);
  unsigned renames = 0;
  board.port.on_rename = [&] {
    // The next boot already knows the name that comes now.
    ++renames;
    const auto now = stored_record();
    CHECK(now && now->highest(kSlot) == renames);
  };
  CHECK(board.file("a") == "data_1300.parquet");
  CHECK(board.file("b") == "data_1300_02.parquet");
  CHECK(renames == 2);
  // A cut between the two. The number is skipped, the .partial keeps its rows.
  auto cut = board.open("c");
  board.port.rename_fails = true;
  const auto done = board.close(*cut);
  using Kind = sn::NameFiles<Port>::Error;
  CHECK(!done && done.error() == Kind::Rename);
  CHECK(read_file(cut->partial) == "c");
  board.port.rename_fails = false;
  CHECK(board.boot() == sn::Found::Loaded);
  board.port.on_rename = nullptr;
  fs::remove(cut->partial);
  CHECK(board.file("d") == "data_1300_04.parquet");
  // Another card in the slot does not make a name free again.
  fs::remove_all(board.card);
  CHECK(board.file("e") == "data_1300_05.parquet");
}

void test_failed_save(const fs::path &root) {
  Board board{root};
  (void)board.boot(Origin::Created);
  CHECK(board.file("a") == "data_1300.parquet");
  for (bool *fault :
       {&fake_nvs::state.fail_set, &fake_nvs::state.fail_commit}) {
    auto file = board.open("b");
    const auto planned = file->name->number;
    *fault = true;
    board.port.draw = 5;
    board.port.lines.clear();
    CHECK(board.close(*file).has_value());
    *fault = false;
    // The rows are finished under the random name, not the planned one.
    const auto name = fs::path{file->ready}.filename().string();
    CHECK(file->name->random && number_of(name) == file->name->number);
    CHECK(number_of(name) >= 10 && number_of(name) != planned);
    CHECK(read_file(file->ready) == "b");
    CHECK(board.port.count("PARQUET ERROR operation=name-record "
                           "state=save-failed saved=0") == 1);
  }
  CHECK(board.port.errors == 2);
}

// ---- A board without a record.
void test_first_boot_and_loss(const fs::path &root) {
  const auto old_name =
      kDay + "/data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-2-0.parquet";
  { // The first boot after the update, with files of the old image.
    Board board{root};
    write_file(board.card / old_name);
    CHECK(board.boot() == sn::Found::None);
    CHECK(board.file("a") == "data_1300.parquet");
    CHECK(board.port.count("PARQUET NAMES operation=name-record state=first "
                           "saved=1") == 1);
    CHECK(board.port.errors == 0 && fs::exists(board.card / old_name));
    CHECK(board.boot() == sn::Found::Loaded);
  }
  // The record is lost. It must never be read as a new Thing or an update. The
  // newest file is in flash or on the card, two slots ahead.
  for (const bool page : {false, true})
    for (const bool in_flash : {false, true}) {
      Board board{root};
      (void)board.boot(Origin::Created);
      CHECK(board.file("a") == "data_1300.parquet");
      CHECK(board.file("b", kSlot + 2, !in_flash) == "data_1330.parquet");
      fake_nvs::state.committed.erase({"parquet", "slots"});
      if (page)
        fake_nvs::state.committed.erase({"parquet", "named"});
      fs::remove(board.card / kDay / "data_1300.parquet"); // on another card
      CHECK(board.boot() == (page ? sn::Found::None : sn::Found::Damaged));
      board.port.draw = 7;
      CHECK(board.file("c") == "data_1300_17.parquet");
      CHECK(board.port.count("state=restored saved=1") == 1);
      CHECK(board.port.count("base=17") == 1);
      CHECK(board.file("d", kSlot + 1) == "data_1315_17.parquet");
      CHECK(board.file("e", kSlot + 2) == "data_1330_17.parquet");
      CHECK(board.file("f", kSlot + 3) == "data_1345.parquet");
    }
  { // A new Thing id.
    Board board{root};
    write_file(board.card / kDay / "data_1345.parquet");
    CHECK(board.boot(Origin::Created) == sn::Found::New);
    CHECK(board.file("a") == "data_1300.parquet");
  }
}

// ---- A bad internal flash never stops the card.
void test_bad_flash(const fs::path &root) {
  // With an intact record, on the first boot after an update and after a loss.
  for (const int state : {0, 1, 2}) {
    Board board{root};
    (void)board.boot(Origin::Created);
    if (state != 0)
      fake_nvs::state.committed.erase({"parquet", "slots"});
    if (state == 1)
      fake_nvs::state.committed.erase({"parquet", "named"});
    CHECK(board.boot() == (state == 0   ? sn::Found::Loaded
                           : state == 1 ? sn::Found::None
                                        : sn::Found::Damaged));
    board.port.bad_root = board.flash_text;
    std::vector<std::string> names;
    for (Slot slot = kSlot; slot < kSlot + 8; ++slot)
      for (const auto *part : {"first ", "second "}) {
        board.port.draw = board.port.draw * 31 + 17;
        const auto rows = part + std::to_string(slot);
        const auto errors = board.port.errors;
        // file() checks that the rows are on the card under the final name.
        const auto name = board.file(rows, slot);
        CHECK(board.port.errors > errors);
        CHECK(number_of(name) >= 10);
        CHECK(std::ranges::find(names, name) == names.end());
        names.push_back(name);
      }
    CHECK(names.size() == 16);
    CHECK(board.port.count("PARQUET ERROR operation=name-check root=flash "
                           "errno=5") >= 16);
    CHECK(board.port.count("root=card") == 0);
    if (state != 0)
      CHECK(board.port.count("PARQUET ERROR operation=name-record "
                             "state=pending root=flash errno=5") == 16);
    // The flash is back. No name comes twice, and plain names return.
    board.port.bad_root.clear();
    CHECK(number_of(board.file("later", kSlot)) > number_of(names[1]));
    CHECK(number_of(board.file("new", kSlot + 9)) == 1);
  }
}

// The same the other way round, and an error of the target.
void test_bad_card(const fs::path &root) {
  Board board{root};
  (void)board.boot(Origin::Created);
  board.port.bad_root = board.card_text;
  CHECK(number_of(board.file("rows", kSlot, false)) >= 10);
  CHECK(board.port.count("operation=name-check root=card errno=5") >= 1);
  // A card that is not listable is not asked for a flash file.
  board.port.lines.clear();
  board.card_listable = false;
  CHECK(number_of(board.file("rows", kSlot + 1, false)) == 1);
  CHECK(board.port.lines.empty());
  // The target itself always counts, also while it is not listable.
  CHECK(!board.open("rows"));
  CHECK(board.port.count("PARQUET ERROR operation=name reason=storage "
                         "errno=5") == 1);
  board.port.bad_root.clear();
  write_file(board.card / kDay / "data_1330.parquet");
  CHECK(board.file("rows", kSlot + 2) == "data_1330_02.parquet");
  // No flash volume on this board.
  board.flash_ready = false;
  board.port.bad_root = board.flash_text;
  board.port.lines.clear();
  CHECK(board.file("rows", kSlot + 3) == "data_1345.parquet");
  CHECK(board.port.lines.empty());
}

void test_no_number_left(const fs::path &root) {
  Board board{root};
  (void)board.boot(Origin::Created);
  for (unsigned number = 1; number <= 99; ++number)
    CHECK(number_of(board.file("x")) == number);
  auto full = board.open("the last rows");
  CHECK(full && !full->name);
  CHECK(full->partial.ends_with("/data_1300_full.partial"));
  const auto done = board.close(*full);
  using Kind = sn::NameFiles<Port>::Error;
  CHECK(!done && done.error() == Kind::UsedUp);
  CHECK(read_file(full->partial) == "the last rows");
  CHECK(board.file("y", kSlot + 1) == "data_1315.parquet");
}

// A finished file is never replaced, also one that came after the lookup.
void test_never_over_a_file(const fs::path &root) {
  Board board{root};
  (void)board.boot(Origin::Created);
  auto file = board.open("ours");
  write_file(board.card / kDay / "data_1300.parquet", "theirs");
  CHECK(!board.close(*file));
  CHECK(read_file(board.card / kDay / "data_1300.parquet") == "theirs");
  CHECK(read_file(file->partial) == "ours");
}
} // namespace

int main(int argc, char **argv) {
  CHECK(argc == 2);
  const fs::path root = fs::path{argv[1]} / "board";
  test_store(root);
  test_save_before_rename(root);
  test_failed_save(root);
  test_first_boot_and_loss(root);
  test_bad_flash(root);
  test_bad_card(root);
  test_no_number_left(root);
  test_never_over_a_file(root);
  std::puts("name files: NVS store, save before rename, first boot, loss, bad "
            "flash, bad card and full slot passed");
}
