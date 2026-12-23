#include "history_restore.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <expected>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <limits>
#include <new>
#include <nvs.h>
#include <optional>
#include <span>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include <debug_log.h>
#include <os_logger_cadence.h>
#include <parquet_columns.h>
#include <parquet_reader.h>

#include "restore_order.h"

// event_time_utc_us and co2_ppm are integer columns. The page
// decoder (parquet_columns.h) reads them as PLAIN or DELTA_BINARY_PACKED
// (#229), so the restore works with CONFIG_OS_LOGGER_DELTA_INTEGERS (#135) on
// or off. Footer statistics stay PLAIN under either encoding.

namespace opensensor::crowpanel {
namespace {

using restore_order::File;
using ui::History;
using ui::kMetricCount;

constexpr std::uint32_t kBudgetS = 24 * 60 * 60;
constexpr std::int64_t kDeadlineUs = 8'000'000;
// The first pass reads footers, newest file first, for at most half the
// deadline, so rows can still be read after it.
constexpr std::int64_t kFooterUs = kDeadlineUs / 2;
// 24 h at the board's 10 s cadence.
constexpr std::size_t kMaxRows = kBudgetS / 10;
// The largest file the writer makes, kMaxRowGroups groups of at most
// kMaxBatchRows rows.
constexpr std::size_t kFileRows =
    telemetry::kMaxRowGroups * oslogger::cadence::kMaxBatchRows;
constexpr std::size_t kMaxSeeded = 32; // boots
// 24 h touch 97 slots, the rest is for further files of a slot.
constexpr std::size_t kMaxFiles = 160;
constexpr std::size_t kPathBytes = 256;
constexpr std::size_t kDays = 2;
constexpr std::size_t kThingBytes = 37;

using restore_order::kMetricColumns;
static_assert(kMetricColumns.size() == kMetricCount);
static_assert(ui::index(ui::Metric::Pm1) == 0 &&
              ui::index(ui::Metric::Pm25) == 1 &&
              ui::index(ui::Metric::Pm4) == 2 &&
              ui::index(ui::Metric::Pm10) == 3 &&
              ui::index(ui::Metric::Co2) == 4 &&
              ui::index(ui::Metric::Temp) == 5 &&
              ui::index(ui::Metric::Rh) == 6);

enum class [[nodiscard]] Reason : std::uint8_t {
  NoThing,
  Memory,
  Path,
  NoFiles,
  Deadline,
  NoRows,
};

const char *reason_name(Reason reason) {
  using enum Reason;
  switch (reason) {
  case NoThing:
    return "no-thing";
  case Memory:
    return "memory";
  case Path:
    return "path";
  case NoFiles:
    return "no-files";
  case Deadline:
    return "deadline";
  case NoRows:
    return "no-rows";
  }
  return "unknown";
}

// Why the walk stopped before it ran out of boots.
enum class Cut : std::uint8_t { None, Budget, Rows, Boots, Deadline };

const char *cut_name(Cut cut) {
  using enum Cut;
  switch (cut) {
  case None:
    return "none";
  case Budget:
    return "budget";
  case Rows:
    return "rows";
  case Boots:
    return "boots";
  case Deadline:
    return "deadline";
  }
  return "unknown";
}

enum class [[nodiscard]] FileError : std::uint8_t {
  Open,
  Footer,
  Shape,
  Boot,
  Clock,
  Column,
};

struct Row {
  std::uint32_t mono_s = 0;
  std::array<float, kMetricCount> values{};
};

// All restore state, in PSRAM for the call only.
struct Workspace {
  telemetry::FileSummary summary{};
  std::array<std::uint8_t, telemetry::footer_capacity(telemetry::kMaxColumns)>
      footer{};
  std::array<std::uint8_t, 32 * 1024> page{};
  std::array<std::int64_t, kFileRows> int64s{};
  std::array<float, kFileRows> floats{};
  std::array<std::int32_t, kFileRows> int32s{};
  std::array<std::uint8_t, kFileRows> valid{};
  std::array<Row, kFileRows> file_rows{};
  std::array<std::uint8_t, kFileRows> file_ok{};
  std::array<Row, kMaxRows> rows{};
  std::array<File, kMaxFiles> files{};
  std::array<std::size_t, kMaxSeeded> starts{}; // first row of each boot
  std::array<std::uint32_t, kDays> days{}; // YYYYMMDD, newest first, 0 none
  std::array<char, kPathBytes> root{};
  std::array<char, kPathBytes> path{};
};

struct Summary {
  unsigned boots = 0;
  unsigned files = 0;
  unsigned skipped = 0;
  std::size_t rows = 0;
  std::uint64_t span_s = 0;
  Cut cut = Cut::None;
};

class Deadline {
public:
  Deadline(std::int64_t start, std::int64_t length) : end_(start + length) {}
  [[nodiscard]] bool expired() const { return esp_timer_get_time() >= end_; }
  // This deadline or `length` from now, whichever comes first.
  [[nodiscard]] Deadline within(std::int64_t length) const {
    Deadline out = *this;
    out.end_ = std::min(end_, esp_timer_get_time() + length);
    return out;
  }

private:
  std::int64_t end_;
};

// "<key><width digits>", for the year=, month= and day= folders.
std::optional<unsigned> folder_number(std::string_view name,
                                      std::string_view key, std::size_t width) {
  if (!name.starts_with(key) || name.size() != key.size() + width)
    return std::nullopt;
  unsigned value = 0;
  for (const char c : name.substr(key.size())) {
    if (c < '0' || c > '9')
      return std::nullopt;
    value = value * 10 + static_cast<unsigned>(c - '0');
  }
  return value;
}

template <class Visit> bool list_directory(const char *path, Visit &&visit) {
  DIR *dir = ::opendir(path);
  if (!dir)
    return false;
  while (const dirent *entry = ::readdir(dir))
    if (!visit(std::string_view{entry->d_name}))
      break;
  ::closedir(dir);
  return true;
}

template <class... Args>
bool format_path(std::array<char, kPathBytes> &out, const char *format,
                 Args... args) {
  const int length = std::snprintf(out.data(), out.size(), format, args...);
  return length > 0 && static_cast<std::size_t>(length) < out.size();
}

// Keeps the two largest values, largest first.
void keep_top(std::array<std::uint32_t, kDays> &top, std::uint32_t value) {
  if (value == top[0] || value == top[1])
    return;
  if (value > top[0]) {
    top[1] = top[0];
    top[0] = value;
  } else if (value > top[1]) {
    top[1] = value;
  }
}

std::array<std::uint32_t, kDays>
top_folders(const char *path, std::string_view key, std::size_t width) {
  std::array<std::uint32_t, kDays> top{};
  list_directory(path, [&](std::string_view name) {
    if (const auto value = folder_number(name, key, width); value && *value)
      keep_top(top, *value);
    return true;
  });
  return top;
}

// The two newest year=/month=/day= folders. They lie in the two newest
// months of the two newest years, so only those are listed.
void find_days(Workspace &ws) {
  ws.days = {};
  std::array<char, kPathBytes> path{};
  for (const std::uint32_t year : top_folders(ws.root.data(), "year=", 4)) {
    if (!year || !format_path(path, "%s/year=%04lu", ws.root.data(),
                              static_cast<unsigned long>(year)))
      continue;
    for (const std::uint32_t month : top_folders(path.data(), "month=", 2)) {
      std::array<char, kPathBytes> month_path{};
      if (!month || month > 12 ||
          !format_path(month_path, "%s/month=%02lu", path.data(),
                       static_cast<unsigned long>(month)))
        continue;
      for (const std::uint32_t day : top_folders(month_path.data(), "day=", 2))
        if (day && day <= 31)
          keep_top(ws.days, year * 10000 + month * 100 + day);
    }
  }
}

bool day_path(const Workspace &ws, std::uint32_t day,
              std::array<char, kPathBytes> &out) {
  return format_path(out, "%s/year=%04lu/month=%02lu/day=%02lu", ws.root.data(),
                     static_cast<unsigned long>(day / 10000),
                     static_cast<unsigned long>(day / 100 % 100),
                     static_cast<unsigned long>(day % 100));
}

// The newest dated files of both days, newest first, in ws.files.
std::size_t find_files(Workspace &ws, const Deadline &deadline) {
  std::size_t count = 0;
  for (const std::uint32_t day : ws.days) {
    if (!day || !day_path(ws, day, ws.path))
      continue;
    list_directory(ws.path.data(), [&](std::string_view name) {
      if (const auto key = restore_order::file_key(day, name))
        restore_order::keep_newest(ws.files, count, *key);
      return !deadline.expired();
    });
  }
  return count;
}

bool file_path(Workspace &ws, const File &file) {
  const auto parts = restore_order::key_parts(file.key);
  std::array<char, kPathBytes> directory{};
  if (!day_path(ws, parts.day, directory))
    return false;
  if (parts.number == 1)
    return format_path(ws.path, "%s/data_%04u.parquet", directory.data(),
                       parts.hhmm);
  return format_path(ws.path, "%s/data_%04u_%02u.parquet", directory.data(),
                     parts.hhmm, parts.number);
}

struct Source {
  int fd = -1;
  ~Source() {
    if (fd >= 0)
      ::close(fd);
  }
};

bool read_at(void *context, std::uint64_t offset, std::uint8_t *dest,
             std::size_t size) {
  const int fd = static_cast<Source *>(context)->fd;
  if (offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
      ::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0)
    return false;
  while (size) {
    const ssize_t got = ::read(fd, dest, size);
    if (got <= 0)
      return false;
    dest += got;
    size -= static_cast<std::size_t>(got);
  }
  return true;
}

float as_float(const Workspace &ws, telemetry::PhysicalType type,
               std::size_t i) {
  if (!ws.valid[i])
    return std::numeric_limits<float>::quiet_NaN();
  switch (type) {
  case telemetry::PhysicalType::Float:
    return ws.floats[i];
  case telemetry::PhysicalType::Int32:
    return static_cast<float>(ws.int32s[i]);
  case telemetry::PhysicalType::Int64:
    return static_cast<float>(ws.int64s[i]);
  default:
    return std::numeric_limits<float>::quiet_NaN();
  }
}

// Opens ws.path into `source` and decodes its footer into ws.summary.
std::expected<void, FileError> open_footer(Workspace &ws, Source &source) {
  source.fd = ::open(ws.path.data(), O_RDONLY);
  struct stat info{};
  if (source.fd < 0 || ::fstat(source.fd, &info) != 0 || info.st_size <= 0)
    return std::unexpected(FileError::Open);
  const auto footer = telemetry::read_parquet_footer(
      read_at, &source, static_cast<std::uint64_t>(info.st_size),
      ws.footer.data(), ws.footer.size(), ws.summary);
  if (!footer.ok)
    return std::unexpected(FileError::Footer);
  return {};
}

std::string_view footer_text(const Workspace &ws) {
  return {reinterpret_cast<const char *>(ws.footer.data()),
          std::min<std::size_t>(ws.summary.footer_size, ws.footer.size())};
}

// The index of the time column, an INT64 in every file of this layout.
std::optional<std::size_t> time_column(const Workspace &ws) {
  const auto index =
      telemetry::find_column(ws.summary, restore_order::kTimeColumn);
  if (!index ||
      ws.summary.columns[*index].type != telemetry::PhysicalType::Int64)
    return std::nullopt;
  return index;
}

// Reads the boot and the first time since boot of one file from its footer. No
// page is read.
std::expected<void, FileError> read_boot(Workspace &ws, File &file) {
  if (!file_path(ws, file))
    return std::unexpected(FileError::Open);
  Source source;
  if (const auto opened = open_footer(ws, source); !opened)
    return std::unexpected(opened.error());
  const auto boot = restore_order::footer_boot(footer_text(ws));
  if (!boot)
    return std::unexpected(FileError::Boot);
  const auto clock = restore_order::footer_clock(footer_text(ws));
  if (!clock)
    return std::unexpected(FileError::Clock);
  const auto time = time_column(ws);
  if (!time || ws.summary.row_group_count == 0 ||
      !ws.summary.row_groups[0].columns[*time].has_bounds)
    return std::unexpected(FileError::Column);
  file.boot = *boot;
  // Statistics are PLAIN little endian INT64 bits whatever the page encoding,
  // as the footer reader decoded them.
  file.first_us = restore_order::mono_us(
      *clock,
      std::bit_cast<std::int64_t>(ws.summary.row_groups[0].columns[*time].min));
  return {};
}

// Reads the footers, newest file first, and leaves the files with a known boot
// in reading order. A file it cannot read counts in `skipped`.
std::size_t order_files(Workspace &ws, std::size_t found,
                        const Deadline &deadline, unsigned &skipped) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < found && !deadline.expired(); ++i) {
    vTaskDelay(1); // let the idle tasks feed the task watchdog
    File file = ws.files[i];
    if (read_boot(ws, file))
      ws.files[count++] = file;
    else
      ++skipped;
  }
  restore_order::order(std::span{ws.files}.first(count));
  return count;
}

// Decodes the time since boot and chart metrics of one file into
// ws.file_rows, in file order. A missing metric column reads as NaN.
std::expected<std::size_t, FileError> read_file(Workspace &ws) {
  Source source;
  if (const auto opened = open_footer(ws, source); !opened)
    return std::unexpected(opened.error());
  const auto time = time_column(ws);
  if (!time || ws.summary.num_rows > kFileRows)
    return std::unexpected(FileError::Shape);
  const auto clock = restore_order::footer_clock(footer_text(ws));
  if (!clock)
    return std::unexpected(FileError::Clock);
  std::array<std::optional<std::size_t>, kMetricCount> metrics{};
  for (std::size_t m = 0; m < kMetricCount; ++m)
    metrics[m] = telemetry::find_column(ws.summary, kMetricColumns[m]);
  const telemetry::ColumnOutput out{.floats = ws.floats,
                                    .int64s = ws.int64s,
                                    .int32s = ws.int32s,
                                    .valid = ws.valid};
  std::size_t offset = 0;
  for (std::size_t g = 0; g < ws.summary.row_group_count; ++g) {
    const std::size_t rows = ws.summary.row_groups[g].num_rows;
    if (rows > kFileRows - offset)
      return std::unexpected(FileError::Shape);
    if (!telemetry::read_column(read_at, &source, ws.summary, g, *time, ws.page,
                                out))
      return std::unexpected(FileError::Column);
    for (std::size_t i = 0; i < rows; ++i) {
      const std::int64_t us = restore_order::mono_us(*clock, ws.int64s[i]);
      ws.file_ok[offset + i] = ws.valid[i];
      ws.file_rows[offset + i].mono_s =
          static_cast<std::uint32_t>(std::min<std::int64_t>(
              us / 1'000'000, std::numeric_limits<std::uint32_t>::max()));
    }
    for (std::size_t m = 0; m < kMetricCount; ++m) {
      const bool present =
          metrics[m] && telemetry::read_column(read_at, &source, ws.summary, g,
                                               *metrics[m], ws.page, out);
      for (std::size_t i = 0; i < rows; ++i)
        ws.file_rows[offset + i].values[m] =
            present ? as_float(ws, ws.summary.columns[*metrics[m]].type, i)
                    : std::numeric_limits<float>::quiet_NaN();
    }
    offset += rows;
  }
  return offset;
}

bool read_identity(std::array<char, kThingBytes> &thing) {
  nvs_handle_t settings;
  if (nvs_open("parquet", NVS_READONLY, &settings) != ESP_OK)
    return false;
  std::size_t length = thing.size();
  const bool found =
      nvs_get_str(settings, "thing", thing.data(), &length) == ESP_OK;
  nvs_close(settings);
  // The logger's lower case UUID, so the path can hold nothing else.
  return found && length == thing.size() &&
         std::all_of(thing.begin(), thing.end() - 1, [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-';
         });
}

// Reads the newest rows of the first `count` files of ws.files, newest boot
// first, and stores them at the end of ws.rows in time order. ws.starts[k] is
// the first row of the k-th boot.
void read_boots(Workspace &ws, std::size_t count, const Deadline &deadline,
                Summary &summary) {
  std::size_t pos = ws.rows.size();
  std::int64_t remaining = kBudgetS;
  for (std::size_t f = 0; f < count && summary.cut == Cut::None;) {
    if (summary.boots == ws.starts.size()) {
      summary.cut = Cut::Boots;
      break;
    }
    const restore_order::BootId boot = ws.files[f].boot;
    const std::size_t end = pos;
    std::optional<std::uint32_t> last_s;
    std::uint32_t cutoff = 0;
    bool done = false;
    for (; f < count && ws.files[f].boot == boot; ++f) {
      if (done)
        continue;
      vTaskDelay(1); // let the idle tasks feed the task watchdog
      if (deadline.expired()) {
        summary.cut = Cut::Deadline;
        break;
      }
      const auto rows = file_path(ws, ws.files[f])
                            ? read_file(ws)
                            : std::unexpected(FileError::Open);
      if (!rows) {
        ++summary.skipped;
        continue;
      }
      ++summary.files;
      for (std::size_t i = *rows; i-- > 0;) {
        if (!ws.file_ok[i])
          continue;
        const std::uint32_t mono_s = ws.file_rows[i].mono_s;
        if (!last_s) {
          last_s = mono_s;
          cutoff = mono_s > remaining
                       ? static_cast<std::uint32_t>(mono_s - remaining)
                       : 0;
        }
        if (mono_s < cutoff) {
          done = true;
          continue;
        }
        if (pos == 0) {
          summary.cut = Cut::Rows;
          done = true;
          break;
        }
        ws.rows[--pos] = ws.file_rows[i];
      }
    }
    if (pos == end)
      continue;
    const std::uint32_t span =
        *last_s > ws.rows[pos].mono_s ? *last_s - ws.rows[pos].mono_s : 0;
    ws.starts[summary.boots++] = pos;
    summary.span_s += span;
    remaining -= static_cast<std::int64_t>(span) + History::kDayStep;
    if (summary.cut == Cut::None && remaining <= 0)
      summary.cut = Cut::Budget;
  }
  summary.rows = ws.rows.size() - pos;
}

std::expected<Summary, Reason> restore(Workspace &ws, History &history,
                                       const char *output_directory,
                                       const Deadline &deadline) {
  std::array<char, kThingBytes> thing{};
  if (!read_identity(thing))
    return std::unexpected(Reason::NoThing);
  if (!format_path(ws.root, "%s/thing=%s", output_directory, thing.data()))
    return std::unexpected(Reason::Path);
  find_days(ws);
  const std::size_t found = find_files(ws, deadline);
  if (found == 0)
    return std::unexpected(Reason::NoFiles);
  Summary summary;
  const std::size_t count =
      order_files(ws, found, deadline.within(kFooterUs), summary.skipped);
  read_boots(ws, count, deadline, summary);
  if (summary.rows == 0)
    return std::unexpected(summary.cut == Cut::Deadline ? Reason::Deadline
                                                        : Reason::NoRows);
  for (std::size_t k = summary.boots; k-- > 0;) {
    const std::size_t end = k ? ws.starts[k - 1] : ws.rows.size();
    history.seed_boot();
    for (std::size_t i = ws.starts[k]; i < end; ++i)
      history.seed(ws.rows[i].mono_s, ws.rows[i].values);
  }
  history.finish_seed();
  return summary;
}

} // namespace

void restore_history(History &history, const char *output_directory) {
  const std::int64_t started = esp_timer_get_time();
  const Deadline deadline{started, kDeadlineUs};
  void *memory = heap_caps_malloc(sizeof(Workspace), MALLOC_CAP_SPIRAM);
  std::expected<Summary, Reason> result = std::unexpected(Reason::Memory);
  if (memory) {
    auto *ws = new (memory) Workspace();
    result = restore(*ws, history, output_directory, deadline);
    ws->~Workspace();
    heap_caps_free(memory);
  }
  const auto ms =
      static_cast<unsigned long>((esp_timer_get_time() - started) / 1000);
  if (!result) {
    oslog.printf("OS HISTORY restore=none reason=%s ms=%lu\n",
                 reason_name(result.error()), ms);
    return;
  }
  oslog.printf("OS HISTORY restored boots=%u files=%u rows=%u span_s=%lu "
               "ms=%lu skipped=%u cut=%s\n",
               result->boots, result->files,
               static_cast<unsigned>(result->rows),
               static_cast<unsigned long>(result->span_s), ms, result->skipped,
               cut_name(result->cut));
}

} // namespace opensensor::crowpanel
