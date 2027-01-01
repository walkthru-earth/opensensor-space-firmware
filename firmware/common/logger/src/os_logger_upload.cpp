#include "os_logger_upload.h"

#include "debug_log.h"
#include "device_config.h"
#include "os_logger.h"
#include "os_logger_copy_back.h"
#include "os_logger_upload_config.h"
#include "os_logger_upload_render.h"
#include "os_upload_device.h"
#include "os_upload_planner.h"
#include "os_upload_task.h"
#include "wifi_link.h"

#include "sdkconfig.h"

#include <dirent.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>

namespace oslogger::upload_port {
namespace {

namespace up = opensensor::upload;

#if defined(CONFIG_OS_UPLOAD_ENABLE)
constexpr bool kEnabled = true;
constexpr unsigned kTaskPriority = CONFIG_OS_UPLOAD_TASK_PRIO;
constexpr int kTaskCore = CONFIG_OS_UPLOAD_TASK_CORE;
#else
constexpr bool kEnabled = false;
constexpr unsigned kTaskPriority = 2;
constexpr int kTaskCore = -1;
#endif

// A worker job takes well under a second. A job the worker has not started
// after this long is withdrawn and the uploader waits for storage.
constexpr TickType_t kJobWait = pdMS_TO_TICKS(10000);
// Room for "<root>/<archive name>" and "<card>/upload/ledger/...".
constexpr std::size_t kPathMax = 512;

enum class Kind : std::uint8_t { Plan, Read, Record, Render, LoadPut, SavePut };
enum class Phase : std::uint8_t { Idle, Pending, Running, Done };

// One job. The worker reads the inputs and writes one result. Pointers name
// the upload task's memory, which it keeps until the job is Done or was
// withdrawn while still Pending.
struct Job {
  Kind kind = Kind::Plan;
  const up::PlannedObject *object = nullptr;
  std::uint64_t offset = 0;
  std::span<std::uint8_t> out{};
  const up::LedgerEntry *entry = nullptr;
  up::ObjectKind render_kind = up::ObjectKind::Collection;
  const up::CollectionContext *context = nullptr;
  // The destination's ledger_id, for Plan and Record.
  std::uint32_t ledger = 0;
  // The clock, for Plan. Files of its slot wait.
  std::int64_t utc_s = 0;
  // Plan offers the refused files once more.
  bool offer_refused = false;
  // Plan leaves out the files from this order() on.
  std::uint32_t wait_from = up::kNoWait;
  // The remembered PUT, which Plan offers first. Empty for none.
  std::string_view first{};
  // The remembered PUT, for LoadPut and SavePut. SavePut without one erases.
  up::SentPut *load = nullptr;
  const up::SentPut *save = nullptr;

  std::expected<up::PlanReply, up::StorageError> plan{};
  std::expected<std::size_t, up::StorageError> read{};
  std::expected<void, up::StorageError> record{};
  std::expected<std::span<const char>, up::RenderError> render{};
  std::expected<bool, up::StorageError> loaded{};
  std::expected<void, up::StorageError> saved{};
};

class ScopedBus {
public:
  ScopedBus() { lock_bus(); }
  ~ScopedBus() { unlock_bus(); }
  ScopedBus(const ScopedBus &) = delete;
  ScopedBus &operator=(const ScopedBus &) = delete;
};

// Planner memory, PSRAM, allocated on the first plan.
struct PlannerMemory {
  std::array<up::Candidate, up::kMaxDayFiles> candidates{};
  std::array<up::Source, up::kMaxDayFiles> sources{};
  std::array<char, up::kDayNameBytes> names{};
  std::array<char, up::kDayLedgerBytes> ledger{};
  std::array<std::string_view, up::kMaxDayFiles> recorded{};
  std::array<std::uint8_t, up::kMaxDayFiles> taken{};
  up::Planner planner{{.candidates = candidates,
                       .sources = sources,
                       .names = names,
                       .ledger = ledger,
                       .recorded = recorded,
                       .taken = taken}};
};

StartConfig start_config{};
char card_mount[64]{};
portMUX_TYPE slot_lock = portMUX_INITIALIZER_UNLOCKED;
Phase phase = Phase::Idle;
Job job{};
SemaphoreHandle_t job_done = nullptr;
PlannerMemory *planner_memory = nullptr;
bool planner_failed = false;

const char *root_of(up::Source source) {
  return source == up::Source::Card ? copy_back::worker::card_root()
                                    : copy_back::worker::flash_root();
}

bool join(std::array<char, kPathMax> &out, const char *root,
          std::string_view relative) {
  if (!root)
    return false;
  const int n =
      relative.empty()
          ? std::snprintf(out.data(), out.size(), "%s", root)
          : std::snprintf(out.data(), out.size(), "%s/%.*s", root,
                          static_cast<int>(relative.size()), relative.data());
  return n > 0 && static_cast<std::size_t>(n) < out.size();
}

// FatFs under the bus lock, one folder or file at a time.
class FatArchive final : public up::ArchiveFs {
public:
  std::expected<void, up::StorageError> list(up::Source source,
                                             std::string_view relative,
                                             up::EntrySink &sink) override {
    std::array<char, kPathMax> path{};
    const char *root = root_of(source);
    if (!root)
      return {};
    if (!join(path, root, relative))
      return std::unexpected(up::StorageError::Io);
    ScopedBus bus;
    DIR *dir = ::opendir(path.data());
    if (!dir)
      return errno == ENOENT ? std::expected<void, up::StorageError>{}
                             : std::unexpected(up::StorageError::Io);
    const std::size_t base = std::strlen(path.data());
    for (errno = 0;;) {
      const dirent *e = ::readdir(dir);
      if (!e)
        break;
      up::DirEntry entry{.name = e->d_name, .directory = e->d_type == DT_DIR};
      if (e->d_type == DT_REG) {
        struct stat st{};
        if (std::snprintf(path.data() + base, path.size() - base, "/%s",
                          e->d_name) > 0 &&
            ::stat(path.data(), &st) == 0)
          entry.bytes = static_cast<std::uint64_t>(st.st_size);
        path[base] = '\0';
      }
      sink.entry(entry);
      copy_back::worker::stamp_heartbeat();
    }
    const bool failed = errno != 0;
    ::closedir(dir);
    if (failed)
      return std::unexpected(up::StorageError::Io);
    return {};
  }

  std::expected<std::size_t, up::StorageError>
  read_ledger(std::string_view relative, std::span<char> out) override {
    std::array<char, kPathMax> path{};
    if (!join(path, card_mount, relative))
      return std::unexpected(up::StorageError::Io);
    ScopedBus bus;
    FILE *file = std::fopen(path.data(), "rb");
    if (!file)
      return errno == ENOENT ? std::expected<std::size_t, up::StorageError>{0}
                             : std::unexpected(up::StorageError::Io);
    const std::size_t got = std::fread(out.data(), 1, out.size(), file);
    // One more byte means the file is longer than the buffer.
    char extra;
    const bool longer =
        got == out.size() && std::fread(&extra, 1, 1, file) == 1;
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed || longer)
      return std::unexpected(up::StorageError::Io);
    return got;
  }

  std::expected<std::size_t, up::StorageError>
  read(up::Source source, std::string_view name, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    std::array<char, kPathMax> path{};
    if (!join(path, root_of(source), name))
      return std::unexpected(source == up::Source::Flash
                                 ? up::StorageError::Gone
                                 : up::StorageError::Io);
    ScopedBus bus;
    FILE *file = std::fopen(path.data(), "rb");
    if (!file)
      // A flash file copied back since the plan, or a card file that left.
      return std::unexpected(errno == ENOENT ? up::StorageError::Gone
                                             : up::StorageError::Io);
    std::size_t got = 0;
    if (std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0)
      got = std::fread(out.data(), 1, out.size(), file);
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed)
      return std::unexpected(up::StorageError::Io);
    return got;
  }
};

FatArchive archive;

up::Planner *planner() {
  if (planner_memory || planner_failed)
    return planner_memory ? &planner_memory->planner : nullptr;
  void *memory = heap_caps_malloc(sizeof(PlannerMemory),
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!memory) {
    planner_failed = true;
    oslog.printf("UPLOAD ERROR operation=allocate mem=psram bytes=%u "
                 "purpose=planner\n",
                 unsigned(sizeof(PlannerMemory)));
    return nullptr;
  }
  planner_memory = new (memory) PlannerMemory();
  return &planner_memory->planner;
}

// Appends one ledger line and syncs it. A torn tail from a reset gets its
// own line ended first, so the new line parses.
std::expected<void, up::StorageError> append(const up::LedgerEntry &entry,
                                             std::uint32_t ledger) {
  std::array<char, up::kLedgerLineMax> line{};
  const auto n = up::format_ledger_line(entry, line);
  if (!n)
    return std::unexpected(up::StorageError::Io);
  std::array<char, kPathMax> relative{};
  const auto p = up::ledger_day_path(ledger, entry.name, relative);
  if (!p)
    return std::unexpected(up::StorageError::Io);
  std::array<char, kPathMax> path{};
  if (!join(path, card_mount, std::string_view(relative.data(), *p)))
    return std::unexpected(up::StorageError::Io);
  char *slash = std::strrchr(path.data(), '/');
  *slash = '\0';
  const bool folder = copy_back::worker::make_directories(path.data());
  *slash = '/';
  if (!folder)
    return std::unexpected(up::StorageError::Io);
  ScopedBus bus;
  FILE *file = std::fopen(path.data(), "a+b");
  if (!file)
    return std::unexpected(up::StorageError::Io);
  // Check size before seeking back one byte: ESP-IDF vfs_fat_lseek passes a
  // negative SEEK_END position on a 0-byte file straight to FatFs f_lseek as
  // unsigned 0xFFFFFFFF, expanding a new ledger file toward 4 GiB.
  bool ok = std::fseek(file, 0, SEEK_END) == 0;
  const long size = ok ? std::ftell(file) : -1L;
  if (size < 0)
    ok = false;
  if (ok && size > 0) {
    ok = std::fseek(file, size - 1, SEEK_SET) == 0;
    const int last = ok ? std::fgetc(file) : EOF;
    // The file has at least one byte, so EOF here is a read error, not a
    // clean end. Writing then could join the new line to a torn tail, so
    // fail and write nothing.
    if (last == EOF)
      ok = false;
    // C requires a positioning call between a read and a write on one
    // stream. Append mode writes at the end whatever the position is.
    ok = ok && std::fseek(file, 0, SEEK_END) == 0;
    if (ok && last != '\n')
      ok = std::fputc('\n', file) != EOF;
  }
  ok = ok && std::fwrite(line.data(), 1, *n, file) == *n &&
       std::fflush(file) == 0 && ::fsync(fileno(file)) == 0;
  ok = std::fclose(file) == 0 && ok;
  if (!ok)
    return std::unexpected(up::StorageError::Io);
  return {};
}

// The remembered PUT in NVS `osup/put` (0007).
constexpr const char *kPutNamespace = "osup";
constexpr const char *kPutKey = "put";

std::expected<bool, up::StorageError> load_put(std::string_view own_thing,
                                               up::SentPut &out) {
  nvs_handle_t handle;
  const esp_err_t opened = nvs_open(kPutNamespace, NVS_READONLY, &handle);
  if (opened == ESP_ERR_NVS_NOT_FOUND)
    return false;
  if (opened != ESP_OK)
    return std::unexpected(up::StorageError::Io);
  std::array<std::uint8_t, up::kSentPutBytes> blob{};
  std::size_t size = blob.size();
  const esp_err_t got = nvs_get_blob(handle, kPutKey, blob.data(), &size);
  nvs_close(handle);
  if (got == ESP_ERR_NVS_NOT_FOUND)
    return false;
  if (got == ESP_OK &&
      up::decode_sent_put(std::span(blob).first(size), own_thing, out))
    return true;
  if (got != ESP_OK && got != ESP_ERR_NVS_INVALID_LENGTH)
    return std::unexpected(up::StorageError::Io);
  oslog.printf("UPLOAD WARN operation=load-put reason=damaged\n");
  return false;
}

std::expected<void, up::StorageError> save_put(const up::SentPut *put) {
  nvs_handle_t handle;
  bool ok = nvs_open(kPutNamespace, NVS_READWRITE, &handle) == ESP_OK;
  if (ok) {
    if (put) {
      std::array<std::uint8_t, up::kSentPutBytes> blob{};
      ok = up::encode_sent_put(*put, blob).has_value() &&
           nvs_set_blob(handle, kPutKey, blob.data(), blob.size()) == ESP_OK;
    } else {
      const esp_err_t erased = nvs_erase_key(handle, kPutKey);
      ok = erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND;
    }
    ok = ok && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
  }
  if (ok)
    return {};
  oslog.printf("UPLOAD ERROR operation=%s\n", put ? "save-put" : "erase-put");
  return std::unexpected(up::StorageError::Io);
}

void run(Job &j, bool storage_ready) {
  // NVS needs no card, and the ledger write that failed because the card left
  // is what SavePut is for.
  if (j.kind == Kind::LoadPut) {
    j.loaded = load_put(start_config.thing, *j.load);
    return;
  }
  if (j.kind == Kind::SavePut) {
    j.saved = save_put(j.save);
    return;
  }
  // The ledger is on the card, so every other job waits for it (0006).
  if (!storage_ready) {
    j.plan = std::unexpected(up::StorageError::NotReady);
    j.read = std::unexpected(up::StorageError::NotReady);
    j.record = std::unexpected(up::StorageError::NotReady);
    j.render = std::unexpected(up::RenderError::NotReady);
    return;
  }
  switch (j.kind) {
  case Kind::Plan:
    if (auto *p = planner())
      j.plan = p->plan(archive, start_config.thing, j.ledger, j.utc_s,
                       render::census(j.ledger), j.offer_refused, j.wait_from,
                       j.first);
    else
      j.plan = std::unexpected(up::StorageError::Io);
    return;
  case Kind::Read:
    j.read = archive.read(j.object->source, j.object->view(), j.offset, j.out);
    return;
  case Kind::Record:
    // The extent goes to NVS before the ledger line. A failed save or a
    // reset between the two leaves the Item unrecorded, so the next walk
    // puts it again (a 412) and folds it again, which changes nothing.
    if (j.entry->extent) {
      if (const auto folded = render::add_extent(*j.entry->extent, j.ledger);
          !folded) {
        j.record = std::unexpected(folded.error());
        return;
      }
    }
    // A file that is refused once more has its line.
    j.record = j.entry->refused() && planner_memory &&
                       planner_memory->planner.has_refused_line(j.entry->name)
                   ? std::expected<void, up::StorageError>{}
                   : append(*j.entry, j.ledger);
    if (!j.record)
      return;
    if (planner_memory)
      planner_memory->planner.recorded(*j.entry);
    if (j.entry->taken() || j.entry->refused())
      oslog.printf("PARQUET ERROR operation=upload reason=%s file=%.*s\n",
                   j.entry->taken() ? "taken" : "refused",
                   static_cast<int>(j.entry->name.size()),
                   j.entry->name.data());
    return;
  case Kind::Render:
    j.render = render::render(
        j.render_kind, *j.context,
        planner_memory ? planner_memory->planner.latest_mobility(archive)
                       : std::nullopt);
    return;
  case Kind::LoadPut:
  case Kind::SavePut:
    return;
  }
}

// Posts `j` and waits. False when the worker never took it.
bool call(Job &j) {
  portENTER_CRITICAL(&slot_lock);
  const bool free = phase == Phase::Idle;
  portEXIT_CRITICAL(&slot_lock);
  if (!free)
    return false;
  job = j;
  portENTER_CRITICAL(&slot_lock);
  phase = Phase::Pending;
  portEXIT_CRITICAL(&slot_lock);
  start_config.wake_worker();
  if (xSemaphoreTake(job_done, kJobWait) != pdTRUE) {
    portENTER_CRITICAL(&slot_lock);
    const bool withdrawn = phase == Phase::Pending;
    if (withdrawn)
      phase = Phase::Idle;
    portEXIT_CRITICAL(&slot_lock);
    if (withdrawn)
      return false;
    // The worker is in the job. It ends in bounded time.
    (void)xSemaphoreTake(job_done, portMAX_DELAY);
  }
  j = job;
  portENTER_CRITICAL(&slot_lock);
  phase = Phase::Idle;
  portEXIT_CRITICAL(&slot_lock);
  return true;
}

class WorkerPort final : public up::StoragePort {
public:
  std::expected<up::PlanReply, up::StorageError>
  plan(std::string_view, std::uint32_t ledger, std::int64_t utc_s,
       bool offer_refused, std::uint32_t wait_from,
       std::string_view first) override {
    // The worker plans for the logger's own Thing, the same id.
    Job j{.kind = Kind::Plan,
          .ledger = ledger,
          .utc_s = utc_s,
          .offer_refused = offer_refused,
          .wait_from = wait_from,
          .first = first};
    if (!call(j))
      return std::unexpected(up::StorageError::NotReady);
    return j.plan;
  }
  std::expected<std::size_t, up::StorageError>
  read(const up::PlannedObject &object, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    Job j{.kind = Kind::Read, .object = &object, .offset = offset, .out = out};
    if (!call(j))
      return std::unexpected(up::StorageError::NotReady);
    return j.read;
  }
  std::expected<void, up::StorageError> record(const up::LedgerEntry &entry,
                                               std::uint32_t ledger) override {
    Job j{.kind = Kind::Record, .entry = &entry, .ledger = ledger};
    if (!call(j))
      return std::unexpected(up::StorageError::NotReady);
    return j.record;
  }
  std::expected<std::span<const char>, up::RenderError>
  render(up::ObjectKind kind, const up::CollectionContext &context) override {
    Job j{.kind = Kind::Render, .render_kind = kind, .context = &context};
    if (!call(j))
      return std::unexpected(up::RenderError::NotReady);
    return j.render;
  }
  std::expected<bool, up::StorageError> load_put(std::string_view,
                                                 up::SentPut &out) override {
    Job j{.kind = Kind::LoadPut, .load = &out};
    if (!call(j))
      return std::unexpected(up::StorageError::NotReady);
    return j.loaded;
  }
  std::expected<void, up::StorageError>
  save_put(const up::SentPut *put) override {
    Job j{.kind = Kind::SavePut, .save = put};
    if (!call(j))
      return std::unexpected(up::StorageError::NotReady);
    return j.saved;
  }
};

// A Thing whose config memory could not be had uploads nothing.
class NoTarget final : public up::TargetSource {
public:
  std::uint32_t generation() const override { return 0; }
  std::uint32_t reloads() const override { return 0; }
  bool on() const override { return false; }
  std::expected<void, up::LoadError> load(up::StoredTarget &) override {
    return std::unexpected(up::LoadError::NoTarget);
  }
};

WorkerPort port;
NoTarget no_target;

bool network_up(void *) {
  const lan::Status s = lan::status();
  return std::strcmp(s.state, "connected") == 0 && s.ip[0] != '\0';
}

up::ClockSource clock(std::int64_t &utc_s, void *) {
  const ClockView view = clock_view();
  utc_s = view.utc_ns / 1000000000;
  return static_cast<up::ClockSource>(view.source);
}

bool card_ready_probe(void *) { return start_config.card_ready(); }

void owner(std::span<char> provider, std::size_t &provider_size,
           std::span<char> url, std::size_t &url_size, void *) {
  const auto settings = ::config::owner_settings();
  const auto copy = [](const auto &from, std::span<char> to,
                       std::size_t &size) {
    size = std::min(std::strlen(from.data()), to.size());
    std::memcpy(to.data(), from.data(), size);
  };
  copy(settings.provider, provider, provider_size);
  copy(settings.url, url, url_size);
}

void log_line(const char *line, void *) { oslog.println(line); }

void task_ended(void *) { start_config.wake_worker(); }

void start_enabled(const StartConfig &config) {
  start_config = config;
  // The card mount is the folder above the card archive, "/sd" for
  // "/sd/output". The ledger lives in upload/ledger/ there (0006).
  const char *root = copy_back::worker::card_root();
  const char *slash = root ? std::strrchr(root, '/') : nullptr;
  const std::size_t mount = slash ? static_cast<std::size_t>(slash - root) : 0;
  if (mount + 1 > sizeof(card_mount) || !config.wake_worker ||
      !config.card_ready) {
    oslog.printf("UPLOAD ERROR operation=start reason=bad-root\n");
    return;
  }
  std::memcpy(card_mount, root, mount);
  card_mount[mount] = '\0';
  render::begin({.thing = config.thing,
                 .template_json = config.template_json,
                 .template_bytes = config.template_bytes,
                 .template_sha256 = config.template_sha256,
                 .template_href = config.template_href});
  // The up. keys and their stored target (#144). The worker reads them at
  // its first idle pass.
  up::TargetSource *target = &no_target;
  if (config_port::begin())
    target = &config_port::target();
  job_done = xSemaphoreCreateBinary();
  if (!job_done) {
    oslog.printf("UPLOAD ERROR operation=start reason=no-semaphore\n");
    return;
  }
  static up::EngineConfig engine{};
  engine = {.thing = config.thing,
            .board = config.board,
            .tree = up::Tree::Root,
            .boot_id = config.boot,
            .firmware = config.firmware};
  const auto started =
      up::configure_task({.engine = engine,
                          .storage = &port,
                          .target = target,
                          .probes = {.network_up = network_up,
                                     .clock = clock,
                                     .storage_ready = card_ready_probe,
                                     .owner = owner,
                                     .log = log_line,
                                     .ended = task_ended},
                          .priority = kTaskPriority,
                          .core = kTaskCore});
  if (!started)
    oslog.printf("UPLOAD ERROR operation=start reason=%s\n",
                 up::task_error_name(started.error()));
  else
    oslog.printf("UPLOAD task=ready\n");
}

bool service_enabled(bool storage_ready) {
  config_port::service();
  portENTER_CRITICAL(&slot_lock);
  const bool pending = phase == Phase::Pending;
  if (pending)
    phase = Phase::Running;
  portEXIT_CRITICAL(&slot_lock);
  if (!pending)
    return false;
  run(job, storage_ready);
  portENTER_CRITICAL(&slot_lock);
  phase = Phase::Done;
  portEXIT_CRITICAL(&slot_lock);
  xSemaphoreGive(job_done);
  return true;
}

void finalized_enabled(const char *relative, bool sidecar) {
  // The Parquet and, when it was written, its File Item.
  if (planner_memory && relative)
    planner_memory->planner.changed(relative, sidecar ? 2 : 1);
  up::task_wake();
}

void copied_back_enabled(const char *relative) {
  if (planner_memory && relative)
    planner_memory->planner.changed(relative, 0);
  up::task_wake();
}

void mounted_enabled() {
  if (planner_memory)
    planner_memory->planner.reset();
  up::task_wake();
}

} // namespace

// A disabled image never names the internal functions, so the engine, the
// planner, esp_http_client and the TLS client stay out of it.
void start(const StartConfig &config) {
  if constexpr (kEnabled)
    start_enabled(config);
  else
    oslog.printf("UPLOAD task=off reason=disabled\n");
}

void service_task() {
  if constexpr (kEnabled)
    up::service_task();
}

long stack_free() {
  if constexpr (kEnabled)
    return up::task_stack_free();
  else
    return -1;
}

bool service(bool storage_ready) {
  if constexpr (kEnabled)
    return service_enabled(storage_ready);
  else
    return false;
}

void finalized(const char *relative, bool sidecar) {
  if constexpr (kEnabled)
    finalized_enabled(relative, sidecar);
}

const ossync::UploadConfig *config_hooks() {
  if constexpr (kEnabled)
    return config_port::hooks();
  else
    return nullptr;
}

void copied_back(const char *relative) {
  if constexpr (kEnabled)
    copied_back_enabled(relative);
}

void mounted() {
  if constexpr (kEnabled)
    mounted_enabled();
}

bool stopped() {
  if constexpr (kEnabled)
    return up::task_status().state == up::State::Stopped;
  else
    return false;
}

} // namespace oslogger::upload_port
