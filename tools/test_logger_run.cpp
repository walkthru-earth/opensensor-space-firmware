// Runs the real os_logger.cpp with the real config and hooks of one board
// (decision 0008). tools/test_logger_run.py builds it once per board, reads the
// Parquet files it leaves and breaks the lines one by one.
//
// The ESP-IDF headers are the ones in tools/logger_run_fakes. The clock moves
// only here and the storage worker takes turns with this program, so a run
// needs no waiting and always gives the same files. The radios are doubles.
//
//   run <directory>      one boot, prints what the rows must hold
//   refuse               begin() with a broken column table
//   restore <directory> <thing>  the charts of a CrowPanel from those files

// One translation unit with the logger, so the test can point the archive root
// at a folder of the host and read the resolved config.
#include "../firmware/common/logger/src/os_logger.cpp"

#include "logger_run_board.h"

#include <cassert>
#include <string>
#include <vector>

namespace {
std::string typed;   // what the serial console reads next
std::string printed; // what the logger printed
std::string verdict; // of the boot self test, empty while it is pending
std::optional<lan::TimeAnchor> network; // the next SNTP answer
constexpr std::int64_t kStepUs = 10000000;
// 2026-12-01 10:00:35 UTC, early in a 15 minute slot.
constexpr std::int64_t kFirstUtcS = 1796119235;

void pass_until_idle() {
  // The worker sleeps after each idle pass, and one pass can leave work.
  for (int i = 0; i < 4; ++i)
    fake_rtos::worker.run();
}

struct Boot {
  std::int64_t first_us = 0;
  std::int64_t sequence = 0;

  // One sample at its deadline. `late` periods passed with no poll before it.
  void sample(bool answered, bool worker, std::int64_t late = 0) {
    sequence += late;
    fake_now_us = first_us + sequence * kStepUs;
    runboard::sensors(fake_now_us, answered);
    runboard::poll();
    std::printf("ROW sequence=%lld mono_us=%lld worker=%d selftest=%s\n",
                static_cast<long long>(sequence),
                static_cast<long long>(fake_now_us), worker,
                verdict.empty() ? "pending" : verdict.c_str());
    ++sequence;
    if (worker)
      pass_until_idle();
  }
  // An SNTP answer between two samples.
  void anchor(std::int64_t utc_us) {
    fake_now_us += 4000000;
    network = lan::TimeAnchor{};
    network->seconds = utc_us / 1000000;
    network->subsecond_us = static_cast<std::uint32_t>(utc_us % 1000000);
    network->monotonic_us = fake_now_us;
    std::printf("ANCHOR mono_us=%lld utc_us=%lld\n",
                static_cast<long long>(fake_now_us),
                static_cast<long long>(utc_us));
    runboard::poll();
    pass_until_idle();
    runboard::poll(); // drains the held rows
    pass_until_idle();
  }
};

void set_up(const char *lines) {
  char bad[64]{};
  ::config::Actions actions{};
  if (!::config::apply_lines(lines, std::strlen(lines), bad, sizeof(bad),
                             actions)) {
    std::printf("bad key %s\n", bad);
    std::exit(1);
  }
}

int run(const char *directory) {
  // The logger starts 9 s after boot and samples each 10 s from there. So late
  // in a slot of the chart, one correction backward is enough to put two rows
  // in the same slot.
  fake_now_us = 9000000;
  if (!runboard::begin()) {
    std::printf("begin failed\n%s", printed.c_str());
    return 1;
  }
  set_up("thing.mobility=fixed\nlocation.cell=8828308281fffff\n"
         "location.country=US\nthing.setup_v=1\nthing.setup_ack=0\n");
  set_up(runboard::label(false));
  // The worker has not run yet, so this is the root it starts with.
  oslogger::kDirectory = directory;
  assert(oslogger::start_links(false));
  pass_until_idle();

  Boot boot{.first_us = fake_now_us + kStepUs};
  boot.sample(false, true); // no sensor yet and no UTC, so these are held
  boot.sample(false, true);
  boot.sample(true, true);
  boot.anchor(kFirstUtcS * 1000000);
  for (int i = 0; i < 7; ++i)
    boot.sample(true, true);
  // The clock was 1.5 s ahead. Too little for a new epoch, so the rows before
  // and after it share a file, and the footer has the second anchor.
  boot.anchor(kFirstUtcS * 1000000 + 70000000 - 1500000);
  for (int i = 0; i < 5; ++i)
    boot.sample(true, true);
  boot.sample(true, true, 3); // the loop was busy for 3 periods
  // The worker is stuck for 10 samples. Its queue holds 8, so 2 drop.
  for (int i = 0; i < 10; ++i)
    boot.sample(true, false);
  pass_until_idle();
  boot.sample(true, true);
  set_up(runboard::label(true)); // starts a new file
  for (int i = 0; i < 5; ++i)
    boot.sample(true, true);
  typed = "parquet flush\n";
  fake_now_us += 1000000;
  runboard::poll();
  pass_until_idle();
  fake_rtos::worker.stop();
  std::printf("LOG\n%s", printed.c_str());
  return 0;
}

// begin() must refuse a table in which one of its own columns is missing, and
// name it. Without that a column would be null in every row with no message.
int refuse() {
  using namespace oslogger;
  // The first start fails on a Thing id of the wrong NVS type, after it took
  // the config of the board. That config is the one to break.
  fake_nvs::stored[thing_id::kNamespace][thing_id::kKey] = {'u', {1, 2, 3, 4}};
  assert(!runboard::begin());
  fake_nvs::stored.clear();
  const Config board = oslogger::config;
  const Hooks board_hooks = oslogger::hooks;
  const auto start = [&](const std::vector<Field> &fields) {
    Config changed = board;
    changed.fields = fields.data();
    printed.clear();
    return begin(changed, board_hooks, true);
  };
  const std::vector<Field> good(board.fields,
                                board.fields + board.column_count);
  for (const char *name :
       {"event_time_utc_us", "boot_id", "sequence", "time_source", "h3_cell_id",
        "location_source", "geometry"}) {
    auto fields = good;
    const auto index = find_field(std::span<const Field>{good}, name);
    assert(index < fields.size());
    fields[index].name = "renamed";
    if (start(fields) ||
        printed.find(std::string("column=") + name + " ") == printed.npos) {
      std::printf("begin accepted a table without %s\n%s", name,
                  printed.c_str());
      fake_rtos::worker.stop();
      return 1;
    }
  }
  auto twice = good;
  twice[1].field_id = twice[0].field_id;
  if (start(twice) || printed.find("reason=field-id") == printed.npos) {
    std::printf("begin accepted one field id for two columns\n");
    fake_rtos::worker.stop();
    return 1;
  }
  // The same call takes the table of the board, so it was the change that
  // stopped it.
  assert(start(good));
  fake_rtos::worker.stop();
  return 0;
}
} // namespace

// ---- Doubles of what the logger calls outside itself.

namespace opensensor::console {
bool begin() { return true; }
int read() {
  if (typed.empty())
    return -1;
  const int byte = static_cast<unsigned char>(typed.front());
  typed.erase(0, 1);
  return byte;
}
std::size_t write(const std::uint8_t *, std::size_t size) { return size; }
void flush() {}
int printf(const char *, ...) { return 0; }
} // namespace opensensor::console

namespace lan {
bool take_time_anchor(TimeAnchor &anchor) {
  if (!network)
    return false;
  anchor = *network;
  network.reset();
  return true;
}
} // namespace lan

namespace ossync::ota {
// A new image that waits for its first good boot.
opensensor::selftest::OtaState running_state() {
  return opensensor::selftest::OtaState::PendingVerify;
}
opensensor::selftest::Mark
confirm_running_app(opensensor::selftest::Verdict found,
                    opensensor::selftest::OtaState state) {
  verdict = opensensor::selftest::name(found);
  return opensensor::selftest::should_mark_valid(found, state)
             ? opensensor::selftest::Mark::Marked
             : opensensor::selftest::Mark::Skipped;
}
} // namespace ossync::ota

int main(int count, char **arguments) {
  oslog.set_output(
      [](void *, const std::uint8_t *data, std::size_t size) {
        printed.append(reinterpret_cast<const char *>(data), size);
        return size;
      },
      nullptr);
  ::config::load(false);
  const std::string_view mode = count > 1 ? arguments[1] : "";
  if (mode == "run" && count == 3)
    return run(arguments[2]);
  if (mode == "refuse")
    return refuse();
  if (mode == "restore" && count == 4) {
    // The board knows its own files by the Thing id in NVS.
    fake_nvs::stored[oslogger::thing_id::kNamespace][oslogger::thing_id::kKey] =
        {'s', {arguments[3], arguments[3] + std::strlen(arguments[3]) + 1}};
    const bool restored = runboard::restore(arguments[2]);
    std::printf("LOG\n%s", printed.c_str());
    return restored ? 0 : 1;
  }
  return 2;
}
