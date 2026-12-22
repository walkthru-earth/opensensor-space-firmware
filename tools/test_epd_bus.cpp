// Runs a real e-paper driver against a fake SPI bus, GPIO, clock and heap and
// prints everything the panel would see, one trace per scenario. The python
// side compares each trace with the one the driver gave before the shared
// frame streamer. Built once per panel, EPD_SSD1677 picks the ePaper-3.97.
//
// Trace lines
//   G pin level            a driven pin
//   D ms                   a delay
//   T dc bytes data        one transfer, long data as a 64 bit FNV-1a hash
//   P level                the panel supply
//   = word                 the result of a call
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "epaper_ui/presenter.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/task.h"

#ifdef EPD_SSD1677
#include "board_io.h"
#include "display/display_profile.h"
#include "epd_ssd1677.h"
#else
#include "display_profile.h"
#include "epd_uc8276c.h"
#endif

namespace epd = opensensor::epd;
namespace ui = opensensor::ui;

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__,          \
                   #condition);                                                \
      std::exit(1);                                                            \
    }                                                                          \
  } while (false)

namespace {

#ifdef EPD_SSD1677
using Driver = epd::Ssd1677;
constexpr int kDc = 9;
constexpr int kBusy = 3;
constexpr int kBusyIdle = 0;
constexpr std::size_t kBlock = 4096;
constexpr std::size_t kPsram = 0;
constexpr std::array<std::uint8_t, 2> kSlowCommands{0x12, 0x20};
constexpr const ui::DisplayProfile &kProfile =
    opensensor::epaper397::kDisplayProfile;
#else
using Driver = epd::Uc8276c;
constexpr int kDc = 46;
constexpr int kBusy = 48;
constexpr int kBusyIdle = 1;
constexpr std::size_t kBlock = 4092;
constexpr std::size_t kPsram = epd::kFrameBytes;
constexpr std::array<std::uint8_t, 3> kSlowCommands{0x02, 0x04, 0x12};
constexpr const ui::DisplayProfile &kProfile =
    opensensor::crowpanel::kDisplayProfile;
#endif
constexpr epd::Rect kAll{.x = 0, .y = 0, .w = epd::kWidth, .h = epd::kHeight};

struct Block {
  std::size_t bytes = 0;
  std::uint32_t caps = 0;
};

// Everything the fakes know. reset() starts a new board.
struct World {
  std::string trace;
  std::int64_t now_us = 0;
  std::array<int, 64> level{};
  int busy_polls = 0;
  bool stuck = false;
  int slow_seen = 0;
  int stick_at = -1; // The slow command after which BUSY never clears.
  int sent = 0;
  int fail_at = -1; // The transfer that fails.
  int mallocs = 0;
  int fail_malloc = -1;
  std::map<const std::uint8_t *, Block> heap;
  int max_transfer = 0;
  int buses = 0;
  int devices = 0;
  bool fail_bus = false;
  bool fail_device = false;
  // What each command wrote after it, the last time it was sent.
  std::uint8_t command = 0;
  std::map<std::uint8_t, std::vector<std::uint8_t>> written;
};
World world;

void line(const char *format, auto... args) {
  std::array<char, 160> text{};
  std::snprintf(text.data(), text.size(), format, args...);
  world.trace += text.data();
  world.trace += '\n';
}

std::size_t held(std::uint32_t cap) {
  std::size_t bytes = 0;
  for (const auto &[data, block] : world.heap)
    if ((block.caps & cap) != 0)
      bytes += block.bytes;
  return bytes;
}

// The block that holds `p`, or nothing for the stack.
std::optional<Block> block_of(const std::uint8_t *p) {
  for (const auto &[data, block] : world.heap)
    if (p >= data && p < data + block.bytes)
      return block;
  return std::nullopt;
}

void result(const std::expected<void, epd::Error> &r) {
  line("= %s", r ? "ok" : epd::to_string(r.error()));
}

} // namespace

std::int64_t esp_timer_get_time() { return world.now_us; }

void vTaskDelay(TickType_t ticks) {
  world.now_us += std::int64_t{ticks} * 1000;
  line("D %u", static_cast<unsigned>(ticks));
}

void *heap_caps_malloc(std::size_t bytes, std::uint32_t caps) {
  if (world.mallocs++ == world.fail_malloc)
    return nullptr;
  auto *data = static_cast<std::uint8_t *>(std::malloc(bytes));
  CHECK(data != nullptr);
  std::memset(data, 0xA7, bytes);
  world.heap[data] = {.bytes = bytes, .caps = caps};
  return data;
}

void heap_caps_free(void *data) {
  if (data == nullptr)
    return;
  CHECK(world.heap.erase(static_cast<const std::uint8_t *>(data)) == 1);
  std::free(data);
}

esp_err_t gpio_config(const gpio_config_t *config) {
  line("C %llx %d", static_cast<unsigned long long>(config->pin_bit_mask),
       config->mode);
  return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t pin, std::uint32_t level) {
  world.level.at(static_cast<std::size_t>(pin)) = static_cast<int>(level);
  line("G %d %u", static_cast<int>(pin), static_cast<unsigned>(level));
  return ESP_OK;
}

int gpio_get_level(gpio_num_t pin) {
  CHECK(pin == kBusy);
  if (world.stuck)
    return 1 - kBusyIdle;
  if (world.busy_polls > 0) {
    --world.busy_polls;
    return 1 - kBusyIdle;
  }
  return kBusyIdle;
}

esp_err_t spi_bus_initialize(spi_host_device_t, const spi_bus_config_t *config,
                             spi_dma_chan_t) {
  if (world.fail_bus)
    return ESP_FAIL;
  ++world.buses;
  world.max_transfer = config->max_transfer_sz;
  return ESP_OK;
}

esp_err_t spi_bus_free(spi_host_device_t) {
  CHECK(world.devices == 0);
  --world.buses;
  return ESP_OK;
}

esp_err_t spi_bus_add_device(spi_host_device_t,
                             const spi_device_interface_config_t *config,
                             spi_device_handle_t *handle) {
  if (world.fail_device)
    return ESP_FAIL;
  ++world.devices;
  line("H mode=%d hz=%d cs=%d", config->mode, config->clock_speed_hz,
       config->spics_io_num);
  *handle = reinterpret_cast<spi_device_handle_t>(&world);
  return ESP_OK;
}

esp_err_t spi_bus_remove_device(spi_device_handle_t) {
  --world.devices;
  return ESP_OK;
}

esp_err_t spi_device_polling_transmit(spi_device_handle_t handle,
                                      spi_transaction_t *transaction) {
  CHECK(handle != nullptr && world.devices == 1);
  CHECK(transaction->length % 8 == 0 && transaction->length > 0);
  const std::size_t n = transaction->length / 8;
  CHECK(n <= static_cast<std::size_t>(world.max_transfer));
  const auto *data = static_cast<const std::uint8_t *>(transaction->tx_buffer);
  // ESP-IDF takes an internal copy for each PSRAM transfer, so none may
  // reach it. Whatever is no heap block here is a buffer on the stack.
  if (const auto block = block_of(data)) {
    CHECK((block->caps & MALLOC_CAP_SPIRAM) == 0);
    CHECK((block->caps & MALLOC_CAP_DMA) != 0);
  }
  const int dc = world.level[kDc];
  std::string text;
  if (n <= 64) {
    for (const std::uint8_t byte : std::span{data, n}) {
      std::array<char, 3> hex{};
      std::snprintf(hex.data(), hex.size(), "%02x", byte);
      text += hex.data();
    }
  } else {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const std::uint8_t byte : std::span{data, n})
      hash = (hash ^ byte) * 0x100000001b3ULL;
    std::array<char, 17> hex{};
    std::snprintf(hex.data(), hex.size(), "%016llx",
                  static_cast<unsigned long long>(hash));
    text = hex.data();
  }
  const bool fails = world.sent++ == world.fail_at;
  world.trace += fails ? "F " : "T ";
  world.trace += std::to_string(dc) + " " + std::to_string(n) + " " + text;
  world.trace += '\n';
  if (fails)
    return ESP_FAIL;
  if (dc == 0) {
    CHECK(n == 1);
    world.command = data[0];
    world.written[world.command].clear();
    if (std::ranges::contains(kSlowCommands, data[0])) {
      if (world.slow_seen++ == world.stick_at)
        world.stuck = true;
      world.busy_polls = 3;
    }
  } else {
    auto &out = world.written[world.command];
    out.insert(out.end(), data, data + n);
  }
  return ESP_OK;
}

#ifdef EPD_SSD1677
namespace board {
std::expected<void, PmicError> panel_power(bool on) {
  line("P %d", on);
  return {};
}
const char *to_string(PmicError) { return "pmic"; }
} // namespace board
#endif

namespace {

// A frame in PSRAM like the presenter's. Every seed gives other bytes, with
// no period near a block or a row.
class Frame {
public:
  explicit Frame(std::uint32_t seed)
      : data_(static_cast<std::uint8_t *>(
            heap_caps_malloc(epd::kFrameBytes, MALLOC_CAP_SPIRAM))) {
    fill(seed);
  }
  ~Frame() { heap_caps_free(data_); }
  Frame(const Frame &) = delete;
  Frame &operator=(const Frame &) = delete;
  void fill(std::uint32_t seed) {
    std::uint32_t state = seed * 2654435761U + 1U;
    for (std::uint8_t &byte : bytes()) {
      state = state * 1664525U + 1013904223U;
      byte = static_cast<std::uint8_t>(state >> 24);
    }
  }
  [[nodiscard]] std::span<std::uint8_t> bytes() {
    return {data_, epd::kFrameBytes};
  }
  [[nodiscard]] std::vector<std::uint8_t> copy() {
    return {data_, data_ + epd::kFrameBytes};
  }

private:
  std::uint8_t *data_;
};

void reset() {
  CHECK(world.heap.empty());
  world = World{};
}

// A driver never gives its memory back, the board keeps it for good. Free it
// so the next scenario starts clean.
void drop_driver_memory() {
  while (!world.heap.empty())
    heap_caps_free(const_cast<std::uint8_t *>(world.heap.begin()->first));
}

void print(const std::string &name) {
  std::printf("S %s\n%s", name.c_str(), world.trace.c_str());
}

template <typename Run> void scenario(const std::string &name, Run run) {
  reset();
  {
    Driver panel;
    Frame frame{1};
    run(panel, frame);
  }
  print(name);
  drop_driver_memory();
}

void show(Driver &panel, Frame &frame, epd::Refresh mode,
          epd::Rect window = kAll) {
  result(panel.show(frame.bytes(), mode, window));
}

// Shows frame `seed` and then writes over the caller's frame, as the next
// draw does, so a driver that only kept the pointer sends the wrong base.
void show_new(Driver &panel, Frame &frame, std::uint32_t seed,
              epd::Refresh mode, epd::Rect window = kAll) {
  frame.fill(seed);
  show(panel, frame, mode, window);
  frame.fill(99);
}

#ifdef EPD_SSD1677
// Partial windows whose bytes end one under, on and one over a block, then
// two blocks, the smallest one, a strip at each edge and the whole frame.
constexpr std::array<epd::Rect, 9> kWindows{{
    {.x = 8, .y = 3, .w = 63 * 8, .h = 65},
    {.x = 16, .y = 7, .w = 64 * 8, .h = 64},
    {.x = 0, .y = 9, .w = 17 * 8, .h = 241},
    {.x = 8, .y = 100, .w = 64 * 8, .h = 128},
    {.x = 792, .y = 479, .w = 8, .h = 1},
    {.x = 0, .y = 0, .w = 8, .h = 480},
    {.x = 792, .y = 0, .w = 8, .h = 480},
    {.x = 0, .y = 200, .w = 800, .h = 41},
    kAll,
}};
constexpr epd::Refresh kSecond = epd::Refresh::Fast;
#else
constexpr std::array<epd::Rect, 1> kWindows{{kAll}};
constexpr epd::Refresh kSecond = epd::Refresh::Full;
#endif

void normal_use() {
  scenario("full", [](Driver &panel, Frame &frame) {
    result(panel.begin());
    show_new(panel, frame, 1, epd::Refresh::Full);
    show_new(panel, frame, 2, kSecond);
    show_new(panel, frame, 3, epd::Refresh::Full);
  });
  scenario("partial-first-is-full", [](Driver &panel, Frame &frame) {
    result(panel.begin());
    show_new(panel, frame, 1, epd::Refresh::Partial, kWindows[0]);
  });
  for (std::size_t i = 0; i < kWindows.size(); ++i)
    scenario("partial-" + std::to_string(i), [i](Driver &panel, Frame &frame) {
      result(panel.begin());
      show_new(panel, frame, 1, epd::Refresh::Full);
      show_new(panel, frame, 2, epd::Refresh::Partial, kWindows[i]);
      show_new(panel, frame, 3, epd::Refresh::Partial, kWindows[i]);
      show_new(panel, frame, 4, epd::Refresh::Full);
      show_new(panel, frame, 5, epd::Refresh::Partial, kWindows[i]);
    });
  scenario("sleep", [](Driver &panel, Frame &frame) {
    result(panel.begin());
    panel.sleep();
    show_new(panel, frame, 1, epd::Refresh::Full);
    panel.sleep();
    panel.sleep();
    show_new(panel, frame, 2, epd::Refresh::Partial, kWindows[0]);
    show_new(panel, frame, 3, epd::Refresh::Partial, kWindows[0]);
  });
  scenario("refused", [](Driver &panel, Frame &frame) {
    show(panel, frame, epd::Refresh::Full);
    panel.sleep();
    result(panel.begin());
    result(panel.begin());
    result(panel.show(frame.bytes().first(epd::kFrameBytes - 1),
                      epd::Refresh::Full, kAll));
    show(panel, frame, epd::Refresh::Partial, {.x = 0, .y = 0, .w = 0, .h = 0});
    show(panel, frame, epd::Refresh::Partial, {.x = 4, .y = 0, .w = 8, .h = 8});
#ifndef EPD_SSD1677
    show(panel, frame, epd::Refresh::Fast);
#endif
  });
  // BUSY never clears after a reset, in begin() on the UC8276C, which then
  // refuses the controller, and in the first show() of either panel.
  scenario("stuck-at-begin", [](Driver &panel, Frame &frame) {
    world.stuck = true;
    result(panel.begin());
    show(panel, frame, epd::Refresh::Full);
    world.stuck = false;
    show(panel, frame, epd::Refresh::Partial, kWindows[0]);
  });
  scenario("stuck-at-reset", [](Driver &panel, Frame &frame) {
    result(panel.begin());
    show_new(panel, frame, 1, epd::Refresh::Full);
    panel.sleep();
    world.stuck = true;
    show_new(panel, frame, 2, epd::Refresh::Partial, kWindows[0]);
    world.stuck = false;
    show_new(panel, frame, 3, epd::Refresh::Partial, kWindows[0]);
  });
  scenario("begin-bus-fails", [](Driver &panel, Frame &) {
    world.fail_bus = true;
    result(panel.begin());
  });
  scenario("begin-device-fails", [](Driver &panel, Frame &) {
    world.fail_device = true;
    result(panel.begin());
  });
}

// The whole path from a drawn page to the glass, at every rotation. The
// first page goes out Full, a turn is Full and the next page is Partial.
void rotations() {
  constexpr std::array<ui::Rotation, 4> kTurns{
      ui::Rotation::R0, ui::Rotation::R90, ui::Rotation::R180,
      ui::Rotation::R270};
  scenario("rotation", [&kTurns](Driver &panel, Frame &frame) {
    std::vector<std::uint8_t> logical(kProfile.logical_frame_bytes());
    std::vector<std::uint8_t> shown(epd::kFrameBytes);
    auto presenter =
        ui::Presenter::create(kProfile, logical, frame.bytes(), shown);
    CHECK(presenter.has_value());
    result(panel.begin());
    for (const ui::Rotation turn : kTurns) {
      for (const int x : {8, 120}) {
        auto canvas = presenter->canvas(turn);
        CHECK(canvas.has_value());
        std::ranges::fill(logical, std::uint8_t{0});
        for (std::size_t i = static_cast<std::size_t>(x); i < 5000; i += 7)
          logical[i] = static_cast<std::uint8_t>(i);
        CHECK(presenter->compose());
        const ui::Plan plan = presenter->plan(false, false);
        line("= %s", epd::to_string(plan.mode));
        result(presenter->present(panel, plan));
      }
    }
  });
}

// Breaks a partial update at every transfer, then at every BUSY wait. The
// next one must start over from a reset with a full refresh.
void faults() {
  for (const auto mode : {epd::Refresh::Partial, epd::Refresh::Full}) {
    for (const bool spi : {true, false}) {
      for (int step = 0;; ++step) {
        bool reached = false;
        scenario(
            std::string{"fault-"} + epd::to_string(mode) +
                (spi ? "-spi-" : "-busy-") + std::to_string(step),
            [&](Driver &panel, Frame &frame) {
              result(panel.begin());
              if (mode == epd::Refresh::Partial)
                show_new(panel, frame, 1, epd::Refresh::Full);
              if (spi)
                world.fail_at = world.sent + step;
              else
                world.stick_at = world.slow_seen + step;
              frame.fill(2);
              const auto r = panel.show(frame.bytes(), mode, kWindows[0]);
              result(r);
              reached = !r;
              world.fail_at = -1;
              world.stick_at = -1;
              world.stuck = false;
              show_new(panel, frame, 3, epd::Refresh::Partial, kWindows[0]);
              show_new(panel, frame, 4, epd::Refresh::Partial, kWindows[0]);
            });
        if (!reached)
          break;
        CHECK(step < 200);
      }
    }
  }
}

// What the panel RAM holds, checked against the frames themselves and not
// against an older trace.
void planes() {
  reset();
  Driver panel;
  Frame frame{1};
  const auto first = frame.copy();
  CHECK(panel.begin().has_value());
#ifdef EPD_SSD1677
  const auto inverted = [](std::vector<std::uint8_t> bytes) {
    for (std::uint8_t &byte : bytes)
      byte = static_cast<std::uint8_t>(~byte);
    return bytes;
  };
  CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll).has_value());
  CHECK(world.written[0x24] == inverted(first));
  CHECK(world.written[0x26] == inverted(first));
  for (const epd::Rect &w : kWindows) {
    frame.fill(2);
    std::vector<std::uint8_t> want;
    for (int y = w.y; y < w.bottom(); ++y)
      for (int x = w.x / 8; x < w.right() / 8; ++x)
        want.push_back(
            frame.bytes()[static_cast<std::size_t>(y * epd::kWidth / 8 + x)]);
    CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, w).has_value());
    CHECK(world.written[0x24] == inverted(want));
    CHECK(world.written[0x26] == inverted(want));
  }
#else
  CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll).has_value());
  CHECK(world.written[0x10] == first && world.written[0x13] == first);
  frame.fill(2);
  const auto second = frame.copy();
  CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, kAll).has_value());
  CHECK(world.written[0x10] == first && world.written[0x13] == second);
  frame.fill(3);
  CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, kAll).has_value());
  CHECK(world.written[0x10] == second && world.written[0x13] == frame.copy());
#endif
}

// What the driver holds in each memory, that a refresh allocates nothing and
// that begin() gives everything back when an allocation fails.
void memory() {
  drop_driver_memory();
  reset();
  int allocations = 0;
  {
    Driver panel;
    CHECK(panel.begin().has_value());
    allocations = world.mallocs;
    CHECK(held(MALLOC_CAP_INTERNAL) == kBlock);
    CHECK(held(MALLOC_CAP_SPIRAM) == kPsram);
    Frame frame{1};
    const int before = world.mallocs;
    CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll).has_value());
    CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, kAll).has_value());
    CHECK(world.mallocs == before);
  }
  drop_driver_memory();
  for (int i = 0; i < allocations; ++i) {
    reset();
    world.fail_malloc = i;
    Driver panel;
    const auto r = panel.begin();
    CHECK(!r && r.error() == epd::Error::NoMemory);
    CHECK(world.heap.empty() && world.buses == 0 && world.devices == 0);
    CHECK(world.sent == 0);
    // The board goes on without a screen. A call still answers.
    Frame frame{1};
    CHECK(!panel.ready());
    CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll).error() ==
          epd::Error::NotReady);
    panel.sleep();
    CHECK(world.sent == 0);
  }
#ifndef EPD_SSD1677
  // A panel begin() refuses keeps no memory and no bus either.
  reset();
  world.stuck = true;
  {
    Driver panel;
    const auto r = panel.begin();
    CHECK(!r && r.error() == epd::Error::UnsupportedController);
    CHECK(world.heap.empty() && world.buses == 0 && world.devices == 0);
  }
#endif
}

} // namespace

// busy_ms() counts from the refresh command to the end of BUSY and nothing
// else, and drawn() names the real mode. The drivers before them have neither,
// so --baseline skips this.
template <typename P> void refresh_report() {
  if constexpr (epd::RefreshReport<P>) {
#ifdef EPD_SSD1677
    constexpr std::uint32_t kExpected = 160; // 100 ms, then 3 polls of 20.
#else
    constexpr std::uint32_t kExpected = 40; // 10 ms, then 3 polls of 10.
#endif
    reset();
    {
      P panel;
      Frame frame{1};
      CHECK(panel.busy_ms() == 0);
      CHECK(panel.begin());
      CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll));
      CHECK(panel.busy_ms() == kExpected);
      CHECK(panel.drawn() == epd::Refresh::Full);
      CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, kWindows[0]));
      CHECK(panel.busy_ms() == kExpected);
      CHECK(panel.drawn() == epd::Refresh::Partial);
#ifdef EPD_SSD1677
      // Only this driver has a fast refresh.
      CHECK(panel.show(frame.bytes(), epd::Refresh::Fast, kAll));
      CHECK(panel.busy_ms() == kExpected);
      CHECK(panel.drawn() == epd::Refresh::Fast);
#endif
      // A refused frame and a transfer that fails before the refresh.
      CHECK(!panel.show(frame.bytes().first(1), epd::Refresh::Full, kAll));
      CHECK(panel.busy_ms() == 0);
      CHECK(panel.show(frame.bytes(), epd::Refresh::Full, kAll));
      world.fail_at = world.sent;
      CHECK(!panel.show(frame.bytes(), epd::Refresh::Full, kAll));
      CHECK(panel.busy_ms() == 0);
      world.fail_at = -1;
      // A timeout counts, so the log shows the ten seconds. After the failure
      // the refresh is the second slow command, after the soft reset or power
      // on.
      world.stick_at = world.slow_seen + 1;
      const auto stuck = panel.show(frame.bytes(), epd::Refresh::Full, kAll);
      CHECK(!stuck && stuck.error() == epd::Error::BusyTimeout);
      CHECK(panel.busy_ms() >= 10000 && panel.busy_ms() <= 10200);
      // The base is gone, so the next partial goes out as a full one.
      world.stuck = false;
      world.stick_at = -1;
      CHECK(panel.show(frame.bytes(), epd::Refresh::Partial, kWindows[0]));
      CHECK(panel.drawn() == epd::Refresh::Full);
    }
    drop_driver_memory();
  }
}

int main(int argc, char **argv) {
  refresh_report<Driver>();
  normal_use();
  rotations();
  faults();
  // The drivers from before the streamer pass --trace-only, they hold other
  // memory.
  planes();
  if (argc < 2 || std::string_view{argv[1]} != "--trace-only")
    memory();
  else
    drop_driver_memory();
}
