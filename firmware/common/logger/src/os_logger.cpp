#include "os_logger.h"
#include "crc_cache.h"
#include "debug_log.h"
#include "device_config.h"
#include "flash_volume.h"
#include "lz4_codec.h"
#include "os_crc32.h"
#include "os_logger_archive_reset.h"
#include "os_logger_archive_target.h"
#include "os_logger_codec_store.h"
#include "os_logger_copy_back.h"
#include "os_logger_device_id.h"
#include "os_logger_directory.h"
#include "os_logger_emergency_close.h"
#include "os_logger_encoding.h"
#include "os_logger_export.h"
#include "os_logger_factory_reset.h"
#include "os_logger_flash_copy.h"
#include "os_logger_footer.h"
#include "os_logger_hold.h"
#include "os_logger_list_job.h"
#include "os_logger_list_merge.h"
#include "os_logger_list_since.h"
#include "os_logger_live.h"
#include "os_logger_location.h"
#include "os_logger_paths.h"
#include "os_logger_pin_gate.h"
#include "os_logger_power.h"
#include "os_logger_provision.h"
#include "os_logger_roots.h"
#include "os_logger_rotation.h"
#include "os_logger_secret_slot.h"
#include "os_logger_slot_names.h"
#include "os_logger_status.h"
#include "os_logger_transfer_gate.h"
#include "os_logger_upload.h"
#include "os_logger_watchdog.h"
#include "os_logger_watchdog_apply.h"
#include "os_logger_work_queue.h"
#include "ota_lan.h"
#include "parquet_writer.h"
#include "sha256_stream.h"
#include "storage_governor.h"
#include "telemetry_logical.h"
#include "wifi_link.h"
#include <abort_signal.h>
#include <archive_files.h>
#include <archive_sync.h>
#include <ble_advert.h>
#include <boot_self_test.h>
#include <control_sync.h>
#include <os_gnss.h>
#include <os_notices.h>
#include <os_stac_item.h>
#include <sync_codec.h>
#include <sync_service.h>
#include <time_sync.h>
#include <utc_clock.h>

#include "os_console.h"
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <expected>
#include <fcntl.h>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
// After the ESP-IDF headers, which bring in sdkconfig.h.
#if CONFIG_OS_LOGGER_BENCH_STALL
#include "os_logger_bench_stall.h"
#endif

namespace oslogger {
namespace {
using namespace telemetry;
using Sample = LocationSample<Row>;
Config config;
Hooks hooks;
std::size_t field_count = 0;
std::size_t sequence = 0, event_time_utc_us = 0, clock_epoch = 0;
std::size_t monotonic_field = 0;
// The native GEOMETRY column (#83), field_count when the table has none.
std::size_t geometry_field = 0;
constexpr std::int32_t kClockNone = opensensor::utc::None;
constexpr std::int32_t kClockHost = opensensor::utc::Host;
constexpr std::int32_t kClockRtc = opensensor::utc::Rtc;
using opensensor::crc::crc32_update;
using opensensor::sync::get_i64;
using opensensor::sync::get_u16;
using opensensor::sync::get_u32;
using opensensor::sync::put_i64;
using opensensor::sync::put_u16;
using opensensor::sync::put_u32;
using opensensor::utc::days_from_civil;
namespace paths = opensensor::logger::paths;
// The "%.384s" name bounds below print at most one relative name.
static_assert(paths::kRelativeBytes == 384);
// OPEN refuses a sidecar over the largest Item the STAC sink writes (#143).
static_assert(opensensor::sync::kMaxSidecarBytes ==
              opensensor::stac::kMaxItemBytes);
constexpr std::size_t kMaxRows = cadence::kMaxBatchRows;
static_assert(kMaxRows <= telemetry::kLz4PageRows,
              "the LZ4 page scratch must hold a full RAM batch");
// Config::sample_interval_ms in microseconds, set once by begin().
std::int64_t sample_us = cadence::period_us(cadence::kDefaultSampleIntervalMs);
const char *kDirectory = "/sd/output";
const char *kBenchDirectory = "/sd/bench";
// One Parquet file in progress: created as `.partial`, grown by one row group
// per completed RAM batch (each fsynced), finalized with the footer at the
// window boundary, at kMaxRowGroups, or on an explicit flush. Rows already in
// a row group are on the card; only the RAM batch is lost on reset.
struct OutputFile {
  FILE *file = nullptr;
  Writer writer;
  Workspace workspace{};
  char stem[paths::kRelativeBytes]{}; // <partition>/data_HHMM[_NN]
  char partial[paths::kPathBytes]{};
  char *staging = nullptr; // stdio buffer, see WriterState
  // kDirectory, kBenchDirectory or flash_root. A file keeps its root until
  // it is finalized, and every path of the file is built from it.
  const char *root = nullptr;
  bool benchmark = false;
  // The UTC slot of the file and its number in it (decision record 0007).
  // Empty when the slot has no number left, see kFullSuffix.
  slot_names::Slot slot = 0;
  std::optional<slot_names::Choice> name;
  Codec codec = Codec::Uncompressed;
  config::LocationSettings location{};
  config::DeploymentId deployment{};
  std::int32_t epoch = 0;
  std::int64_t window = 0; // UTC seconds / rotation
  std::int64_t first = 0, last = 0;
  std::uint32_t rows = 0;
  std::uint32_t attempt = 0;
  std::int64_t opened_us = 0;
  std::uint64_t writer_us = 0, codec_us = 0, sync_us = 0;
  bool open() const { return file != nullptr; }
};
constexpr std::size_t kCrcCacheEntries = 64;
constexpr std::size_t kCrcScratchBytes = 4096;
static_assert(ossync::ArchiveSession::kReadHandles <=
                  opensensor::storage::kArchiveReadHandles,
              "mount max_files must cover every archive read handle");
struct WriterState {
  Sample rows[kMaxRows];
  Column columns[telemetry::kMaxColumns];
  OutputFile telemetry;
  // codec-test copies never touch the telemetry file. The benchmark file is
  // allocated from PSRAM only while codec-test runs and is null otherwise.
  OutputFile *benchmark = nullptr;
  Lz4Workspace lz4{};
  // Archive reads. Finalize-time CRCs for OPEN, the CRC read block and one
  // stdio buffer per persistent archive read handle. Worker only.
  opensensor::storage::CrcCache<kCrcCacheEntries> crc_cache;
  std::uint8_t crc_scratch[kCrcScratchBytes]{};
  char read_buffers[ossync::ArchiveSession::kReadHandles]
                   [ossync::ArchiveSession::kReadBufferBytes]{};
  // The `opensensor` footer JSON (#88) and the GeoParquet `geo` JSON (#83),
  // built by finalize_file. Worker only, here so they cost no worker stack.
  char footer_json[footer::kMaxJsonBytes + 1]{};
  char geo_json[footer::kMaxGeoJsonBytes]{};
  // The record of used file names (decision record 0007) and the buffers of
  // its card lookups. Worker only after begin().
  slot_names::Keeper names;
  char name_path[paths::kPathBytes]{};
};
// Telemetry stdio staging stays in internal RAM, distinct from the PSRAM row
// buffer. codec-test staging is PSRAM, allocated only while the test runs.
constexpr std::size_t kStagingBytes = 4096;
char staging_telemetry[kStagingBytes];
// The STAC File Item of the telemetry file (#142). Allocated in PSRAM by
// begin() only when the board passes Config::stac_columns, and null
// otherwise. Worker only. The geometry buffers hold the outline of any file,
// so the Item never needs more than this and the transient H3 heap.
namespace stac = opensensor::stac;
struct StacState {
  stac::Accumulator accumulator;
  std::array<opensensor::location::LngLat, stac::kGeometryCapacity.points>
      points{};
  std::array<opensensor::location::Ring, stac::kGeometryCapacity.rings> rings{};
  std::array<opensensor::location::Polygon, stac::kGeometryCapacity.polygons>
      polygons{};
  // The Item repeats file:checksum, so finalize hashes the file in the same
  // read as its CRC-32.
  opensensor::hash::Sha256Stream sha;
  // True while every row of the open telemetry file goes to the accumulator,
  // that is from its creation on.
  bool feeding = false;
};
StacState *stac_state = nullptr;
// Every row a telemetry file can hold fits the accumulator.
static_assert(std::size_t{kMaxRowGroups} * cadence::kMaxBatchRows <=
                  stac::kMaxRows,
              "the STAC accumulator must hold every row of one file");
struct Command {
  // SerialSecret and ControlSecret are markers with no payload. Their line or
  // request waits in serial_secret or control_secret (#171).
  enum class Source : std::uint8_t {
    Serial,
    Control,
    Network,
    SerialSecret,
    ControlSecret
  };
  Source source = Source::Serial;
  char text[2 * ble::kMaxControlBytes + 32]{};
  std::int64_t received_mono_us = 0;
  ble::ControlRequest control{};
  lan::TimeAnchor network_time{};
};
WriterState *writer_state = nullptr;
QueueHandle_t samples = nullptr;
QueueHandle_t commands = nullptr;
// A serial line or a radio request that carries a PIN or a credential waits
// here, never in the queue, and is wiped once served (#171,
// os_logger_secret_slot.h).
using SerialLine = std::array<char, sizeof(Command::text)>;
SecretSlot<SerialLine> serial_secret;
SecretSlot<ble::ControlRequest> control_secret;

// Puts a slot's value in PSRAM, so the two slots add no 1.6 KiB to internal
// DRAM next to Wi-Fi and NimBLE. Without it every secret command is refused
// as busy and logging goes on.
template <typename T>
void attach_psram(SecretSlot<T> &slot, const char *purpose) {
  void *memory =
      heap_caps_calloc(1, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (memory == nullptr) {
    oslog.printf("PARQUET ERROR operation=allocate mem=psram bytes=%u "
                 "purpose=%s logging=true\n",
                 unsigned(sizeof(T)), purpose);
    return;
  }
  slot.attach(new (memory) T{});
}
// The PIN gate failure count, kept across a chip reset and lost on power-on
// (os_logger_pin_gate.h). begin() builds the gate, only the worker checks.
RTC_NOINIT_ATTR pin_gate::Retained pin_retained;
std::optional<pin_gate::Gate> pin_gate_state;
SemaphoreHandle_t spi_mutex = nullptr;
SemaphoreHandle_t worker_wakeup = nullptr;
// Raised by report_battery() on the main loop, run only by the storage worker.
power::EmergencyClose emergency_close;
// The battery pause (#167). report_battery() on the main loop writes both,
// collect(), the hold drain, the worker and notices() read them. A pause
// stores no row until Ok or external power, the generation counts pauses so
// the worker sweeps each one once.
std::atomic<bool> battery_paused{false};
std::atomic<std::uint32_t> pause_generation{0};
std::int64_t uptime_ms() { return esp_timer_get_time() / 1000; }
ossync::ServiceConfig sync_config{};
std::atomic<std::uint32_t> dropped{0}, errors{0}, finalized{0}, buffered{0};
// The hold queue (decision record 0005), mirrored for STATUS and notices().
// held_rows counts rows waiting for the first anchor, hold_dropping is true
// once a full queue dropped its oldest row on this boot.
std::atomic<std::uint32_t> held_rows{0};
std::atomic<bool> hold_dropping{false};
// Mirrored by the worker after each pass, can_commit() of that pass: a row
// handed over now reaches the card or the flash fallback. The drain waits on
// it and notices() reads it from any task.
std::atomic<bool> rows_writable{false};
std::atomic<bool> storage_decided{false};
// Mirrored with rows_writable: the next commit goes to the flash fallback,
// the open flash file or a new one. notices() raises flash_fallback (#216).
std::atomic<bool> rows_to_flash{false};
std::atomic<std::uint32_t> write_us{0}, sync_us{0}, queue_peak{0};
std::atomic<std::uint32_t> total_kib{0}, used_kib{0};
// Worker state mirrored for the BLE `status` document, which any task may
// build.
std::atomic<std::uint32_t> partials_seen{0}, partials_quarantined{0};
std::atomic<std::uint64_t> quarantine_bytes{0};
// Rows/row groups already on the card in the open .partial (footer pending).
std::atomic<std::uint32_t> open_rows{0}, open_groups{0};
std::atomic<bool> worker_failed{false}, storage_ok{false};
// Boot self test (#40). Main loop only. sensor_field is field_count when the
// board names no field, and an unknown name fails the sensor check.
namespace selftest = opensensor::selftest;
selftest::Check radio_check = selftest::Check::Pending;
selftest::Check sensor_check = selftest::Check::Pending;
std::size_t sensor_field = 0;
std::int64_t self_test_start_us = 0;
bool self_test_done = false;
// Storage worker only. Mirrored to sd_state for STATUS.
storage::Governor governor;
std::atomic<std::uint8_t> sd_state{
    static_cast<std::uint8_t>(storage::State::Retry)};
std::uint32_t quarantine_counter = 0; // unique per boot
// Advertising bit `new_files`: set when a file finalizes, cleared when a LIST
// has been answered on any link and no file finalized during its walk (that
// phone now knows, and a phone that then fails its download is covered by its
// periodic run).
// docs/shared/ble-sync-protocol.md.
std::atomic<bool> unlisted_files{false};
// LIST_SINCE state (os_logger_list_since.h). Storage worker only, except
// mount_epoch, which STATUS reads. The FAT volume serial of this mount, 0
// when unknown.
namespace list_since = opensensor::logger::list_since;
std::atomic<std::uint32_t> mount_epoch{0};
// The lowest day of a file of this boot.
list_since::Tracker since_state;
// Flash fallback archive (decision record 0004). Storage worker only.
namespace archive_target = opensensor::logger::archive_target;
namespace flash_copy = opensensor::logger::flash_copy;
namespace list_merge = opensensor::logger::list_merge;
// config.fallback_directory, nullptr without the volume. flash_ready once
// the worker made sure the root exists.
const char *flash_root = nullptr;
bool flash_ready = false;
// True while the flash root may hold a file. Set at boot and by each flash
// write, cleared when a copy pass finds the root empty. LIST_SINCE answers
// with the full listing meanwhile.
bool flash_holds_files = false;
// Free bytes of the flash volume, read at boot, after each flash write and
// after each copy. flash_full follows the reserve check for its log line.
std::uint64_t flash_free = 0;
bool flash_full = false;
// A failed flash write pauses new flash files until this uptime second, so
// a broken volume never loops.
std::int64_t flash_retry_at = 0;
// The root of the next telemetry file. Set by the caller of commit().
const char *next_root = nullptr;
archive_target::Target storage_target = archive_target::Target::None;
bool storage_target_logged = false;
// What the card showed at its last write, and the uptime second of a failed
// probe write test. A probe asks it before it closes a flash file to test
// the card, and a copy back failure asks it before it fails the card.
archive_target::CardWrites card_writes = archive_target::CardWrites::Untested;
std::int64_t card_failed_at = 0;
// Files copied back over the life of the board, kept in NVS. A mount shifts
// the volume serial by them, so a LIST_SINCE cursor from before a copy never
// reads as current, not even after a reboot.
list_since::CopyCounter copy_count;
// The count could not be read or stored, logged once per boot.
bool copy_count_logged = false;

bool on_flash(const OutputFile &file) {
  return flash_root && file.root == flash_root;
}

// The card walk runs while the card is mounted. With a flash root it also
// sits out Retry, so a pulled card never fails a LIST that flash can answer.
bool card_listable() {
  return storage_ok.load() &&
         (!flash_ready || governor.state() != storage::State::Retry);
}

// LIST and OPEN have something to read. ERROR 8 only when neither root is
// usable (decision record 0004, item 7).
bool archive_ready(bool storage_ready) { return storage_ready || flash_ready; }
std::int64_t boot_hi = 0, boot_lo = 0, device = 0, next_sample_us = 0;
std::int64_t sample_sequence = 0;
std::atomic<std::int64_t> missed_deadlines{0};
// Worker liveness: the loop and every long walk stamp this; poll warns when
// it stops moving for 5 s, and the watchdog supervisor resets the chip when
// it stops for CONFIG_OS_LOGGER_WORKER_WDT_TIMEOUT_S. begin() seeds it before
// the worker starts, so a worker that never stamps still ages out.
std::atomic<std::int64_t> worker_heartbeat_us{0};
#if CONFIG_OS_LOGGER_WORKER_WDT
// Survives the task-watchdog panic reset, lost on power-on.
RTC_NOINIT_ATTR watchdog::Guard stall_guard;
std::atomic<esp_task_wdt_user_handle_t> worker_wdt{nullptr};
#endif
// The single heartbeat stamp. It also feeds the worker's task-watchdog user.
void stamp_heartbeat() {
  worker_heartbeat_us = esp_timer_get_time();
#if CONFIG_OS_LOGGER_WORKER_WDT
  if (auto *user = worker_wdt.load())
    esp_task_wdt_reset_user(user);
#endif
}
TaskHandle_t worker_task = nullptr;
// The longest the worker waits for begin() to print PARQUET BEGIN.
constexpr std::uint32_t kWorkerStartWaitMs = 5000;
#if CONFIG_OS_LOGGER_WORKER_WDT
static_assert(kWorkerStartWaitMs <
                  CONFIG_OS_LOGGER_WORKER_WDT_TIMEOUT_S * 1000U,
              "the start wait must end before the worker watchdog trips");
#endif
char boot_text[33]{};
char device_text[device_id::kTextBytes]{};
char thing_text[thing_id::kTextBytes]{};
portMUX_TYPE clock_mutex = portMUX_INITIALIZER_UNLOCKED;
// Guards the pair sd_state and worker_failed, so logging_view() never pairs a
// new storage state with the failure flag of the previous one.
portMUX_TYPE storage_mutex = portMUX_INITIALIZER_UNLOCKED;
std::int64_t anchor_mono_us = 0, anchor_utc_ns = 0;
std::int32_t clock_generation = 0;
// The first anchor this boot accepted, under clock_mutex. Rows held before it
// are dated from it (decision record 0005), whatever anchor came later.
hold::Anchor first_anchor{};
std::int32_t clock_source = kClockNone;
// A host sync asks the main task to copy the anchor through the optional
// board RTC callback; the storage worker never performs board RTC IO.
std::atomic<bool> rtc_write_pending{false};
std::atomic<std::int64_t> rtc_write_requested_us{0};
std::atomic<std::int32_t> rtc_state{0}; // 0 unread, 1 seeded, 2 unusable
bool mounted = false;
// Set once by begin(). Atomic because notices() reads it from any task.
std::atomic<bool> accepting{false};
std::atomic<bool> archive_reset{false};
// The outcome of that erase for the board screen, set by the storage worker.
std::atomic<ArchiveErase> archive_erase{ArchiveErase::None};
// begin() replaces this with the stored codec, or the default when nothing
// usable is stored, before the worker starts.
std::atomic<Codec> selected_codec{codec_store::kDefault};
const char *codec_name(Codec codec) {
  return codec == Codec::Lz4Raw ? "LZ4_RAW" : "UNCOMPRESSED";
}

class BusLock {
public:
  BusLock() { lock_bus(); }
  ~BusLock() { unlock_bus(); }
};

// Writer output. Each block that reaches the file is confirmed progress, so it
// stamps the heartbeat after the write and never before. A write that never
// returns still trips the watchdog, a slow one that keeps moving does not.
bool sink(void *context, const std::uint8_t *data, std::size_t size) {
  BusLock lock;
  FILE *file = static_cast<FILE *>(context);
  std::size_t written = 0;
  while (written < size) {
    const std::size_t count =
        std::fwrite(data + written, 1, size - written, file);
    if (!count) {
      // Preserve the first useful errno when stdio reports only its error bit.
      if (!errno && std::ferror(file))
        errno = EIO;
      return false;
    }
    written += count;
    stamp_heartbeat();
  }
  return true;
}

// Cache key of a finalized file (crc_cache.h) under the bus lock.
bool crc_key(const char *path, opensensor::storage::CrcKey &key) {
  BusLock lock;
  return opensensor::storage::crc_stat_key(path, key);
}

// CRC-32 of check.size bytes of `file` from its current position, into
// check.crc. A short read sets check.io_error. A started `sha` gets the same
// bytes.
bool crc_file(FILE *file, ossync::FileCheck &check,
              opensensor::hash::Sha256Stream *sha) {
  std::uint32_t crc = opensensor::crc::kCrc32Init, read_bytes = 0;
  while (read_bytes < check.size) {
    std::size_t count;
    {
      BusLock lock;
      count = std::fread(writer_state->crc_scratch, 1, kCrcScratchBytes, file);
    }
    if (!count) {
      check.io_error = true;
      return false;
    }
    crc = crc32_update(crc, {writer_state->crc_scratch, count});
    if (sha)
      sha->update({writer_state->crc_scratch, count});
    read_bytes += count;
    stamp_heartbeat(); // a 1 MiB CRC pass is progress, not a stall
  }
  if (read_bytes != check.size)
    return false;
  check.crc = opensensor::crc::crc32_finish(crc);
  return true;
}

// Structural completion check and CRC-32 of `file`, an open stream. PyArrow +
// DuckDB perform conformance. With use_cache, an entry matching path, size
// and mtime replaces the full read, and a computed CRC is remembered. A
// failed seek or a short read sets check.io_error. A started `sha` gets the
// same bytes as the CRC from the same reads, and the caller finishes it. A
// cache hit skips the read, so a caller that hashes passes use_cache false.
bool check_file(const char *path, FILE *file, ossync::FileCheck &check,
                bool use_cache, opensensor::hash::Sha256Stream *sha = nullptr) {
  std::uint8_t magic[4]{}, tail[8]{};
  bool ok = false;
  {
    BusLock lock;
    check.io_error = true;
    if (std::fseek(file, 0, SEEK_END) == 0) {
      const long length = std::ftell(file);
      check.io_error = length < 0;
      if (length >= 12 && length <= 1048576) {
        check.size = static_cast<std::uint32_t>(length);
        const bool read = std::fseek(file, 0, SEEK_SET) == 0 &&
                          std::fread(magic, 1, 4, file) == 4 &&
                          // seek-size-checked: length >= 12, file is rb
                          std::fseek(file, -8, SEEK_END) == 0 &&
                          std::fread(tail, 1, 8, file) == 8;
        ok =
            read && opensensor::sync::parquet_complete(check.size, magic, tail);
        check.io_error = !read || (ok && std::fseek(file, 0, SEEK_SET) != 0);
        ok = ok && !check.io_error;
      }
    }
  }
  if (!ok)
    return false;
  opensensor::storage::CrcKey key;
  const bool keyed = use_cache && crc_key(path, key) && key.size == check.size;
  auto &cache = writer_state->crc_cache;
  check.cached = keyed && cache.lookup(key, check.crc);
  if (check.cached)
    return true;
  if (!crc_file(file, check, sha))
    return false;
  if (keyed)
    cache.insert(key, check.crc);
  return true;
}

// Size and CRC-32 of a closed file, read once. A started `sha` gets the same
// bytes, see check_file.
bool finalized_file(const char *path, std::uint32_t &size, std::uint32_t &crc,
                    opensensor::hash::Sha256Stream *sha = nullptr) {
  FILE *file = nullptr;
  {
    BusLock lock;
    file = std::fopen(path, "rb");
  }
  if (!file)
    return false;
  ossync::FileCheck check;
  bool ok = check_file(path, file, check, false, sha);
  {
    BusLock lock;
    ok = std::fclose(file) == 0 && ok;
  }
  size = check.size;
  crc = check.crc;
  return ok;
}

// Called once a file is finalized under its ready name, so the first OPEN
// skips the full CRC read.
void remember_crc(const char *path, std::uint32_t size, std::uint32_t crc) {
  opensensor::storage::CrcKey key;
  if (crc_key(path, key) && key.size == size)
    writer_state->crc_cache.insert(key, crc);
}

void prepare_columns() {
  for (std::size_t i = 0; i < field_count; ++i) {
    const auto &field = config.fields[i];
    const auto logical = logical_for(field.type, field.unit);
    writer_state->columns[i] = Column{
        field.name, field.type, &writer_state->rows[0].data[i], sizeof(Sample),
        &writer_state->rows[0].valid[i], sizeof(Sample), logical,
        // 1-based dictionary position, see
        // oslogger::Config::fields.
        static_cast<std::int32_t>(i + 1)};
  }
}

// NVS behind thing_id::load_or_create (#225). The handle opens read-write so
// a first boot can store a new id.
struct ThingIdStore {
  nvs_handle_t handle{};
  int open() { return nvs_open(thing_id::kNamespace, NVS_READWRITE, &handle); }
  int get(std::span<char, thing_id::kTextBytes> out, std::size_t &length) {
    return nvs_get_str(handle, thing_id::kKey, out.data(), &length);
  }
  int set(const char *text) {
    return nvs_set_str(handle, thing_id::kKey, text);
  }
  int commit() { return nvs_commit(handle); }
  void close() { nvs_close(handle); }
};
static_assert(thing_id::kOk == ESP_OK);
static_assert(thing_id::kNotFound == ESP_ERR_NVS_NOT_FOUND);

std::expected<thing_id::Origin, thing_id::Error> thing_identity() {
  ThingIdStore store;
  return thing_id::load_or_create(
      store, std::span<char, thing_id::kTextBytes>{thing_text},
      [](std::array<std::uint8_t, 16> &id) {
        esp_fill_random(id.data(), id.size());
      });
}

// NVS behind device_id::load_or_create (#172), the salt blob beside `thing`.
struct DeviceSaltStore {
  nvs_handle_t handle{};
  int open() { return nvs_open(device_id::kNamespace, NVS_READWRITE, &handle); }
  int get(std::span<std::uint8_t, device_id::kSaltBytes> out,
          std::size_t &length) {
    return nvs_get_blob(handle, device_id::kKey, out.data(), &length);
  }
  int set(std::span<const std::uint8_t, device_id::kSaltBytes> salt) {
    return nvs_set_blob(handle, device_id::kKey, salt.data(), salt.size());
  }
  int commit() { return nvs_commit(handle); }
  void close() { nvs_close(handle); }
};
static_assert(device_id::kOk == ESP_OK);
static_assert(device_id::kNotFound == ESP_ERR_NVS_NOT_FOUND);

void fill_salt(device_id::Salt &salt) {
  esp_fill_random(salt.data(), salt.size());
}

// The salted device id of this device (#172). The MAC and the salt are wiped
// before it returns.
[[nodiscard]] std::expected<std::int64_t, device_id::Error> device_identity() {
  device_id::Salt salt{};
  DeviceSaltStore store;
  if (auto loaded = device_id::load_or_create(store, salt, fill_salt); !loaded)
    return std::unexpected(loaded.error());
  device_id::Mac mac{};
  const esp_err_t read = esp_read_mac(mac.data(), ESP_MAC_WIFI_STA);
  std::expected<std::int64_t, device_id::Error> id =
      read == ESP_OK ? device_id::derive(salt, mac)
                     : std::unexpected(device_id::Error{
                           .stage = device_id::Stage::Mac, .code = read});
  wipe_bytes(mac);
  wipe_bytes(salt);
  return id;
}

bool make_directories(const char *path) {
  char copy[paths::kPathBytes];
  if (std::strlen(path) >= sizeof(copy))
    return false;
  std::strcpy(copy, path);
  // The board already mounted its filesystem; create directories only.
  for (char *part = copy + 1;; ++part) {
    if (*part != '/' && *part != '\0')
      continue;
    const char saved = *part;
    *part = '\0';
    bool ok;
    {
      BusLock lock;
      ok = opensensor::logger::detail::ensure_directory(copy);
    }
    *part = saved;
    if (!ok)
      return false;
    if (!saved)
      return true;
  }
}

// Rows per row group for the current rotation window and sample period, see
// cadence::rows_per_group. The RAM batch (loss window) never exceeds kMaxRows.
std::size_t rows_per_group() {
  return cadence::rows_per_group(config.sample_interval_ms);
}

// The worker takes only rows with a UTC time (see row_dated).
std::int64_t window_index(const Sample &row) {
  return rotation_window(row.data[event_time_utc_us] / 1000000);
}

// No row is stored without a real UTC time (decision record 0005). The hold
// dates the rows from before the first anchor, so none should get here.
bool row_dated(const Sample &row) { return row.valid[event_time_utc_us] != 0; }

// Whether `row` may join the file/batch that `reference` started: same clock
// epoch, and the same UTC window (never across midnight or a clock
// correction).
bool same_window(const Sample &row, std::int32_t epoch, std::int64_t window) {
  return same_rotation_window(static_cast<std::int32_t>(row.data[clock_epoch]),
                              window_index(row), epoch, window);
}

struct ArchiveDirectoryIO {
  static DIR *open(const char *path) {
    BusLock lock;
    return ::opendir(path);
  }
  static const struct dirent *read(DIR *directory) {
    stamp_heartbeat(); // archive walks are progress, not a stall
    BusLock lock;
    errno = 0;
    return ::readdir(directory);
  }
  // FatFs stat() looks the name up again from the start of its directory,
  // so a directory of n entries costs about n squared entry reads. Fine at
  // the 96 files of a day folder.
  static int inspect(const char *path, struct stat *info) {
    BusLock lock;
    return ::stat(path, info);
  }
  static int close(DIR *directory) {
    BusLock lock;
    return ::closedir(directory);
  }
};

// Adds the quarantine moves, one bus lock per call.
struct StorageIO : ArchiveDirectoryIO {
  static bool make_directories(const char *path) {
    return oslogger::make_directories(path);
  }
  static bool exists(const char *path) {
    BusLock lock;
    return ::access(path, F_OK) == 0;
  }
  static int rename(const char *from, const char *to) {
    BusLock lock;
    return ::rename(from, to);
  }
};

// Moves the .partial at `relative` below `root` into provenance quarantine,
// unless its finalized sibling exists (possible FAT crosslink after a power
// cut inside rename). Suspects stay untouched. Nothing is ever deleted.
bool quarantine_one(const char *root, const char *relative,
                    const char *origin) {
  const char *base = std::strrchr(relative, '/');
  base = base ? base + 1 : relative;
  char directory[paths::kPathBytes];
  const int length =
      base == relative
          ? std::snprintf(directory, sizeof(directory), "%s", root)
          : std::snprintf(directory, sizeof(directory), "%s/%.*s", root,
                          static_cast<int>(base - relative - 1), relative);
  if (length < 0 || static_cast<std::size_t>(length) >= sizeof(directory)) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine reason=path-too-long\n");
    return false;
  }
  StorageIO io;
  if (opensensor::logger::detail::crosslink_suspect(io, directory, base)) {
    oslog.printf("PARQUET RECOVERY crosslink-suspect file=%s action=none\n",
                 relative);
    return false;
  }
  char source[paths::kPathBytes];
  struct stat info{};
  const int source_length =
      std::snprintf(source, sizeof(source), "%s/%s", root, relative);
  if (source_length < 0 ||
      static_cast<std::size_t>(source_length) >= sizeof(source)) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine reason=path-too-long\n");
    return false;
  }
  if (io.inspect(source, &info) != 0)
    info.st_size = 0;
  char destination[paths::kPathBytes];
  const bool ok = opensensor::logger::detail::quarantine_partial(
      io, root, relative, boot_text, quarantine_counter++, destination,
      sizeof(destination));
  if (!ok) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine file=%s errno=%d\n",
                 relative, errno);
    return false;
  }
  oslog.printf("PARQUET QUARANTINE source=%s target=%s bytes=%llu origin=%s\n",
               relative, destination + std::strlen(root) + 1,
               static_cast<unsigned long long>(info.st_size), origin);
  return true;
}

void close_failed(OutputFile &target, const char *operation,
                  const char *reason) {
  ++errors;
  oslog.printf("PARQUET ERROR operation=%s file=%s reason=%s errno=%d "
               "rows_on_card=%lu\n",
               operation, target.stem, reason ? reason : "io-or-validation",
               errno, static_cast<unsigned long>(target.rows));
  if (target.file) {
    bool closed;
    {
      BusLock lock;
      closed = std::fclose(target.file) == 0;
    }
    if (!closed) {
      ++errors;
      oslog.printf("PARQUET ERROR operation=close file=%s errno=%d\n",
                   target.stem, errno);
    }
  }
  target.file = nullptr;
  if (!target.benchmark)
    open_rows = open_groups = 0;
  // The .partial is retained, never repaired. Move it out of the active tree
  // now, so the next file and LIST never see it beside live data.
  if (target.root && target.partial[0] != '\0' &&
      quarantine_one(target.root, target.partial + std::strlen(target.root) + 1,
                     "same-boot") &&
      target.root == kDirectory) {
    if (partials_quarantined.load() != UINT32_MAX)
      ++partials_quarantined;
  }
}

// The record of used file names (decision record 0007) is one blob, `slots`, in
// the `parquet` namespace next to `thing` and `codec`. Never erased.
const slot_names::Store slot_store{
    nullptr,
    [](void *, std::span<std::uint8_t, slot_names::kBlobBytes> blob,
       std::size_t &length) {
      nvs_handle_t settings;
      if (nvs_open("parquet", NVS_READONLY, &settings) != ESP_OK)
        return false;
      length = blob.size();
      const bool ok = nvs_get_blob(settings, slot_names::kKey, blob.data(),
                                   &length) == ESP_OK;
      nvs_close(settings);
      return ok;
    },
    [](void *, std::span<const std::uint8_t, slot_names::kBlobBytes> blob) {
      nvs_handle_t settings;
      if (nvs_open("parquet", NVS_READWRITE, &settings) != ESP_OK)
        return false;
      const bool ok = nvs_set_blob(settings, slot_names::kKey, blob.data(),
                                   blob.size()) == ESP_OK &&
                      nvs_commit(settings) == ESP_OK;
      nvs_close(settings);
      return ok;
    }};

// The copy count is one u32, `copies`, in the `osflash` namespace next to
// `formatted`. Never erased.
const list_since::CopyCountStore copy_count_store{
    nullptr,
    [](void *, std::uint32_t &count) {
      nvs_handle_t flags;
      const esp_err_t opened = nvs_open(
          opensensor::storage::kFlashFlagNamespace, NVS_READONLY, &flags);
      if (opened == ESP_ERR_NVS_NOT_FOUND)
        return list_since::Load::Missing;
      if (opened != ESP_OK)
        return list_since::Load::Failed;
      const esp_err_t read =
          nvs_get_u32(flags, opensensor::storage::kFlashCopiesKey, &count);
      nvs_close(flags);
      if (read == ESP_ERR_NVS_NOT_FOUND)
        return list_since::Load::Missing;
      return read == ESP_OK ? list_since::Load::Found
                            : list_since::Load::Failed;
    },
    [](void *, std::uint32_t count) {
      nvs_handle_t flags;
      if (nvs_open(opensensor::storage::kFlashFlagNamespace, NVS_READWRITE,
                   &flags) != ESP_OK)
        return false;
      const bool ok = nvs_set_u32(flags, opensensor::storage::kFlashCopiesKey,
                                  count) == ESP_OK &&
                      nvs_commit(flags) == ESP_OK;
      nvs_close(flags);
      return ok;
    }};

void log_copy_count_error() {
  if (copy_count_logged)
    return;
  copy_count_logged = true;
  ++errors;
  oslog.println("OS FLASH ERROR operation=copy-count list_since=full "
                "copy_back=held");
}

// The mount epoch of a volume serial. The stored copy count is read on every
// boot, with or without a flash root. A boot whose flash mount failed, or an
// image with the fallback off, still sees the copies an earlier boot made, so
// it never hands out an epoch a cursor from before those copies carries
// (#217). A missing key leaves the serial as the epoch.
std::uint32_t volume_epoch(std::uint32_t serial) {
  const std::uint32_t epoch = copy_count.epoch(copy_count_store, serial);
  if (serial && !epoch)
    log_copy_count_error();
  return epoch;
}

void log_name_record(const char *state, bool saved) {
  const auto &record = writer_state->names.record();
  if (!saved)
    ++errors;
  oslog.printf("PARQUET %s operation=name-record state=%s saved=%u runs=%u "
               "counts=%u floor=%lu\n",
               saved ? "NAMES" : "ERROR", state, saved ? 1U : 0U,
               unsigned(record.runs().size()), unsigned(record.counts().size()),
               static_cast<unsigned long>(record.floor()));
}

// The card, when a name for a file on `target_root` must be checked on it. A
// probe write goes to the card while the governor is still in Retry, where
// card_listable() is false, so the root of the file itself always counts.
const char *card_for_names(const char *target_root) {
  return target_root == kDirectory || card_listable() ? kDirectory : nullptr;
}

// Replaces a lost name record. Every slot up to the later of `now` and the
// newest file on the card and in flash then gets random numbers, and later
// slots get plain names. A root that cannot be read leaves the record
// damaged, so every name stays random until the next file tries again.
void restore_name_record(const char *target_root, slot_names::Slot now) {
  auto &names = writer_state->names;
  if (!names.damaged())
    return;
  auto top = now;
  ArchiveDirectoryIO io;
  for (const char *root :
       {card_for_names(target_root), flash_ready ? flash_root : nullptr}) {
    if (!root)
      continue;
    slot_names::NewestSlot<ArchiveDirectoryIO> search{io};
    const auto newest = search.find(root, thing_text);
    if (!newest) {
      ++errors;
      oslog.printf("PARQUET ERROR operation=name-record state=damaged "
                   "root=%s errno=%d\n",
                   root == kDirectory ? "card" : "flash", newest.error());
      return;
    }
    top = std::max(top, newest->value_or(0));
  }
  const bool saved = names.restore(slot_store, top);
  log_name_record("restored", saved);
}

// Whether `<partition>/data_HHMM[_NN]` is on the card or in flash with any
// extension. The record already holds the names of a card that is out. An error
// of the root the file does not go to is printed and leaves the name unproven.
slot_names::NameState slot_name_state(const char *target_root,
                                      const char *partition,
                                      slot_names::Slot slot,
                                      std::uint8_t piece) {
  char stem[slot_names::kSlotStemBytes]{};
  slot_names::format_stem(stem, slot, piece);
  char name[paths::kRelativeBytes];
  const int length =
      std::snprintf(name, sizeof(name), "%s/%s", partition, stem);
  if (length < 0 || static_cast<std::size_t>(length) >= sizeof(name))
    return slot_names::NameState::Unknown;
  ArchiveDirectoryIO io;
  struct stat info{};
  using enum slot_names::NameState;
  auto target = Free, other = Free;
  for (const char *root :
       {card_for_names(target_root), flash_ready ? flash_root : nullptr}) {
    if (!root)
      continue;
    const auto state =
        slot_names::name_state(io, root, name, info, writer_state->name_path);
    if (root == target_root && state != Free)
      return state; // before another call changes errno
    (root == target_root ? target : other) = state;
    if (state == Unknown && root != target_root) {
      ++errors;
      oslog.printf("PARQUET ERROR operation=name-check root=%s errno=%d\n",
                   root == kDirectory ? "card" : "flash", errno);
    }
  }
  return slot_names::both_roots(target, other);
}

// Writes `<partition>/data_HHMM[_NN]` to target.stem. A slot with no number
// left gets kFullSuffix, a name no reader takes. False when it does not fit.
bool set_stem(OutputFile &target, const char *partition) {
  char stem[slot_names::kSlotStemBytes];
  slot_names::format_stem(stem, target.slot,
                          target.name ? target.name->number : 1);
  const int length = std::snprintf(
      target.stem, sizeof(target.stem), "%s/%s%s", partition, stem,
      target.name ? "" : opensensor::logger::detail::kFullSuffix);
  return length > 0 && static_cast<std::size_t>(length) < sizeof(target.stem);
}

// Saves the record with the name of the finished file in it, before its
// rename. After a failed save the file takes a random number and a new stem.
[[nodiscard]] std::expected<void, slot_names::NameError>
finish_name(OutputFile &target) {
  using enum slot_names::NameError;
  if (!target.name)
    return std::unexpected(UsedUp);
  const char *base = std::strrchr(target.stem, '/');
  char partition[160];
  const int length =
      std::snprintf(partition, sizeof(partition), "%.*s",
                    static_cast<int>(base - target.stem), target.stem);
  if (length < 0 || static_cast<std::size_t>(length) >= sizeof(partition))
    return std::unexpected(Storage);
  bool save_failed = false;
  const auto name = writer_state->names.finish(
      slot_store, target.slot, *target.name, esp_random(),
      [&](std::uint8_t number) {
        return slot_name_state(target.root, partition, target.slot, number);
      },
      save_failed);
  if (save_failed)
    log_name_record("save-failed", false);
  if (!name)
    return std::unexpected(name.error());
  target.name = *name;
  if (!set_stem(target, partition))
    return std::unexpected(Storage);
  return {};
}

// Creates the .partial of a new file from the first buffered row and starts
// the writer. Telemetry goes to `<partition>/data_HHMM[_NN].partial`, a
// codec-test copy to `boot=<boot>/<codec>_<boot>_<first>-<n>.partial`.
bool create_file(OutputFile &target, Codec codec, bool benchmark) {
  static std::uint32_t attempt = 0;
  const Sample &first_row = writer_state->rows[0];
  char partition[160];
  int partition_length;
  target.root = benchmark   ? kBenchDirectory
                : next_root ? next_root
                            : kDirectory;
  target.partial[0] = '\0';
  target.window = window_index(first_row);
  target.name.reset();
  if (benchmark) {
    partition_length =
        std::snprintf(partition, sizeof(partition), "boot=%s", boot_text);
  } else {
    target.slot =
        slot_names::slot_of(first_row.data[event_time_utc_us] / 1000000);
    const std::time_t window =
        std::time_t{target.slot} * cadence::kRotationSeconds;
    std::tm utc{};
    if (!::gmtime_r(&window, &utc)) {
      ++errors;
      return false;
    }
    partition_length = std::snprintf(
        partition, sizeof(partition), "thing=%s/year=%04d/month=%02d/day=%02d",
        thing_text, utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
    since_state.dated(static_cast<unsigned>(utc.tm_year + 1900),
                      static_cast<unsigned>(utc.tm_mon + 1),
                      static_cast<unsigned>(utc.tm_mday));
  }
  char directory[192];
  const int directory_length = std::snprintf(directory, sizeof(directory),
                                             "%s/%s", target.root, partition);
  if (partition_length < 0 ||
      static_cast<std::size_t>(partition_length) >= sizeof(partition) ||
      directory_length < 0 ||
      static_cast<std::size_t>(directory_length) >= sizeof(directory)) {
    ++errors;
    oslog.println("PARQUET ERROR operation=create reason=path-too-long");
    return false;
  }
  if (!make_directories(directory)) {
    ++errors;
    oslog.println("PARQUET ERROR operation=mkdir");
    return false;
  }
  target.benchmark = benchmark;
  target.codec = codec;
  target.location = first_row.location;
  target.deployment = first_row.deployment;
  target.epoch = static_cast<std::int32_t>(first_row.data[clock_epoch]);
  target.first = target.last = first_row.data[sequence];
  target.rows = 0;
  target.writer_us = target.codec_us = target.sync_us = 0;
  target.attempt = attempt++;
  target.opened_us = esp_timer_get_time();
  bool named;
  if (benchmark) {
    const int length = std::snprintf(
        target.stem, sizeof(target.stem), "%s/%s_%s_%lld-%lu", partition,
        codec == Codec::Lz4Raw ? "lz4_raw" : "uncompressed", boot_text,
        static_cast<long long>(target.first),
        static_cast<unsigned long>(target.attempt));
    named =
        length > 0 && static_cast<std::size_t>(length) < sizeof(target.stem);
  } else {
    restore_name_record(target.root, target.slot);
    const auto name = writer_state->names.choose(
        target.slot, esp_random(), [&](std::uint8_t number) {
          return slot_name_state(target.root, partition, target.slot, number);
        });
    if (name) {
      target.name = *name;
      if (name->random)
        oslog.printf("PARQUET NAMES random=%u slot=%lu\n",
                     unsigned(name->number),
                     static_cast<unsigned long>(target.slot));
    } else if (name.error() == slot_names::NameError::Storage) {
      ++errors;
      oslog.printf("PARQUET ERROR operation=name reason=%s errno=%d\n",
                   slot_names::name_error(name.error()), errno);
      return false;
    }
    // Without a number the rows still go to a file, which stays .partial.
    named = set_stem(target, partition);
  }
  const int partial_length =
      std::snprintf(target.partial, sizeof(target.partial), "%s/%s.partial",
                    target.root, target.stem);
  if (!named || partial_length < 0 ||
      static_cast<std::size_t>(partial_length) >= sizeof(target.partial)) {
    ++errors;
    oslog.println("PARQUET ERROR operation=create reason=path-too-long");
    return false;
  }
  {
    BusLock lock;
    const int fd = ::open(target.partial, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
      target.file = ::fdopen(fd, "wb");
      if (!target.file)
        ::close(fd);
    }
  }
  if (!target.file) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=create errno=%d file=%s\n", errno,
                 target.stem);
    return false;
  }
  std::setvbuf(target.file, target.staging, _IOFBF, kStagingBytes);
  // The writer copies this configuration; the LZ4 buffers/state it points to
  // live in writer_state for the whole session.
  const auto compression = writer_state->lz4.configuration();
  // INT32 and INT64 value encoding from CONFIG_OS_LOGGER_DELTA_INTEGERS
  // (#135), PLAIN unless the board turns it on. The LZ4 page scratch already
  // holds the DELTA worst case (lz4_codec.h).
  const auto result = target.writer.begin(
      sink, target.file, target.workspace, writer_state->columns, field_count,
      codec == Codec::Lz4Raw ? &compression : nullptr, encoding::kIntegers);
  if (!result.ok) {
    close_failed(target, "begin", result.error);
    return false;
  }
  // Only a telemetry file can get an Item. A codec-test copy never
  // touches the accumulator, which may be feeding the open telemetry file.
  if (stac_state && !benchmark) {
    stac_state->accumulator.reset();
    stac_state->feeding = true;
  }
  return true;
}

bool sync_file(OutputFile &target) {
  const auto started = esp_timer_get_time();
  bool ok;
  {
    BusLock lock;
    ok = std::fflush(target.file) == 0 && ::fsync(::fileno(target.file)) == 0;
  }
  target.sync_us += esp_timer_get_time() - started;
  sync_us = static_cast<std::uint32_t>(esp_timer_get_time() - started);
  if (ok)
    stamp_heartbeat(); // a completed fsync is progress
  return ok;
}

// Appends the RAM batch as one row group and makes it durable.
bool append_group(OutputFile &target, std::size_t count) {
  writer_state->lz4.codec_us = 0;
  const auto started = esp_timer_get_time();
  const auto result = target.writer.row_group(count, sequence);
  const auto elapsed = esp_timer_get_time() - started;
  target.writer_us += elapsed;
  target.codec_us += writer_state->lz4.codec_us;
  if (!result.ok) {
    close_failed(target, "row-group", result.error);
    return false;
  }
  // Encoding after the last sink write is progress too.
  stamp_heartbeat();
  if (!sync_file(target)) {
    close_failed(target, "row-group-sync", nullptr);
    return false;
  }
  target.last = writer_state->rows[count - 1].data[sequence];
  target.rows += count;
  if (!target.benchmark) {
    open_rows = target.rows;
    open_groups = target.writer.row_groups();
    // The Item describes the rows on the card, so it reads them only once
    // their row group is durable.
    if (stac_state && stac_state->feeding)
      for (std::size_t i = 0; i < count; ++i)
        stac_state->accumulator.add_row(writer_state->rows[i].data,
                                        writer_state->rows[i].valid);
  }
  oslog.printf("PARQUET GROUP file=%s ordinal=%u rows=%u first=%lld last=%lld "
               "bytes=%llu writer_us=%lld codec=%s codec_us=%llu\n",
               target.stem, unsigned(target.writer.row_groups() - 1),
               unsigned(count), static_cast<long long>(target.first),
               static_cast<long long>(target.last),
               static_cast<unsigned long long>(target.writer.bytes_written()),
               static_cast<long long>(elapsed), codec_name(target.codec),
               static_cast<unsigned long long>(writer_state->lz4.codec_us));
  return true;
}

// One open sidecar `.json.partial` for the STAC sink.
struct SidecarFile {
  int fd = -1;
  int error = 0; // errno of the failed write, 0 when none failed
};

// json::Sink write for SidecarFile. Each staging chunk goes to the card with
// the bus lock held. A short write continues where it stopped.
bool write_sidecar_bytes(void *context, std::span<const char> bytes) {
  auto &out = *static_cast<SidecarFile *>(context);
  while (!bytes.empty()) {
    ssize_t written;
    {
      BusLock lock;
      written = ::write(out.fd, bytes.data(), bytes.size());
    }
    if (written <= 0) {
      out.error = written < 0 ? errno : EIO;
      return false;
    }
    bytes = bytes.subspan(static_cast<std::size_t>(written));
    stamp_heartbeat(); // bytes on the card are progress
  }
  return true;
}

// Writes the STAC File Item of a finalized telemetry file as `<file>.json`
// beside `ready`, its `.parquet` path (stac-opensensor PROFILE "Writers").
// It goes to `<file>.json.partial` first, is synced and closed, then renamed.
// The Parquet file is finalized and listed before this runs, and nothing
// here reads, moves or deletes it. Any failure removes the partial this call
// created and prints one PARQUET STAC line. Logging goes on either way.
// `sha256` is the file digest, or null with `sha_error` when hashing failed.
// True when the sidecar is on the card under its final name.
bool write_sidecar(const OutputFile &target, const char *ready,
                   std::uint32_t size,
                   const opensensor::hash::Sha256Digest *sha256,
                   const char *sha_error) {
  const auto started = esp_timer_get_time();
  const std::string_view ready_path{ready};
  constexpr std::string_view kParquet = ".parquet";
  const std::string_view root{target.root};
  char path[paths::kPathBytes],
      partial[paths::kPathBytes + sizeof(".partial") - 1];
  // <root>/<stem>, the name both files share.
  int path_length = -1, partial_length = -1;
  if (ready_path.ends_with(kParquet) &&
      ready_path.size() > root.size() + 1 + kParquet.size()) {
    path_length = std::snprintf(
        path, sizeof(path), "%.*s.json",
        static_cast<int>(ready_path.size() - kParquet.size()), ready);
    partial_length =
        std::snprintf(partial, sizeof(partial), "%s.partial", path);
  }
  if (path_length < 0 ||
      static_cast<std::size_t>(path_length) >= sizeof(path) ||
      partial_length < 0 ||
      static_cast<std::size_t>(partial_length) >= sizeof(partial)) {
    oslog.printf("PARQUET STAC result=failed file=%s reason=path-too-long "
                 "errno=0\n",
                 target.stem);
    return false;
  }
  const char *shown = path + root.size() + 1; // below the output root
  const auto skipped = [shown](const char *reason) {
    oslog.printf("PARQUET STAC result=skipped file=%s reason=%s\n", shown,
                 reason);
  };
  const auto failed = [shown](const char *reason, int error) {
    oslog.printf("PARQUET STAC result=failed file=%s reason=%s errno=%d\n",
                 shown, reason, error);
  };
  if (!sha256) {
    failed(sha_error ? sha_error : "sha256", 0);
    return false;
  }
  const char *name = std::strrchr(ready, '/');
  name = name ? name + 1 : ready;
  const stac::ItemFile file{
      .name = name,
      .size = size,
      .sha256 = *sha256,
      .thing = thing_text,
      .mobility = target.location.mobility == ::config::Mobility::Moving
                      ? stac::Mobility::Moving
                      : stac::Mobility::Fixed,
      .sample_interval_ms = config.sample_interval_ms,
      // The values finalize_file() wrote to the footer.
      .boot = boot_text,
      .file_counter = target.attempt,
  };
  const stac::GeometryBuffers buffers{
      .points = stac_state->points,
      .rings = stac_state->rings,
      .polygons = stac_state->polygons,
  };
  const auto item =
      stac::ItemBuilder::prepare(stac_state->accumulator, file, buffers);
  if (!item) {
    if (stac::no_item(item.error()))
      skipped(stac::item_error_name(item.error()));
    else
      failed(stac::item_error_name(item.error()), 0);
    return false;
  }
  stamp_heartbeat(); // the outline is traced
  SidecarFile out;
  {
    BusLock lock;
    out.fd = ::open(partial, O_WRONLY | O_CREAT | O_EXCL, 0600);
  }
  if (out.fd < 0) {
    // Not created here, so not removed here either.
    ++errors;
    failed("open", errno);
    return false;
  }
  // The telemetry file is closed, so its stdio buffer is free. It is internal
  // RAM, which the SD host reads by DMA without a bounce buffer.
  const auto written = stac::ItemBuilder::write(
      *item, stac_state->accumulator, file, {target.staging, kStagingBytes},
      {.write = write_sidecar_bytes, .context = &out}, stac::kMaxItemBytes);
  const char *reason = nullptr;
  int error = 0;
  bool io = false;
  if (!written) {
    reason = stac::item_error_name(written.error());
    error = out.error;
    io = written.error() == stac::ItemError::JsonSink;
  }
  {
    BusLock lock;
    if (!reason && ::fsync(out.fd) != 0) {
      reason = "sync";
      error = errno;
      io = true;
    }
    if (::close(out.fd) != 0 && !reason) {
      reason = "close";
      error = errno;
      io = true;
    }
    if (!reason) {
      // Never replace a sidecar that is already there.
      if (::access(path, F_OK) == 0) {
        reason = "exists";
        error = EEXIST;
      } else if (::rename(partial, path) != 0) {
        reason = "rename";
        error = errno;
        io = true;
      }
    }
  }
  if (reason) {
    // One already there is still a File Item to upload.
    const bool present = error == EEXIST && std::strcmp(reason, "exists") == 0;
    int removed;
    {
      BusLock lock;
      removed = ::unlink(partial);
    }
    if (io)
      ++errors;
    failed(reason, error);
    if (removed != 0) {
      ++errors;
      oslog.printf("PARQUET STAC result=failed file=%s.partial "
                   "reason=unlink errno=%d\n",
                   shown, errno);
    }
    return present;
  }
  stamp_heartbeat(); // the sidecar is durable under its final name
  oslog.printf("PARQUET STAC result=written file=%s bytes=%u rows=%u "
               "polygons=%u write_us=%lld\n",
               shown, unsigned(*written),
               unsigned(stac_state->accumulator.rows()),
               unsigned(item->geometry.polygons.size()),
               static_cast<long long>(esp_timer_get_time() - started));
  return true;
}

// Writes the footer, syncs, closes, checks the structure, saves the name in
// the record and renames to `<stem>.parquet`. A slot with no number left keeps
// its file as a .partial in quarantine, which no reader sees (decision record
// 0007). Its rows are on the card and the card is fine, so that is no write
// failure and returns true.
bool finalize_file(OutputFile &target) {
  // Mobility and the deployment id come from the file's snapshot, which
  // splits the file whenever either changes, so every row of the file shares
  // them. An unset deployment id falls back to config.deployment_id.
  const auto json = footer::build(
      writer_state->footer_json, config,
      {.device = device_text,
       .thing = thing_text,
       .boot = boot_text,
       .mobility = ::config::mobility_name(target.location.mobility),
       .deployment = target.deployment.text.data()},
      {.counter = target.attempt,
       .row_groups = target.writer.row_groups(),
       .compression = codec_name(target.codec),
       .benchmark = target.benchmark});
  if (!json) {
    close_failed(target, "footer", footer::error_name(json.error()));
    return false;
  }
  // A table with a GEOMETRY column also carries the GeoParquet `geo` key,
  // its bbox taken from the points the writer encoded.
  const bool geometry = geometry_field < field_count;
  if (geometry) {
    const auto geo = footer::build_geo(
        writer_state->geo_json, target.writer.point_bounds(geometry_field));
    if (!geo) {
      close_failed(target, "geo-footer", footer::error_name(geo.error()));
      return false;
    }
  }
  const auto metadata = footer::metadata(writer_state->footer_json,
                                         writer_state->geo_json, geometry);
  const auto started = esp_timer_get_time();
  const auto result =
      target.writer.finish(metadata.entries.data(), metadata.count,
                           config.firmware, config.created_by);
  target.writer_us += esp_timer_get_time() - started;
  if (!result.ok) {
    close_failed(target, "finish", result.error);
    return false;
  }
  bool ok = sync_file(target);
  {
    BusLock lock;
    ok = std::fclose(target.file) == 0 && ok;
  }
  target.file = nullptr;
  if (!target.benchmark)
    open_rows = open_groups = 0;
  std::uint32_t size = 0, crc = 0;
  // A telemetry file gets a STAC sidecar, which repeats the file
  // SHA-256. The digest comes from the same read as the CRC-32.
  const bool sidecar = stac_state && !target.benchmark;
  opensensor::hash::Sha256Stream *sha = nullptr;
  const char *sha_error = nullptr;
  if (ok && sidecar) {
    if (const auto begun = stac_state->sha.begin(); begun)
      sha = &stac_state->sha;
    else
      sha_error = opensensor::hash::sha256_error_name(begun.error());
  }
  if (ok)
    ok = finalized_file(target.partial, size, crc, sha) &&
         size == result.bytes_written;
  char ready[paths::kPathBytes]{};
  if (ok && !target.benchmark)
    if (const auto named = finish_name(target); !named) {
      if (sha)
        sha->abort();
      close_failed(target, "name", slot_names::name_error(named.error()));
      return named.error() == slot_names::NameError::UsedUp;
    }
  if (ok) {
    const int length = std::snprintf(ready, sizeof(ready), "%s/%s.parquet",
                                     target.root, target.stem);
    ok = length > 0 && static_cast<std::size_t>(length) < sizeof(ready);
  }
  if (ok) {
    BusLock lock;
    ok = ::access(ready, F_OK) != 0 && ::rename(target.partial, ready) == 0;
    // STATUS reports the card. A flash file leaves its numbers alone.
    if (!on_flash(target))
      used_kib =
          (hooks.storage_used_bytes ? hooks.storage_used_bytes(hooks.context)
                                    : 0) /
          1024;
  }
  write_us =
      static_cast<std::uint32_t>(esp_timer_get_time() - target.opened_us);
  if (!ok) {
    if (sha)
      sha->abort();
    close_failed(target, "finalize", "io-or-validation");
    return false;
  }
  ++finalized;
  unlisted_files = true;
  if (!target.benchmark)
    remember_crc(ready, size, crc);
  oslog.printf(
      "PARQUET READY name=%s.parquet rows=%u row_groups=%u "
      "first=%lld last=%lld bytes=%lu crc32=%08lx write_us=%lu sync_us=%llu "
      "heap_free=%lu psram_free=%lu stack_free=%u codec=%s codec_us=%llu "
      "writer_us=%llu codec_workspace_bytes=%u heap_min=%lu "
      "dma_free=%lu dma_largest=%lu dma_min=%lu\n",
      target.stem, unsigned(target.rows), unsigned(target.writer.row_groups()),
      static_cast<long long>(target.first), static_cast<long long>(target.last),
      static_cast<unsigned long>(size), static_cast<unsigned long>(crc),
      static_cast<unsigned long>(write_us.load()),
      static_cast<unsigned long long>(target.sync_us),
      static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
      static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
      unsigned(uxTaskGetStackHighWaterMark(nullptr)), codec_name(target.codec),
      static_cast<unsigned long long>(target.codec_us),
      static_cast<unsigned long long>(target.writer_us),
      unsigned(sizeof(Lz4Workspace)),
      static_cast<unsigned long>(
          heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
      static_cast<unsigned long>(
          heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(
          MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
      static_cast<unsigned long>(heap_caps_get_minimum_free_size(
          MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
  bool item_written = false;
  if (sidecar) {
    std::optional<opensensor::hash::Sha256Digest> digest;
    if (sha) {
      if (const auto finished = sha->finish(); finished)
        digest = *finished;
      else
        sha_error = opensensor::hash::sha256_error_name(finished.error());
    }
    item_written = write_sidecar(target, ready, size,
                                 digest ? &*digest : nullptr, sha_error);
  }
  // The uploader looks at the file's day again (#144). Its sidecar, if any,
  // is already durable, and a failed one is not counted.
  if (!target.benchmark)
    upload_port::finalized(ready + std::strlen(target.root) + 1, item_written);
  return true;
}

// Appends the RAM batch (if any) to the telemetry file, opening it when
// needed, and finalizes the file when `finalize` is set or the file is full.
// On success `count` is zero. Failure leaves the .partial and returns false.
bool commit(std::size_t &count, bool finalize) {
  OutputFile &target = writer_state->telemetry;
  if (count) {
    if (!target.open() && !create_file(target, selected_codec, false))
      return false;
    if (!append_group(target, count))
      return false;
    count = 0;
    buffered = 0;
  }
  if (target.open() &&
      finalize_after_group(finalize, target.writer.row_groups(), kMaxRowGroups))
    return finalize_file(target);
  return true;
}

// A one-row-group diagnostic copy of the RAM batch outside thing trees;
// the rows stay buffered for normal telemetry rotation.
bool write_benchmark(std::size_t count, Codec codec) {
  if (!writer_state->benchmark)
    return false;
  OutputFile &target = *writer_state->benchmark;
  if (!count || target.open())
    return false;
  return create_file(target, codec, true) && append_group(target, count) &&
         finalize_file(target);
}

// A Parquet file this firmware lists and serves. A file with any other name
// stays where it is and is only counted.
bool archive_name(const char *name) {
  return opensensor::sync::archive_parquet_name(name);
}

// One finalized-file entry from a listing. False stops the walk.
using FileEmitter = ossync::FileEmitter;

bool emit_file_serial(void *, const char *name, std::uint32_t bytes) {
  oslog.printf("PARQUET FILE name=%s bytes=%lu\n", name,
               static_cast<unsigned long>(bytes));
  return true;
}

// The UTC day before today, 0 without UTC.
std::uint32_t utc_yesterday() {
  std::int32_t generation;
  std::int64_t now, mono_anchor, utc_anchor;
  portENTER_CRITICAL(&clock_mutex);
  now = esp_timer_get_time();
  generation = clock_generation;
  mono_anchor = anchor_mono_us;
  utc_anchor = anchor_utc_ns;
  portEXIT_CRITICAL(&clock_mutex);
  if (!generation)
    return 0;
  return list_since::day_before(
      opensensor::utc::estimate_ns(now, mono_anchor, utc_anchor) / 1000000);
}

// Emits each finalized file and counts the .partial files and the Parquet
// files with a name that is not listed. Sets bad_entry for a file the wire
// cannot describe. Shared by the plain LIST walk and the LIST_SINCE walk. With
// sidecars set, the STAC sidecar of a dated Parquet file follows it at once,
// see emit_sidecar.
struct ListVisitor {
  FileEmitter emit = nullptr;
  void *context = nullptr;
  unsigned *partials = nullptr;
  std::uint32_t *ignored = nullptr;
  // The radio walks list sidecars. The serial list and the startup scan
  // stay Parquet only.
  bool sidecars = false;
  // The walk is on the flash root.
  bool flash_phase = false;
  // Set for a file the wire cannot describe.
  bool bad_entry = false;

  // Emits "<stem>.json" right after its dated Parquet `exported`, when OPEN
  // would serve it: the card first, then flash, the pairing rule of
  // list_merge::sidecar_pairs and the sidecar size bounds (#143). A sidecar
  // that is absent or would be refused is left out. A root that cannot be
  // inspected fails the walk, so a listing never quietly drops one.
  bool emit_sidecar(const char *exported) {
    char json[paths::kRelativeBytes];
    if (!opensensor::sync::parquet_sidecar_name(exported, json))
      return true;
    ArchiveDirectoryIO probe;
    const auto bytes = list_merge::sidecar(
        probe, card_listable() ? kDirectory : nullptr,
        flash_ready ? flash_root : nullptr, json, flash_phase);
    if (bytes)
      return emit(context, json, *bytes);
    if (bytes.error() == list_merge::SidecarMiss::Unreadable) {
      bad_entry = true;
      return false;
    }
    return true;
  }

  bool operator()(const char *name, const struct stat &info) {
    if (S_ISREG(info.st_mode) && archive_name(name)) {
      if (info.st_size < 0 ||
          static_cast<std::uint64_t>(info.st_size) > UINT32_MAX) {
        errno = EOVERFLOW;
        bad_entry = true;
        return false;
      }
      return emit(context, name, static_cast<std::uint32_t>(info.st_size)) &&
             (!sidecars || emit_sidecar(name));
    }
    if (opensensor::logger::detail::has_suffix(name, ".parquet")) {
      if (ignored)
        ++*ignored;
      return true;
    }
    if (std::strstr(name, ".partial") && *partials != UINT32_MAX)
      ++*partials;
    return true;
  }
};

// Lists the flash root after the card. A name the card root holds is left
// out, the card walk listed it. That includes a conflict, where the card holds
// other bytes under the same name: OPEN serves the card copy first, so
// listing the flash copy would name a file the peer cannot fetch. Copy back
// then moves the flash copy to "flash-conflict/<name>" (#212), and this walk
// lists it under that name.
struct FlashListVisitor {
  ListVisitor &list;
  const char *card_root = nullptr; // null while the card is not listable

  bool operator()(const char *name, const struct stat &info) {
    if (S_ISREG(info.st_mode) && archive_name(name)) {
      ArchiveDirectoryIO probe;
      if (!list_merge::emits(list_merge::flash_name(probe, card_root, name)))
        return true;
    }
    return list(name, info);
  }
};

// Walks the card tree, then the flash root, in bounded steps. Only a complete
// scan replaces the partial counter, which sums the partials of every root.
// Holds its directories open between steps until it ends or cancel() runs.
// step_since() runs the LIST_SINCE walk through the same IO, one walk at a
// time.
class ArchiveList {
public:
  // `since` holds the LIST_SINCE walk, about 1 KiB, so the full walk of
  // list_all() keeps it off the worker stack. Without it step_since fails.
  // `sidecars` lists the STAC sidecars (#143), for the radio walks only.
  explicit ArchiveList(
      list_since::IncrementalWalk<ArchiveDirectoryIO> *since = nullptr,
      bool sidecars = false)
      : since_(since), sidecars_(sidecars) {}

  ossync::ListStatus step(bool start, unsigned budget, FileEmitter emit,
                          void *context, unsigned &partials) {
    if (start) {
      cancel();
      incremental_ = false;
      finalized_at_start_ = finalized.load();
      ignored_ = 0;
      card_ = card_listable();
      phase_ = card_ ? Phase::Card : Phase::Flash;
      if (!card_ && !flash_ready) {
        errno = ENODEV;
        return fail();
      }
      if (!walk_.begin(io_, card_ ? kDirectory : flash_root))
        return fail();
    }
    ListVisitor visit{.emit = emit,
                      .context = context,
                      .partials = &partials,
                      .ignored = &ignored_,
                      .sidecars = sidecars_,
                      .flash_phase = phase_ == Phase::Flash};
    using Walk = opensensor::logger::detail::DirectoryWalk<ArchiveDirectoryIO>;
    Walk::Status status;
    if (phase_ == Phase::Flash) {
      FlashListVisitor flash{.list = visit,
                             .card_root = card_ ? kDirectory : nullptr};
      status = walk_.step(budget, flash);
    } else {
      status = walk_.step(budget, visit);
    }
    if (status == Walk::Status::More)
      return ossync::ListStatus::More;
    if (status == Walk::Status::Failed || visit.bad_entry)
      return fail();
    if (status == Walk::Status::Stopped) {
      cancel();
      return ossync::ListStatus::Stopped;
    }
    if (phase_ != Phase::Flash && flash_ready) {
      phase_ = Phase::Flash;
      // The flash tree starts on the next step.
      if (!walk_.begin(io_, flash_root))
        return fail();
      return ossync::ListStatus::More;
    }
    cancel();
    partials_seen = partials;
    return ossync::ListStatus::Complete;
  }

  // LIST_SINCE. The plan picks the plain walk when the cursor does not
  // match this mount, or the incremental walk of this thing.
  ossync::ListStatus step_since(bool start, const ossync::ListCursor &cursor,
                                ossync::ListSinceResult &result,
                                unsigned budget, FileEmitter emit,
                                void *context, unsigned &partials) {
    if (start) {
      cancel();
      if (!since_) {
        errno = ENOTSUP;
        return fail();
      }
      auto in = since_state.inputs(cursor, mount_epoch.load(), utc_yesterday());
      // A flash file carries no card epoch, so it answers with the full
      // listing. A card that sits out Retry cannot be walked, so the full
      // walk reads flash only and hands out epoch 0, never the pulled card's
      // epoch. A copy back moves the epoch instead (copy_count), see
      // list_merge::since_needs_full.
      in.card_listable = card_listable();
      in.force_full = list_merge::since_needs_full(flash_holds_files);
      const auto plan = list_since::plan(in);
      result = plan.result;
      oslog.printf("LIST_SINCE plan full=%u floor=%lu next_day=%lu\n",
                   plan.full ? 1U : 0U, static_cast<unsigned long>(plan.floor),
                   static_cast<unsigned long>(result.next.day));
      if (plan.full)
        return step(true, budget, emit, context, partials);
      incremental_ = true;
      finalized_at_start_ = finalized.load();
      if (!since_->begin(io_, kDirectory, thing_text, plan))
        return fail();
    }
    if (!incremental_ || !since_)
      return step(false, budget, emit, context, partials);
    ListVisitor visit{.emit = emit,
                      .context = context,
                      .partials = &partials,
                      .sidecars = sidecars_};
    using Walk = list_since::IncrementalWalk<ArchiveDirectoryIO>;
    const auto status = since_->step(budget, visit);
    if (status == Walk::Status::More)
      return ossync::ListStatus::More;
    if (status == Walk::Status::Failed || visit.bad_entry)
      return fail();
    if (status == Walk::Status::Stopped) {
      cancel();
      return ossync::ListStatus::Stopped;
    }
    // Its partials count covers only the folders it read, so STATUS keeps the
    // count of the last full walk.
    cancel();
    return ossync::ListStatus::Complete;
  }

  void cancel() {
    walk_.cancel();
    if (since_)
      since_->cancel();
    phase_ = Phase::Card;
  }

  // True when no file finalized since the walk started. Steps let commits
  // run mid walk, and a file finalized then may sit behind the walk's cursor.
  bool saw_every_finalized() const {
    return finalized.load() == finalized_at_start_;
  }

  // Parquet files of the last full walk with a name that is not listed.
  std::uint32_t ignored() const { return ignored_; }

private:
  ossync::ListStatus fail() {
    const int failure = errno;
    cancel();
    ++errors;
    oslog.printf("PARQUET ERROR operation=list errno=%d\n", failure);
    return ossync::ListStatus::Failed;
  }

  opensensor::logger::detail::DirectoryWalk<ArchiveDirectoryIO> walk_;
  list_since::IncrementalWalk<ArchiveDirectoryIO> *since_;
  ArchiveDirectoryIO io_;
  std::uint32_t finalized_at_start_ = 0;
  std::uint32_t ignored_ = 0;
  enum class Phase : std::uint8_t { Card, Flash };
  Phase phase_ = Phase::Card;
  bool card_ = true; // the card was listable when the walk started
  bool incremental_ = false;
  bool sidecars_ = false;
};

// The radio LIST and LIST_SINCE walks. Only the storage worker touches them.
list_since::IncrementalWalk<ArchiveDirectoryIO> archive_since;
ArchiveList archive_list{&archive_since, true};

bool partial_name(const char *name) {
  const std::size_t length = std::strlen(name);
  return length > 8 && std::strcmp(name + length - 8, ".partial") == 0;
}

// Move interrupted files out of active thing trees without deleting or
// pretending to repair them. Each lands under output/quarantine/ in a
// directory that keeps its thing and partition provenance. The walk is
// iterative with a fixed depth, and a directory past it is logged. An entry
// that cannot be inspected or opened is logged and skipped, so the partials
// after it still move. Only a directory read error ends the walk.
void quarantine_directory(const char *root, unsigned &quarantined) {
  ArchiveDirectoryIO io;
  unsigned foreign = 0;
  auto move = [&](const char *name) {
    // A .partial this firmware cannot have written stays where it is.
    if (!opensensor::logger::detail::own_partial(name)) {
      ++foreign;
      return;
    }
    if (quarantine_one(root, name, "boot"))
      ++quarantined;
  };
  auto too_deep = [](const char *name) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-depth dir=%s "
                 "max_depth=%u\n",
                 name,
                 opensensor::logger::detail::DirectoryWalk<
                     ArchiveDirectoryIO>::kMaxDepth);
  };
  auto unreadable = [](const char *name, int error) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-entry name=%s errno=%d\n",
                 name, error);
  };
  if (!opensensor::logger::detail::find_partials(io, root, move, too_deep,
                                                 unreadable)) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-walk errno=%d\n", errno);
  }
  if (foreign)
    oslog.printf("PARQUET RECOVERY other-names=%u action=none\n", foreign);
}

// Recursive, so provenance subdirectories and the flat pre-#5 layout count.
void count_quarantine(unsigned &count, std::uint64_t &bytes) {
  char root[64];
  std::snprintf(root, sizeof(root), "%s/quarantine", kDirectory);
  ArchiveDirectoryIO io;
  auto visit = [&](const char *name, const struct stat &info) {
    if (!S_ISREG(info.st_mode) || !partial_name(name))
      return true;
    if (count != UINT32_MAX)
      ++count;
    const std::uint64_t file_bytes = static_cast<std::uint64_t>(info.st_size);
    bytes = UINT64_MAX - bytes < file_bytes ? UINT64_MAX : bytes + file_bytes;
    return true;
  };
  if (!opensensor::logger::detail::walk_directory(io, root, "", 0, visit) &&
      errno != ENOENT) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-count errno=%d\n", errno);
  }
}

unsigned quarantine_partials() {
  char directory[64];
  std::snprintf(directory, sizeof(directory), "%s/quarantine", kDirectory);
  if (!make_directories(directory)) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-mkdir errno=%d\n", errno);
    return 0;
  }
  unsigned quarantined = 0;
  quarantine_directory(kDirectory, quarantined);
  unsigned total = 0;
  std::uint64_t bytes = 0;
  count_quarantine(total, bytes);
  partials_quarantined = total;
  quarantine_bytes = bytes;
  return quarantined;
}

// The boot quarantine of the flash root, the same provenance move as on the
// card under <flash root>/quarantine. STATUS counts stay card only.
unsigned quarantine_flash_partials() {
  char directory[64];
  std::snprintf(directory, sizeof(directory), "%s/quarantine", flash_root);
  if (!make_directories(directory)) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=quarantine-mkdir root=flash "
                 "errno=%d\n",
                 errno);
    return 0;
  }
  unsigned quarantined = 0;
  quarantine_directory(flash_root, quarantined);
  return quarantined;
}

// Walks every configured archive tree in one call, for the serial listing
// and the startup scan. True only for a complete scan.
bool list_all(FileEmitter emit, void *context, unsigned &partials,
              std::uint32_t &ignored) {
  ArchiveList list;
  constexpr unsigned kBudget = 1024;
  auto status = list.step(true, kBudget, emit, context, partials);
  while (status == ossync::ListStatus::More)
    status = list.step(false, kBudget, emit, context, partials);
  ignored = list.ignored();
  return status == ossync::ListStatus::Complete;
}

void list_files(bool emit_serial = true) {
  std::uint32_t count = 0;
  const FileEmitter count_file = [](void *context, const char *,
                                    std::uint32_t) {
    auto &files = *static_cast<std::uint32_t *>(context);
    if (files != UINT32_MAX)
      ++files;
    return true;
  };
  unsigned partials = 0;
  std::uint32_t ignored = 0;
  if (!list_all(emit_serial ? emit_file_serial : count_file,
                emit_serial ? nullptr : &count, partials, ignored))
    return;
  if (!emit_serial) {
    // Startup must not wait for a USB reader to drain an archive-sized dump.
    // Enumeration/stats still run on this worker with the same bus ownership.
    oslog.printf(
        "PARQUET SCAN files=%lu retained_partials=%u "
        "quarantine_files=%lu quarantine_bytes=%llu ignored_names=%lu\n",
        static_cast<unsigned long>(count), partials,
        static_cast<unsigned long>(partials_quarantined.load()),
        static_cast<unsigned long long>(quarantine_bytes.load()),
        static_cast<unsigned long>(ignored));
    return;
  }
  oslog.printf("PARQUET PARTIAL retained=%u quarantine_files=%lu "
               "quarantine_bytes=%llu recovery=host-only\n",
               partials,
               static_cast<unsigned long>(partials_quarantined.load()),
               static_cast<unsigned long long>(quarantine_bytes.load()));
  oslog.println("PARQUET LIST END");
}

// OPEN and READ look on the card first, then on flash (decision record
// 0004, item 7). A card that is not listable, or holds no file of this name,
// leaves the flash file. Otherwise the card path, whose open fails as before.
// A name is a Parquet name of archive_name() or the STAC sidecar name of a
// dated one (#143).
bool resolve_path(const char *name, char *path, std::size_t size) {
  if (!archive_name(name) && !opensensor::sync::safe_sidecar_name(name))
    return false;
  const int written = std::snprintf(path, size, "%s/%.384s", kDirectory, name);
  if (written < 0 || static_cast<std::size_t>(written) >= size)
    return false;
  if (!flash_ready)
    return true;
  ArchiveDirectoryIO io;
  struct stat info{};
  if (card_listable() && (io.inspect(path, &info) == 0 || errno != ENOENT))
    return true;
  char flash[paths::kPathBytes];
  const int length =
      std::snprintf(flash, sizeof(flash), "%s/%.384s", flash_root, name);
  if (length < 0 || static_cast<std::size_t>(length) >= sizeof(flash) ||
      static_cast<std::size_t>(length) >= size || io.inspect(flash, &info) != 0)
    return true;
  std::memcpy(path, flash, static_cast<std::size_t>(length) + 1);
  return true;
}

// The name of `path` under the card or flash root, and which root holds it.
// Null for any other path.
const char *archive_relative(const char *path, bool &from_flash) {
  const std::array<const char *, 2> roots{kDirectory,
                                          flash_ready ? flash_root : nullptr};
  for (std::size_t at = 0; at < roots.size(); ++at) {
    if (!roots[at])
      continue;
    const std::size_t length = std::strlen(roots[at]);
    if (std::strncmp(path, roots[at], length) == 0 && path[length] == '/') {
      from_flash = at == 1;
      return path + length + 1;
    }
  }
  return nullptr;
}

// The OPEN check of a STAC sidecar (#143), the counterpart of check_file.
// Its Parquet must resolve to a regular file, on the same root or with only
// the sidecar still on flash (list_merge::sidecar_pairs). The size is within
// the sidecar bounds and the file is one JSON object, "{" first and "}"
// last. The CRC covers every byte. Sidecars skip the CRC cache, which keeps
// Parquet entries only.
bool check_sidecar(const char *path, FILE *file, ossync::FileCheck &check) {
  bool sidecar_on_flash = false;
  const char *relative = archive_relative(path, sidecar_on_flash);
  char parquet[paths::kRelativeBytes];
  char parquet_path[paths::kPathBytes];
  if (!relative || !opensensor::sync::sidecar_parquet_name(relative, parquet) ||
      !resolve_path(parquet, parquet_path, sizeof(parquet_path)))
    return false;
  bool parquet_on_flash = false;
  struct stat info{};
  if (!archive_relative(parquet_path, parquet_on_flash) ||
      ArchiveDirectoryIO::inspect(parquet_path, &info) != 0 ||
      !S_ISREG(info.st_mode) ||
      !list_merge::sidecar_pairs(sidecar_on_flash, parquet_on_flash))
    return false;
  std::uint8_t first = 0, last = 0;
  bool ok = false;
  {
    BusLock lock;
    check.io_error = true;
    if (std::fseek(file, 0, SEEK_END) == 0) {
      const long length = std::ftell(file);
      check.io_error = length < 0;
      if (length >= long{opensensor::sync::kMinSidecarBytes} &&
          length <= long{opensensor::sync::kMaxSidecarBytes}) {
        check.size = static_cast<std::uint32_t>(length);
        const bool read = std::fseek(file, 0, SEEK_SET) == 0 &&
                          std::fread(&first, 1, 1, file) == 1 &&
                          // seek-size-checked: length >= kMinSidecarBytes
                          std::fseek(file, -1, SEEK_END) == 0 &&
                          std::fread(&last, 1, 1, file) == 1;
        ok =
            read && opensensor::sync::sidecar_complete(check.size, first, last);
        check.io_error = !read || (ok && std::fseek(file, 0, SEEK_SET) != 0);
        ok = ok && !check.io_error;
      }
    }
  }
  check.cached = false;
  return ok && crc_file(file, check, nullptr);
}

// OPEN and the serial get check a sidecar name as a sidecar, anything else
// as a Parquet file.
bool check_archive_file(const char *path, FILE *file,
                        ossync::FileCheck &check) {
  return std::string_view{path}.ends_with(opensensor::sync::kSidecarSuffix)
             ? check_sidecar(path, file, check)
             : check_file(path, file, check, true);
}

void send_file(const char *name) {
  char path[paths::kPathBytes];
  if (!resolve_path(name, path, sizeof(path))) {
    oslog.println("PARQUET ERROR operation=get reason=invalid-name");
    return;
  }
  FILE *file;
  {
    BusLock lock;
    file = std::fopen(path, "rb");
  }
  if (!file) {
    oslog.println("PARQUET ERROR operation=get reason=open");
    return;
  }
  ossync::FileCheck check;
  bool rewound = check_archive_file(path, file, check);
  if (rewound) {
    BusLock lock;
    rewound = std::fseek(file, 0, SEEK_SET) == 0;
  }
  if (!rewound) {
    {
      BusLock lock;
      std::fclose(file);
    }
    oslog.println("PARQUET ERROR operation=get reason=invalid-file");
    return;
  }
  const std::uint32_t size = check.size, expected_crc = check.crc;
  oslog.printf("PARQUET DATA BEGIN name=%s bytes=%lu\n", name,
               static_cast<unsigned long>(size));
  std::array<std::uint8_t, serial_export::kBlockBytes> block;
  // DATA lines go to the physical console only, like `wifi-profile`, so
  // archive bytes never enter the log ring or LOG_TAIL (#258).
  std::array<char, serial_export::kLineBytes> line{};
  std::uint32_t offset = 0;
  bool preempted = false;
  while (offset < size) {
    // A critical battery close outranks a serial export. Stop between
    // blocks, the worker loop closes the open file next.
    if (emergency_close.preempt(uptime_ms())) {
      preempted = true;
      break;
    }
    std::size_t count;
    {
      BusLock lock;
      count = std::fread(block.data(), 1, block.size(), file);
    }
    if (!count)
      break;
    const std::size_t length =
        serial_export::data_line(offset, std::span(block).first(count), line);
    // The line holds a full block at any u32 offset, so this never stops.
    if (!length)
      break;
    opensensor::console::write(
        reinterpret_cast<const std::uint8_t *>(line.data()), length);
    offset += count;
    // A 1 MiB file is about 3 minutes of hex at 115200 baud, longer than the
    // stall timeout. Each sent block is progress, not a stall.
    stamp_heartbeat();
    vTaskDelay(pdMS_TO_TICKS(1) > 0 ? pdMS_TO_TICKS(1) : 1);
  }
  {
    BusLock lock;
    std::fclose(file);
  }
  if (preempted) {
    oslog.printf("PARQUET ERROR operation=get reason=power-critical "
                 "offset=%lu\n",
                 static_cast<unsigned long>(offset));
    return;
  }
  oslog.printf("PARQUET DATA END name=%s bytes=%lu crc32=%08lx\n", name,
               static_cast<unsigned long>(offset),
               static_cast<unsigned long>(expected_crc));
}

const char *clock_source_name(std::int32_t source) {
  return opensensor::utc::source_name(source);
}

// Shared by `parquet time`, the BLE/LAN SET_TIME op, the network anchor and
// the boot-time RTC seed. False for a bad epoch (before the source floor of
// utc_clock.h or after 2100, which also rejects an RTC that was never
// written). A move of more than a day against the current anchor is taken
// but logged and kept out of the RTC (#173). Initial UTC, RTC upgrades and
// corrections larger than two seconds start a new epoch; small refreshes keep
// the current file. Captured rows keep their timestamps and exact anchors.
// `skew_ns` receives new minus old estimate of the same monotonic instant, i.e.
// how far the previous clock (RTC or earlier host) had drifted from this host.
bool set_clock(std::int64_t seconds, std::int64_t mono, std::int32_t source,
               std::int64_t *skew_ns = nullptr,
               std::int32_t *previous = nullptr,
               std::uint32_t subsecond_us = 0) {
  if (!opensensor::utc::accepted_anchor(seconds, subsecond_us))
    return false;
  const std::int64_t utc_ns = opensensor::utc::anchor_ns(seconds, subsecond_us);
  portENTER_CRITICAL(&clock_mutex);
  const auto previous_source = clock_generation ? clock_source : kClockNone;
  const auto skew = clock_generation
                        ? utc_ns - opensensor::utc::estimate_ns(
                                       mono, anchor_mono_us, anchor_utc_ns)
                        : 0;
  if (previous)
    *previous = previous_source;
  if (skew_ns)
    *skew_ns = skew;
  anchor_mono_us = mono;
  anchor_utc_ns = utc_ns;
  clock_source = source;
  if (opensensor::utc::starts_new_epoch(previous_source, source, skew))
    ++clock_generation;
  first_anchor = hold::pin_first(first_anchor, {.generation = clock_generation,
                                                .source = source,
                                                .mono_us = mono,
                                                .utc_ns = utc_ns});
  // The RTC permission changes with the anchor, under the same lock, so
  // service_rtc_write() never copies a jumped anchor through an older grant.
  const bool jump = opensensor::utc::clock_jump(previous_source, skew);
  if (jump) {
    rtc_write_pending = false;
  } else if (opensensor::utc::saves_to_rtc(previous_source, source, skew)) {
    rtc_write_requested_us = mono;
    rtc_write_pending = true;
  }
  portEXIT_CRITICAL(&clock_mutex);
  if (jump) {
    oslog.printf("PARQUET CLOCK jump=true previous=%s source=%s skew_s=%lld "
                 "rtc=kept\n",
                 clock_source_name(previous_source), clock_source_name(source),
                 static_cast<long long>(skew / 1000000000));
  }
  return true;
}

// Reports a host sync on serial: the anchor line the host tools parse, then
// the drift of whatever clock was in use before (RTC-restored or an earlier
// host value), which is the only clock-accuracy evidence this device has.
void report_host_clock(const char *transport, std::int64_t seconds,
                       std::int64_t mono, std::int32_t previous,
                       std::int64_t skew_ns) {
  oslog.printf("PARQUET TIME epoch_s=%lld source=host monotonic_us=%lld\n",
               static_cast<long long>(seconds), static_cast<long long>(mono));
  if (previous != kClockNone)
    oslog.printf("PARQUET CLOCK transport=%s previous=%s skew_ms=%lld\n",
                 transport, clock_source_name(previous),
                 static_cast<long long>(skew_ns / 1000000));
}

// The board RTC hook rejects invalid or unset data. RTC values are UTC,
// because this runtime only writes anchors previously supplied by the host.
void seed_clock_from_rtc() {
  std::int64_t seconds = 0;
  const bool read_ok = hooks.rtc_read && hooks.rtc_read(seconds, hooks.context);
  const auto mono = esp_timer_get_time();
  if (!read_ok || !set_clock(seconds, mono, kClockRtc)) {
    rtc_state = 2;
    oslog.println("PARQUET RTC state=unusable-or-absent");
    return;
  }
  rtc_state = 1;
  oslog.printf("PARQUET TIME epoch_s=%lld source=rtc monotonic_us=%lld\n",
               static_cast<long long>(seconds), static_cast<long long>(mono));
}

// Main-task half of a host sync: copies the anchor into the RTC. The chip
// stores whole seconds, so the write waits for the anchor's next second
// boundary (the 20 ms loop makes a 60 ms window reliable) and gives up
// waiting after 5 s so a slow loop cannot postpone it forever. The grant is
// read and consumed under clock_mutex with the anchor it covers, so a clock
// jump that lands meanwhile cancels it before any copy.
void service_rtc_write(std::int64_t now) {
  if (!rtc_write_pending.load())
    return;
  bool due = false, overdue = false;
  std::int64_t utc_ns = 0, fraction_ns = 0;
  portENTER_CRITICAL(&clock_mutex);
  if (rtc_write_pending.load()) {
    utc_ns = opensensor::utc::estimate_ns(now, anchor_mono_us, anchor_utc_ns);
    fraction_ns = utc_ns % 1000000000;
    overdue = now - rtc_write_requested_us.load() > 5000000LL;
    due = fraction_ns < 60000000LL || overdue;
    if (due)
      rtc_write_pending = false;
  }
  portEXIT_CRITICAL(&clock_mutex);
  if (!due)
    return;
  if (!hooks.rtc_write) {
    oslog.println("PARQUET RTC write=skipped reason=absent");
    return;
  }
  const auto seconds = (utc_ns + 500000000) / 1000000000;
  const bool ok = hooks.rtc_write(seconds, hooks.context);
  rtc_state = ok ? 1 : 2;
  oslog.printf("PARQUET RTC write=%s epoch_s=%lld late_ms=%lld%s\n",
               ok ? "ok" : "readback-mismatch", static_cast<long long>(seconds),
               static_cast<long long>(fraction_ns / 1000000),
               overdue ? " overdue=true" : "");
}

// ---- BLE `status` document and control handlers
// (docs/shared/ble-sync-protocol.md)

std::size_t build_status_json(char *out, std::size_t size) {
  std::int32_t generation, source;
  std::int64_t now, mono_anchor, utc_anchor;
  portENTER_CRITICAL(&clock_mutex);
  now = esp_timer_get_time();
  generation = clock_generation;
  source = clock_source;
  mono_anchor = anchor_mono_us;
  utc_anchor = anchor_utc_ns;
  portEXIT_CRITICAL(&clock_mutex);
  StatusSnapshot view;
  view.uptime_seconds = static_cast<std::uint32_t>(now / 1000000);
  // Rows in RAM that are in no file yet, the hold queue included (0005).
  view.buffered = buffered.load() + held_rows.load();
  view.finalized = finalized.load();
  view.dropped = dropped.load();
  view.errors = errors.load();
  view.missed = missed_deadlines.load();
  view.failed = worker_failed.load();
  view.codec = selected_codec.load();
  view.utc = generation != 0;
  view.generation = generation;
  view.clock_source =
      static_cast<std::uint8_t>(generation ? source : kClockNone);
  view.rtc_state = static_cast<std::uint8_t>(rtc_state.load());
  if (generation) {
    view.utc_ms =
        opensensor::utc::estimate_ns(now, mono_anchor, utc_anchor) / 1000000;
    view.clock_age_seconds = (now - mono_anchor) / 1000000;
  }
  view.storage_ok = storage_ok.load();
  view.sd_state = static_cast<storage::State>(sd_state.load());
  view.total_kib = total_kib.load();
  view.used_kib = used_kib.load();
  view.heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  view.partials = partials_seen.load();
  view.mount_epoch = mount_epoch.load();
  view.quarantined = partials_quarantined.load();
  view.quarantine_bytes = quarantine_bytes.load();
  view.open_rows = open_rows.load();
  view.open_groups = open_groups.load();
  const auto disconnects = ble::disconnect_stats();
  view.disconnects = static_cast<std::uint16_t>(
      std::min<std::uint32_t>(disconnects.count, UINT16_MAX));
  view.last_disconnect = static_cast<std::uint8_t>(disconnects.last);
  view.notices = notices().bits;
  return format_status(view, out, size);
}

// The ten advertising bytes are derived from the same state as `status`; the
// BLE side only issues an HCI command when flags or the counter changed.
void publish_advert() {
  std::int32_t generation, source;
  portENTER_CRITICAL(&clock_mutex);
  generation = clock_generation;
  source = clock_source;
  portEXIT_CRITICAL(&clock_mutex);
  ble::AdvertState advert;
  advert.finalized = finalized.load();
  if (!generation)
    advert.flags |= ble::kAdvNoUtc;
  else if (source == kClockRtc)
    advert.flags |= ble::kAdvClockRestored;
  if (unlisted_files.load())
    advert.flags |= ble::kAdvNewFiles;
  if (storage_ok.load())
    advert.flags |= ble::kAdvSd;
  if (lan::status().mdns)
    advert.flags |= ble::kAdvLan;
  if (worker_failed.load())
    advert.flags |= ble::kAdvFail;
  if (::config::setup_pending())
    advert.flags |= ble::kAdvSetup;
  ble::publish_advert(advert);
}

// Any task. Logs the notice set when it changed since the last call. Screens
// poll notices(), so nothing is posted (#260).
std::atomic<std::uint16_t> last_notice_bits{0};
void publish_notices() {
  const auto set = notices();
  if (last_notice_bits.exchange(set.bits) == set.bits)
    return;
  const auto top = opensensor::notice::top(set);
  const auto key =
      top ? opensensor::notice::key(*top) : std::string_view{"none"};
  oslog.printf("PARQUET NOTICE bits=%u top=%.*s\n", unsigned(set.bits),
               static_cast<int>(key.size()), key.data());
}

void publish_status() {
  publish_notices();
  char json[ble::kMaxJson + 16];
  const std::size_t length = build_status_json(json, sizeof(json));
  if (length && length <= ble::kMaxJson) {
    ble::publish_status(json, length);
    lan::publish_status(json, length);
  }
  publish_advert();
}

// Main task only. Rate limits the LIVE overflow line and remembers its state.
LiveOverflow live_overflow;

// Publishes the `live` snapshot of the row that was just queued. The board's
// field table decides which keys appear, see os_logger_live.h. An object over
// ble::kMaxJson publishes every key as null so the previous sample is not
// served as current.
void publish_live(const Sample &row, std::int64_t now) {
  char json[ble::kMaxJson + 1];
  const auto live = live_overflow.publish(config.fields, field_count, row, json,
                                          sizeof(json), now);
  if (live.log) {
    char line[64];
    if (format_live_overflow(line, sizeof(line), live.needed, ble::kMaxJson))
      oslog.print(line);
  }
  if (live.length && live.length <= ble::kMaxJson) {
    ble::publish_live(json, live.length);
    lan::publish_live(json, live.length);
  }
}

// The request being executed; handlers answer on its link, peer and generation.
const ble::ControlRequest *current_request = nullptr;
// The ABORT stamp of the request or LIST step being executed, or nullptr. A
// LIST step has no request, only the job's stamp.
const ossync::abort::Tag *current_abort = nullptr;

std::uint32_t link_generation(ble::Link link, std::uint8_t peer = 0) {
  return link == ble::Link::Lan ? lan::connection_generation(peer)
                                : ble::connection_generation();
}
std::uint16_t link_payload_max() {
  if (current_request && current_request->link == ble::Link::Lan)
    return lan::payload_max(current_request->peer);
  // GATT attribute values are at most 512 bytes; Android's stack silently
  // discards larger notifications while macOS accepts them (measured
  // 2026-09-17: every 514-byte CHUNK vanished on a OnePlus, the short final
  // chunk arrived). So a BLE frame never exceeds 512 even at MTU 517.
  const std::uint16_t raw = ble::payload_max();
  return raw > ble::kMaxFrame ? ble::kMaxFrame : raw;
}
void service_samples_while_waiting();
// Between ring-space waits: the worker is alive and keeps taking samples. A
// frame stops waiting once an ABORT arrived, and a data frame also once a
// critical battery close is due (os_logger_transfer_gate.h). A terminal
// ERROR does not, and the slow peer rule bounds that wait.
bool error_wait_step(void *) {
  stamp_heartbeat();
  service_samples_while_waiting();
  return true;
}
// The wait context marks a data frame, null for any other frame.
void *wait_context(const std::uint8_t *frame, std::size_t length) {
  static bool data_tag = true;
  return power::data_frame(frame, length) ? &data_tag : nullptr;
}
bool data_wait_step(void *context) {
  error_wait_step(context);
  return power::keep_waiting(
      emergency_close, current_abort && ossync::abort::pending(*current_abort),
      context != nullptr, uptime_ms());
}
bool lan_deliver(const std::uint8_t *frame, std::size_t length,
                 std::uint8_t peer, std::uint32_t generation) {
  return lan::deliver(frame, length, peer, generation, data_wait_step,
                      wait_context(frame, length));
}
bool lan_error(ble::Op op, ble::Error code, const char *detail,
               std::uint8_t peer, std::uint32_t generation) {
  std::uint8_t frame[lan::kErrorFrameBytes]{};
  const std::size_t length = lan::encode_error(frame, op, code, detail);
  return lan::deliver(frame, length, peer, generation, error_wait_step,
                      nullptr);
}
bool respond(const std::uint8_t *frame, std::size_t length) {
  // A long LIST or READ is progress, not a stall: stamp the heartbeat per
  // frame so the stall detector only fires when sending truly stops.
  stamp_heartbeat();
  return current_request && current_request->link == ble::Link::Lan
             ? lan_deliver(frame, length, current_request->peer,
                           current_request->link_generation)
             : ble::deliver(frame, length,
                            current_request ? current_request->link_generation
                                            : 0,
                            data_wait_step, wait_context(frame, length));
}
bool respond_error(ble::Op op, ble::Error code, const char *detail) {
  return current_request && current_request->link == ble::Link::Lan
             ? lan_error(op, code, detail, current_request->peer,
                         current_request->link_generation)
             : ble::deliver_error(
                   op, code, detail,
                   current_request ? current_request->link_generation : 0,
                   error_wait_step, nullptr);
}
// Archive policy stays with the board worker; file-transfer sessions and wire
// frames are shared across boards and BLE/LAN transports.
ossync::ArchiveSession archive_session(
    {nullptr,
     [](void *, bool start, unsigned budget, ossync::FileEmitter emit,
        void *context, unsigned &partials) {
       return archive_list.step(start, budget, emit, context, partials);
     },
     [](void *, const char *name, char *path, std::size_t size) {
       return resolve_path(name, path, size);
     },
     [](void *, const char *path, FILE *file, ossync::FileCheck &check) {
       return check_archive_file(path, file, check);
     },
     [](void *) { return total_kib.load(); },
     [](void *) { return used_kib.load(); },
     [](void *) {
       // A file finalized during the walk keeps new_files set, since this
       // listing may not include it.
       if (archive_list.saw_every_finalized())
         unlisted_files = false;
       publish_advert();
     },
     [](void *) { lock_bus(); }, [](void *) { unlock_bus(); },
     [](void *, const char *line) { oslog.record_only().print(line); },
     [](void *, std::size_t slot) -> void * {
       return writer_state->read_buffers[slot];
     },
     [](void *) { return std::int64_t(esp_timer_get_time()); },
     [](void *) { archive_list.cancel(); },
     // A due critical battery close ends a LIST job before its next step or
     // FILE. CHUNK frames and ring waits stop through the transfer gate,
     // which reads the same close (os_logger_transfer_gate.h).
     [](void *) { return emergency_close.preempt(uptime_ms()); },
     [](void *, bool start, const ossync::ListCursor &cursor,
        ossync::ListSinceResult &result, unsigned budget,
        ossync::FileEmitter emit, void *context, unsigned &partials) {
       return archive_list.step_since(start, cursor, result, budget, emit,
                                      context, partials);
     }},
    {nullptr,
     [](void *, ble::Link link, std::uint8_t peer) {
       return link_generation(link, peer);
     },
     [](void *, ble::Link link, std::uint8_t peer) {
       return link == ble::Link::Lan ? lan::payload_max(peer)
                                     : ble::payload_max();
     },
     [](void *, ble::Link link, std::uint8_t peer, std::uint32_t generation,
        const std::uint8_t *frame, std::size_t length) {
       // A due critical battery close stops a READ at its next CHUNK with
       // READ_END busy. LIST frames pass, since the session's preempted
       // hook already ends the job before each FILE.
       if (power::refuses_frame(emergency_close, frame, length, uptime_ms()))
         return false;
       return link == ble::Link::Lan
                  ? lan_deliver(frame, length, peer, generation)
                  : ble::deliver(frame, length, generation, data_wait_step,
                                 wait_context(frame, length));
     },
     [](void *, ble::Link link, std::uint8_t peer, std::uint32_t generation,
        ble::Op op, ble::Error code, const char *detail) {
       return link == ble::Link::Lan
                  ? lan_error(op, code, detail, peer, generation)
                  : ble::deliver_error(op, code, detail, generation,
                                       error_wait_step, nullptr);
     },
     [](void *) { stamp_heartbeat(); }});

// begin() points `descriptor` at config.descriptor (.rodata) once the config
// validates, before any link starts. The worker only reads it afterwards.
// `progress` keeps the heartbeat and samples moving through a long OTA_END.
ossync::ControlReplies control_replies{
    .context = nullptr,
    .payload_max = [](void *, ble::Link) { return link_payload_max(); },
    .respond = [](void *, ble::Link, const std::uint8_t *frame,
                  std::size_t length) { return respond(frame, length); },
    .error = [](void *, ble::Link, ble::Op op, ble::Error code,
                const char *detail) { return respond_error(op, code, detail); },
    .progress = [](void *) { static_cast<void>(error_wait_step(nullptr)); },
};

// GET_CONFIG page 1 location.gnss_cell, on the worker. begin() wires it only
// when the board has a gnss_fix hook. The hook copies the reader's newest fix
// without blocking, and only a fresh res 8 cell leaves.
std::uint64_t gnss_readback(void *) {
  opensensor::gnss::Fix fix;
  if (!hooks.gnss_fix(fix, hooks.context))
    return 0;
  return opensensor::gnss::readback_cell(fix, esp_timer_get_time()).value_or(0);
}

std::int64_t uptime_seconds() { return esp_timer_get_time() / 1000000; }

// Fresh free-space reading. False when the volume cannot answer.
// A first free-cluster count can scan the whole FAT, so it is stamped on both
// sides and bounded only by the watchdog timeout.
bool measure_free(std::uint64_t &free_bytes) {
  if (!hooks.storage_free_bytes)
    return false;
  stamp_heartbeat();
  bool ok;
  {
    BusLock lock;
    ok = hooks.storage_free_bytes(free_bytes, hooks.context);
  }
  stamp_heartbeat();
  return ok;
}

// Capacity and allocation unit right after a mount. Configures the governor
// thresholds and returns false when the volume cannot report free space.
bool measure_volume() {
  std::uint64_t total = 0, used = 0;
  std::uint32_t cluster = 0, serial = 0;
  stamp_heartbeat();
  {
    BusLock lock;
    total = hooks.storage_total_bytes ? hooks.storage_total_bytes(hooks.context)
                                      : 0;
    used =
        hooks.storage_used_bytes ? hooks.storage_used_bytes(hooks.context) : 0;
    cluster = hooks.storage_cluster_bytes
                  ? hooks.storage_cluster_bytes(hooks.context)
                  : 0;
    serial = hooks.storage_volume_serial
                 ? hooks.storage_volume_serial(hooks.context)
                 : 0;
  }
  // NVS is read outside the bus lock.
  mount_epoch = volume_epoch(serial);
  stamp_heartbeat();
  total_kib = static_cast<std::uint32_t>(total / 1024);
  used_kib = static_cast<std::uint32_t>(used / 1024);
  std::uint64_t free_bytes = 0;
  const bool ok = total != 0 && measure_free(free_bytes);
  oslog.printf(
      "PARQUET STORAGE mount cluster_bytes=%lu total_kib=%llu "
      "free_kib=%llu reserve_kib=%llu high_kib=%llu mount_epoch=%08lx\n",
      static_cast<unsigned long>(cluster),
      static_cast<unsigned long long>(total / 1024),
      static_cast<unsigned long long>(free_bytes / 1024),
      static_cast<unsigned long long>(storage::thresholds(total).reserve /
                                      1024),
      static_cast<unsigned long long>(storage::thresholds(total).high / 1024),
      static_cast<unsigned long>(mount_epoch.load()));
  governor.configure(total);
  if (ok)
    governor.observe_free(free_bytes, uptime_seconds());
  return ok;
}

// Mirrors the governor into STATUS and the log. Entering Full finalizes the
// open telemetry file so its rows are readable while logging is paused; the
// footer is a few KiB and comes out of the hard reserve.
void publish_storage(storage::State previous) {
  auto current = governor.state();
  if (current == storage::State::Full && previous != current &&
      writer_state->telemetry.open() && !on_flash(writer_state->telemetry) &&
      !finalize_file(writer_state->telemetry)) {
    governor.write_failed(uptime_seconds());
    current = governor.state();
  }
  portENTER_CRITICAL(&storage_mutex);
  sd_state = static_cast<std::uint8_t>(current);
  worker_failed = storage::alarm(current); // fail means "not writing"
  portEXIT_CRITICAL(&storage_mutex);
  if (current == previous)
    return;
  const auto free_kib =
      static_cast<unsigned long long>(governor.free_bytes() / 1024);
  oslog.printf("PARQUET STORAGE state=%s previous=%s free_kib=%llu "
               "retry_attempts=%lu\n",
               storage::state_name(current), storage::state_name(previous),
               free_kib, static_cast<unsigned long>(governor.retry_attempts()));
  if (current == storage::State::Full)
    oslog.printf("PARQUET ALARM storage=full free_kib=%llu action=paused "
                 "deleted=0\n",
                 free_kib);
  publish_status();
}

constexpr std::int64_t kFlashRetrySeconds = 60;

// Reads the flash free space. A volume that cannot answer reads as full, so
// no new file starts there.
void measure_flash() {
  if (!flash_ready)
    return;
  stamp_heartbeat();
  const auto space = opensensor::storage::flash_volume_space();
  stamp_heartbeat();
  if (space) {
    flash_free = space->free_bytes;
    return;
  }
  flash_free = 0;
  ++errors;
  oslog.println("OS FLASH ERROR operation=space");
}

// Where a new telemetry file goes (decision record 0004, items 4 and 6).
// Logs a change of target, and the flash volume falling below its reserve or
// getting room back, once per transition. Never deletes to make room.
archive_target::Target choose_target() {
  archive_target::Inputs in{
      .card_ready = governor.writable(),
      .flash_mounted = flash_ready && uptime_seconds() >= flash_retry_at,
      .flash_free_bytes = flash_free,
      .flash_reserve_bytes = config.fallback_reserve_bytes};
  const auto target = archive_target::choose(in);
  if (!flash_root)
    return target;
  // The reserve check alone, whether or not the card is there.
  in.card_ready = false;
  in.flash_mounted = flash_ready;
  const bool full = archive_target::flash_below_reserve(in);
  if (full != flash_full) {
    flash_full = full;
    if (full)
      oslog.printf("OS FLASH full free=%llu reserve=%llu\n",
                   static_cast<unsigned long long>(flash_free),
                   static_cast<unsigned long long>(in.flash_reserve_bytes));
    else
      oslog.printf("OS FLASH room free=%llu\n",
                   static_cast<unsigned long long>(flash_free));
  }
  if (!storage_target_logged || target != storage_target) {
    storage_target = target;
    storage_target_logged = true;
    oslog.printf("OS STORAGE target=%s\n", archive_target::target_name(target));
  }
  return target;
}

// True when the next commit writes to flash. An open file keeps its root, a
// new one takes the chosen target.
bool commit_to_flash() {
  const OutputFile &open = writer_state->telemetry;
  return open.open() ? on_flash(open)
                     : choose_target() == archive_target::Target::Flash;
}

// A commit may run: to the open flash file, to a new flash file, or to the
// card while the governor lets it write.
bool can_commit(bool storage_ready) {
  return commit_to_flash() || (storage_ready && governor.writable());
}

// A flash write leaves the card governor alone. A failure pauses new flash
// files for kFlashRetrySeconds, the open one was closed and quarantined.
bool flash_commit(std::size_t &count, bool finalize, bool *written) {
  next_root = flash_root;
  flash_holds_files = true;
  const bool ok = commit(count, finalize);
  next_root = kDirectory;
  // A finalized or quarantined flash file is a new name for copy back, so
  // its next step walks the root again (#215).
  if (!ok || !writer_state->telemetry.open())
    copy_back::flash_changed();
  if (written)
    *written = ok;
  if (!ok) {
    flash_retry_at = uptime_seconds() + kFlashRetrySeconds;
    oslog.printf("OS FLASH ERROR operation=write retry_s=%lld\n",
                 static_cast<long long>(kFlashRetrySeconds));
  }
  measure_flash();
  return ok;
}

// Every telemetry write passes here so the governor sees each result. A
// failure never retries in place; the probe schedule owns recovery. The
// result is false when the write or the free space reading failed.
// `written`, when given, reports the write alone, so a caller can tell a
// good finalize from a card that then failed to report its free space.
// A flash file, or a new file while flash is the target, goes to
// flash_commit() instead.
bool governed_commit(std::size_t &count, bool finalize,
                     bool *written = nullptr) {
  if (commit_to_flash())
    return flash_commit(count, finalize, written);
  next_root = kDirectory;
  const auto previous = governor.state();
  bool ok = commit(count, finalize);
  if (written)
    *written = ok;
  if (ok)
    card_writes = archive_target::CardWrites::Passed;
  std::uint64_t free_bytes = 0;
  if (ok && measure_free(free_bytes)) {
    governor.observe_free(free_bytes, uptime_seconds());
  } else {
    ok = false;
    governor.write_failed(uptime_seconds());
  }
  publish_storage(previous);
  return ok;
}

// The codec-test file and its stdio staging are borrowed from PSRAM only for
// that command, so the resident workspace carries no benchmark OutputFile.
bool alloc_benchmark() {
  constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  void *file = heap_caps_calloc(1, sizeof(OutputFile), caps);
  auto *staging = static_cast<char *>(heap_caps_malloc(kStagingBytes, caps));
  if (!file || !staging) {
    heap_caps_free(file);
    heap_caps_free(staging);
    return false;
  }
  writer_state->benchmark = new (file) OutputFile{};
  writer_state->benchmark->staging = staging;
  return true;
}

void free_benchmark() {
  OutputFile *target = writer_state->benchmark;
  if (!target)
    return;
  writer_state->benchmark = nullptr;
  // Normally already closed by finalize_file or close_failed. A leftover
  // handle is closed under the bus lock like every other SD call.
  if (target->file) {
    BusLock lock;
    std::fclose(target->file);
  }
  heap_caps_free(target->staging);
  target->~OutputFile();
  heap_caps_free(target);
}

// True when no writer file is open, so the card may be remounted.
// probe_storage releases the archive session's read streams through
// remounted(), and after mounted() the next READ on each handle reopens the
// path and rechecks its size and CRC.
// A flash file stays open across a card remount.
bool files_closed() {
  return (!writer_state->telemetry.open() ||
          on_flash(writer_state->telemetry)) &&
         (!writer_state->benchmark || !writer_state->benchmark->open());
}

// Remount (when the board allows it) and re-measure. Clears Retry only when
// the card answers and, with rows waiting, a write succeeds again.
// With remount false the probe keeps the mount and only measures and writes.
void probe_storage(std::size_t &count, bool &storage_ready,
                   bool remount = true) {
  const auto previous = governor.state();
  const auto now = uptime_seconds();
  bool mounted_again = false;
  const bool may_remount = remount && hooks.storage_remount;
  bool ok = storage_ready || may_remount;
  // An open file is finalized (or closed and quarantined by close_failed on
  // error) so no FILE* outlives the mount.
  if (ok && may_remount && writer_state->telemetry.open() &&
      !on_flash(writer_state->telemetry))
    finalize_file(writer_state->telemetry);
  if (ok && may_remount && files_closed()) {
    // A copy back holds card files, and the card may be another one.
    copy_back::cancel("remount");
    // A remount may follow an external card edit, so cached CRCs go too.
    archive_session.remounted();
    writer_state->crc_cache.clear();
    // The card may be another one until the mount reads its serial.
    mount_epoch = 0;
    stamp_heartbeat();
    {
      BusLock lock;
      ok = hooks.storage_remount(hooks.context) &&
           opensensor::logger::detail::ensure_directory(kDirectory);
    }
    stamp_heartbeat();
    mounted_again = ok;
  }
  if (mounted_again) {
    archive_session.mounted();
    copy_back::run_now();
    upload_port::mounted();
  }
  std::uint64_t free_bytes = 0;
  ok = ok && (!mounted_again || measure_volume()) && measure_free(free_bytes);
  if (ok && !storage_ready) {
    storage_ready = true;
    storage_ok = true;
  }
  // Partials left by the pulled card move before any new file is created,
  // so the probe write below can never quarantine its own open file.
  if (ok && mounted_again &&
      storage::remount_scans_partials(previous, free_bytes,
                                      governor.limits())) {
    const unsigned quarantined = quarantine_partials();
    oslog.printf("PARQUET RECOVERY quarantined=%u repaired=0 deleted=0 "
                 "origin=remount\n",
                 quarantined);
  }
  // Waiting rows are the real write test. Committed while still in Retry so
  // a card that mounts but cannot write keeps its growing backoff.
  // probe_action() decides whether an open flash file is finalized first, so
  // the rows open a card file, or stays open because the card stays Full or
  // failed its last test (#219). A failed flash finalize is logged and
  // paused by flash_commit and never fails the card probe. With no rows
  // waiting nothing is written, and the next card write is the test (#218).
  if (ok) {
    const auto plan = archive_target::probe_action(
        {.space_ok = free_bytes >= governor.limits().reserve,
         .card_writable = storage::writable(
             storage::probe_state(previous, free_bytes, governor.limits())),
         .rows_waiting = count != 0,
         .flash_open = on_flash(writer_state->telemetry),
         .flash_takes_rows = commit_to_flash(),
         .writes = card_writes,
         .failed_age_s = now - card_failed_at});
    using enum archive_target::ProbeAction;
    if (plan == FinalizeWrite) {
      std::size_t none = 0;
      flash_commit(none, true, nullptr);
    }
    if (plan == Write || plan == FinalizeWrite) {
      next_root = kDirectory;
      if (commit(count, false)) {
        card_writes = archive_target::CardWrites::Passed;
        ok = measure_free(free_bytes);
      } else {
        card_writes = archive_target::CardWrites::Failed;
        card_failed_at = now;
        ok = false;
      }
    } else if (plan == Defer) {
      ok = false;
    } else if (card_writes != archive_target::CardWrites::Failed) {
      card_writes = archive_target::CardWrites::Untested;
    }
  }
  if (ok)
    governor.probe_succeeded(free_bytes, now);
  else
    governor.probe_failed(now);
  publish_storage(previous);
}

// Runs due probes and the 60 s free-space recheck while not Ready. A Full
// card is remounted so space freed on a PC becomes visible. While a radio
// LIST job runs a periodic remount waits for it (os_logger_list_job.h).
// `owner` marks an owner action or the emergency close, which remounts at
// once even if that ends the job.
listjob::StoragePlanner storage_planner;
void service_storage(std::size_t &count, bool &storage_ready,
                     bool owner = false) {
  const auto now = uptime_seconds();
  const auto state = governor.state();
  listjob::StorageInputs in;
  in.probe_due = governor.probe_due(now);
  in.can_probe = storage_ready || hooks.storage_remount;
  in.recheck_due = governor.recheck_due(now);
  in.full = state == storage::State::Full;
  in.retry = state == storage::State::Retry;
  in.remount = hooks.storage_remount != nullptr;
  in.files_closed = files_closed();
  in.listing = archive_session.listing();
  in.owner = owner;
  const auto pass = storage_planner.next(in);
  if (pass == listjob::StoragePass::Idle)
    return;
  if (pass != listjob::StoragePass::Recheck) {
    probe_storage(count, storage_ready, pass == listjob::StoragePass::Probe);
    return;
  }
  const auto previous = state;
  std::uint64_t free_bytes = 0;
  if (measure_free(free_bytes))
    governor.observe_free(free_bytes, now);
  else
    governor.write_failed(now);
  publish_storage(previous);
}

// In Ready the worker touches the card only at a batch commit, so a pulled
// card would read as logging until then. The optional storage_present hook
// asks the card for its status about every storage::kPresenceSeconds instead.
// A failed answer is a write failure, so the Retry probe and remount path
// takes over and STATUS and the screen show logging stopped.
std::int64_t presence_checked = 0;
void service_presence(bool storage_ready) {
  if (!hooks.storage_present)
    return;
  const auto now = uptime_seconds();
  const auto previous = governor.state();
  if (!storage::presence_due(previous, storage_ready, now, presence_checked))
    return;
  presence_checked = now;
  // A card that stops answering can hold the bus until the SDMMC timeout, as
  // measure_free can, so the stamps keep that wait from reading as a stall.
  stamp_heartbeat();
  bool present;
  {
    BusLock lock;
    present = hooks.storage_present(hooks.context);
  }
  stamp_heartbeat();
  if (present)
    return;
  ++errors;
  oslog.println("PARQUET ERROR operation=card-status action=retry");
  governor.write_failed(now);
  publish_storage(previous);
}

// Explicit owner actions retry at once instead of waiting for the backoff.
bool storage_writable(std::size_t &count, bool &storage_ready);

// A commit may go ahead now: to flash without touching the card, or else to
// a card that probes writable.
bool commit_writable(std::size_t &count, bool &storage_ready) {
  return commit_to_flash() || storage_writable(count, storage_ready);
}

bool storage_writable(std::size_t &count, bool &storage_ready) {
  governor.request_probe();
  service_storage(count, storage_ready, true);
  return storage_ready && governor.writable();
}

// The worker's view of the card for attempt_close(). In Retry, writable()
// runs the governor probe, which finalizes the open telemetry file,
// remounts, reports remounted() and mounted() to the archive session and
// commits the buffered rows to a new file. Open READ handles are rechecked
// before their next CHUNK (#41). finalize() then closes whatever is left,
// and the caller counts every finalized file, so result=closed with files=1
// can mean the probe already closed it. finalize() reports only the write,
// a failed free space reading after a good finalize still counts as closed
// while the governor records the failure.
struct CloseStorage {
  std::size_t &count;
  bool &storage_ready;
  bool has_data() const { return count || writer_state->telemetry.open(); }
  bool writable() { return commit_writable(count, storage_ready); }
  bool finalize() {
    bool written = false;
    governed_commit(count, true, &written);
    return written;
  }
};

// `parquet flush`. Finishes the open file with the buffered rows. Never
// resets or sleeps.
void flush_batch(std::size_t &count, bool &storage_ready) {
  CloseStorage storage{count, storage_ready};
  const auto outcome = power::attempt_close(storage);
  if (outcome == power::CloseOutcome::NothingOpen)
    oslog.println("PARQUET ERROR operation=flush reason=empty");
  else if (outcome == power::CloseOutcome::BusyRetry)
    oslog.printf("PARQUET ERROR operation=flush reason=storage-%s\n",
                 storage::state_name(governor.state()));
}

// The critical battery close, run at the top of each worker pass so it
// never waits behind queued commands. Rows already buffered survive a
// brownout, rows still queued go to the next file. Busy or failed attempts
// back off until the card recovers or the retry bound is spent. The pass
// and its log line live in os_logger_emergency_close.h. `files` counts every
// file finalized during the attempt, including one the storage probe closed.
void service_emergency_close(std::size_t &count, bool &storage_ready) {
  const auto now = uptime_ms();
  // A due close first ends a running LIST with ERROR busy "preempted", so
  // its Retry remount never reaches a live walk. A request() landing after
  // this check still ends the LIST through the remount, as busy "remount".
  listjob::preempt_for_close(archive_session, emergency_close, now);
  const std::uint32_t finalized_before = finalized.load();
  CloseStorage storage{count, storage_ready};
  const auto pass = power::service(emergency_close, storage, now);
  char line[160];
  if (power::format_pass(line, sizeof(line), pass, emergency_close,
                         storage::state_name(governor.state()),
                         unsigned(finalized.load() - finalized_before), now))
    oslog.println(line);
}

struct WorkerState {
  std::size_t &count;
  bool &storage_ready;
};
// Set while the worker executes a control request.
WorkerState *active_state = nullptr;

// Never mix clock epochs, UTC windows (including midnight), locations or
// deployment ids in a file: the open file, or else the RAM batch, is the
// reference.
bool fits_batch(const Sample &row, std::size_t count) {
  const OutputFile &open = writer_state->telemetry;
  if (open.open())
    return same_window(row, open.epoch, open.window) &&
           same_file_labels(row, open);
  if (!count)
    return true;
  const auto &previous = writer_state->rows[0];
  return same_window(row, static_cast<std::int32_t>(previous.data[clock_epoch]),
                     window_index(previous)) &&
         same_file_labels(row, previous);
}

// While a LAN reply waits for ring space, move queued samples into the RAM
// batch so the sample queue does not overflow. Only appends that need no card
// write happen here: the bus may be held by the transfer, so anything else
// stays queued for the main loop.
void service_samples_while_waiting() {
  // Mirrors the main loop: without storage or a remount hook rows are dropped
  // there, and a row the batch cannot take needs a write.
  if (!active_state ||
      (!active_state->storage_ready && !hooks.storage_remount && !flash_ready))
    return;
  static Sample row;
  auto &count = active_state->count;
  while (xQueuePeek(samples, &row, 0) == pdTRUE) {
    if (count + 1 >= rows_per_group() || count + 1 >= kMaxRows ||
        !row_dated(row) || !fits_batch(row, count))
      return;
    xQueueReceive(samples, &row, 0);
    writer_state->rows[count++] = row;
    buffered = count;
  }
}

void handle_control_request(const ble::ControlRequest &request,
                            WorkerState &state) {
  archive_session.reconcile();
  if (!request.length || request.length > sizeof(request.bytes) ||
      (request.link == ble::Link::Lan && request.peer >= ble::kMaxLanClients) ||
      (request.link == ble::Link::Ble && request.peer != 0) ||
      request.link_generation != link_generation(request.link, request.peer))
    return;
  if (archive_session.handle(request, archive_ready(state.storage_ready)) ||
      ossync::ota::handle(request, control_replies))
    return;
  // The up. keys and pages 8 to 12 (#144), once the uploader has its config.
  control_replies.upload = upload_port::config_hooks();
  if (ossync::handle_common_control(request, control_replies)) {
    // A cell or mobility change flips the setup bit now, not at the next
    // sample. The BLE host applies it and starts its 60 s fast window.
    if (request.bytes[0] == ble::kOpSetConfig)
      publish_advert();
    return;
  }
  const std::size_t body_length = request.length - 1;
  switch (request.bytes[0]) {
  case ble::kOpSetTime: {
    opensensor::sync::TimeRequest time;
    const auto decoded = opensensor::sync::decode_time_request(
        request.bytes + 1, body_length, time);
    if (decoded != opensensor::sync::TimeRequestResult::Ok) {
      respond_error(ble::kOpSetTime,
                    decoded == opensensor::sync::TimeRequestResult::Malformed
                        ? ble::kErrMalformed
                        : ble::kErrInvalidEpoch,
                    nullptr);
      return;
    }
    const auto seconds = time.seconds;
    std::int64_t skew_ns = 0;
    std::int32_t previous = kClockNone;
    if (!set_clock(seconds, request.received_mono_us, kClockHost, &skew_ns,
                   &previous, time.subsecond_us)) {
      respond_error(ble::kOpSetTime, ble::kErrInvalidEpoch, nullptr);
      return;
    }
    report_host_clock(request.link == ble::Link::Ble ? "ble" : "lan", seconds,
                      request.received_mono_us, previous, skew_ns);
    // Acceptance never flushes an unfinished interval. A genuine clock/UTC
    // transition closes the previous file when its next sample arrives.
    std::uint8_t frame[21];
    frame[0] = ble::kFrameTimeSet;
    const auto length = opensensor::sync::encode_time_ack(
        frame + 1, time, request.received_mono_us);
    respond(frame, length + 1);
    publish_status();
    return;
  }
  case ble::kOpFlush: {
    if (!state.count && !writer_state->telemetry.open()) {
      respond_error(ble::kOpFlush, ble::kErrNothingToFlush, nullptr);
      return;
    }
    if (!commit_writable(state.count, state.storage_ready)) {
      respond_error(ble::kOpFlush, ble::kErrStorage,
                    storage::state_name(governor.state()));
      return;
    }
    // Rows reported: RAM batch plus row groups already on the card.
    const auto rows =
        static_cast<std::uint16_t>(state.count + open_rows.load());
    if (!governed_commit(state.count, true)) {
      respond_error(ble::kOpFlush, ble::kErrStorage, "write");
      return;
    }
    std::uint8_t frame[7];
    frame[0] = ble::kFrameFlushed;
    put_u16(frame + 1, rows);
    put_u32(frame + 3, finalized.load());
    respond(frame, sizeof(frame));
    publish_status();
    return;
  }
  case ble::kOpStatus:
    publish_status();
    return;
  case ble::kOpReboot: {
    // Never lose the RAM batch to a reboot the owner asked for.
    if ((state.count || writer_state->telemetry.open()) &&
        can_commit(state.storage_ready))
      governed_commit(state.count, true);
    // Rows taken while REBOOTING waits for ring space would die with the
    // restart, so leave them in the sample queue.
    active_state = nullptr;
    constexpr std::uint16_t kDelayMs = 500;
    std::uint8_t frame[3];
    frame[0] = ble::kFrameRebooting;
    put_u16(frame + 1, kDelayMs);
    respond(frame, sizeof(frame));
    oslog.printf("PARQUET REBOOT source=%s delay_ms=%u\n",
                 request.link == ble::Link::Lan ? "lan" : "ble",
                 unsigned(kDelayMs));
    // LAN sessions hear BYE reboot before their sockets vanish.
    lan::drop_session(ble::DisconnectReason::Reboot);
    opensensor::console::flush();
    vTaskDelay(pdMS_TO_TICKS(kDelayMs));
    // After the delay REBOOTING has left; a BLE peer gets a recorded close too.
    ble::disconnect_and_wait(ble::DisconnectReason::Reboot, 1000);
    esp_restart();
    return;
  }
  default:
    respond_error(static_cast<ble::Op>(request.bytes[0]), ble::kErrUnknownOp,
                  nullptr);
  }
}

// The one request the running LIST job holds back, outside the queue. A
// held SET_CONFIG stays in control_secret and only `secret` is set, so no
// secret is copied here (#171).
struct ParkedRequest {
  ble::ControlRequest request{};
  bool waiting = false;
  bool secret = false;
};
ParkedRequest parked;

// The request a queued command stands for, null for a serial or network one
// or a marker whose slot is empty.
const ble::ControlRequest *control_of(Command &command) {
  if (command.source == Command::Source::Control)
    return &command.control;
  if (command.source == Command::Source::ControlSecret)
    return control_secret.held();
  return nullptr;
}

void serve_control(const ble::ControlRequest &request, std::size_t &count,
                   bool &storage_ready) {
  WorkerState state{count, storage_ready};
  const auto stamp = ossync::abort::tag(request);
  current_request = &request;
  current_abort = &stamp;
  active_state = &state;
  handle_control_request(request, state);
  active_state = nullptr;
  current_abort = nullptr;
  current_request = nullptr;
}

#if CONFIG_OS_LOGGER_BENCH_STALL
// Bench only. Blocks the worker without stamping its heartbeat, so the
// watchdog sees a real stall. 0 never returns.
void bench_stall(const char *text) {
  const auto seconds = bench::parse_stall_seconds(text);
  if (!seconds) {
    oslog.printf("PARQUET ERROR operation=bench-stall reason=%s\n",
                 bench::stall_error_name(seconds.error()));
    return;
  }
  oslog.printf("PARQUET BENCH stall_s=%lu\n",
               static_cast<unsigned long>(*seconds));
  const std::int64_t start = esp_timer_get_time();
  while (bench::stall_continues(*seconds, start, esp_timer_get_time()))
    vTaskDelay(pdMS_TO_TICKS(100));
  oslog.println("PARQUET BENCH stall-end");
}
#endif
// Brings up the flash fallback root once the card side is known: the root
// folder, its boot quarantine and the copy back state. Without the volume or
// on any failure flash stays off and the card works as before.
void start_flash_root() {
  if (!flash_root)
    return;
  bool made;
  {
    BusLock lock;
    made = opensensor::logger::detail::ensure_directory(flash_root);
  }
  if (!made) {
    ++errors;
    oslog.printf("OS FLASH ERROR operation=directory errno=%d\n", errno);
    return;
  }
  flash_ready = true;
  measure_flash();
  const unsigned quarantined = quarantine_flash_partials();
  oslog.printf("PARQUET RECOVERY quarantined=%u repaired=0 deleted=0 "
               "root=flash\n",
               quarantined);
  // The first copy pass finds out whether the root is empty.
  flash_holds_files = true;
  copy_back::start();
}

// Checks the PIN of the held serial line (#171). Runs `config-hex` itself
// and returns the verb of an authorised erase or reset. The line, the PIN and
// the hex are wiped on every exit. A refusal names the command and the
// reason, never the digits.
std::optional<secret_command::Verb> serve_secret_line() {
  struct Release {
    ~Release() { serial_secret.release(); }
  } release;
  auto *line = serial_secret.held();
  if (!line)
    return std::nullopt;
  line->back() = '\0';
  const auto now = esp_timer_get_time();
  auto pin = ::config::owner_pin();
  const auto decision =
      secret_command::decide(std::string_view{line->data()}, pin,
                             pin_gate_state ? &*pin_gate_state : nullptr, now);
  wipe_bytes(pin);
  if (decision.unparsed) {
    oslog.printf("OS PIN ok=0 reason=%s\n",
                 secret_command::parse_error_name(*decision.unparsed));
    return std::nullopt;
  }
  if (!decision.run) {
    const auto name = secret_command::verb_name(decision.verb);
    oslog.printf(
        "OS PIN ok=0 command=%.*s reason=%s failures=%lu retry_after_s=%lu\n",
        static_cast<int>(name.size()), name.data(),
        pin_gate::refusal_name(
            decision.refused.value_or(pin_gate::Refusal::Locked)),
        static_cast<unsigned long>(pin_gate_state ? pin_gate_state->failures()
                                                  : 0U),
        static_cast<unsigned long>(
            pin_gate_state ? pin_gate_state->retry_after_s(now) : 0U));
    return std::nullopt;
  }
  if (*decision.run != secret_command::Verb::ConfigHex)
    return decision.run;
  // The hex runs to the end of the NUL terminated line.
  const auto result =
      apply_config_hex(decision.hex.data(), upload_port::config_hooks());
  if (result.ok) {
    publish_advert(); // the setup bit flips now, as after a BLE SET_CONFIG
    opensensor::console::printf("OS CONFIG ok=1 reboot_required=%u\n",
                                result.reboot_required ? 1U : 0U);
  } else
    oslog.printf("OS CONFIG ok=0 key=%s\n", result.bad_key);
  return std::nullopt;
}

// How the factory reset left the upload CA files in /flash/osup/.
enum class [[nodiscard]] CaFiles : std::uint8_t { None, Removed, Error };

// Removes every regular file in /flash/osup/, the CA slot files and any
// `.tmp` of NVS `osup` (#170, decision record 0006). The folder stays. No
// folder, or no mounted flash volume, is None. Bounded, the folder holds at
// most four files by contract.
CaFiles remove_upload_ca() {
  constexpr std::size_t kMaxEntries = 32;
  BusLock lock;
  DIR *directory = opendir(opensensor::storage::kFlashUploadDirectory);
  if (!directory)
    return errno == ENOENT ? CaFiles::None : CaFiles::Error;
  bool removed = false, failed = false;
  char path[64];
  for (std::size_t seen = 0; seen < kMaxEntries; ++seen) {
    errno = 0;
    const dirent *entry = readdir(directory);
    if (!entry) {
      failed |= errno != 0;
      break;
    }
    if (entry->d_name[0] == '.')
      continue;
    const int length = std::snprintf(path, sizeof(path), "%s/%s",
                                     opensensor::storage::kFlashUploadDirectory,
                                     entry->d_name);
    struct stat info{};
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(path) ||
        stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
      failed = true;
      continue;
    }
    if (std::remove(path) == 0)
      removed = true;
    else
      failed = true;
  }
  closedir(directory);
  if (failed)
    return CaFiles::Error;
  return removed ? CaFiles::Removed : CaFiles::None;
}

[[nodiscard]] constexpr const char *ca_files_name(CaFiles files) {
  switch (files) {
  case CaFiles::None:
    return "none";
  case CaFiles::Removed:
    return "removed";
  case CaFiles::Error:
    return "error";
  }
  return "unknown";
}

// The device side of `parquet factory-reset <pin>` (#170, owner decision
// 2026-12-17), run in the order os_logger_factory_reset.h fixes and the host
// test checks. Rows of the old Thing id finish in their own file first. A
// file that cannot finish stays .partial and the next boot quarantines it.
// The archive, the flash fallback files and finalized Parquet are never
// touched, no step here removes a file outside /flash/osup/.
struct ResetSteps {
  std::size_t &count;
  bool &storage_ready;

  bool finish_file() {
    if (!count && !writer_state->telemetry.open())
      return true;
    return commit_writable(count, storage_ready) &&
           governed_commit(count, true);
  }
  // No new row, request or line from here on.
  static void stop() {
    archive_reset = true;
    copy_back::cancel("reset");
  }
  // Through the host while BLE runs. With BLE off or failed to start the
  // bonds still sit in NVS `nimble_bond` (CONFIG_BT_NIMBLE_NVS_PERSIST), so
  // the namespace is erased directly, the host is not there to race.
  static factory_reset::Step clear_bonds() {
    const auto result = ble::clear_bonds();
    if (result == ble::BondClear::Cleared)
      return {.ok = true, .name = "cleared"};
    if (result != ble::BondClear::NotRunning)
      return {.ok = false, .name = ble::bond_clear_name(result)};
    const auto erased = ::config::erase_ble_bonds();
    return erased ? factory_reset::Step{.ok = true, .name = "erased"}
                  : factory_reset::Step{.ok = false, .name = "error"};
  }
  // NVS `oscfg`, `osup` and `nvs.net80211`, and the RAM copies.
  static factory_reset::Step erase_settings() {
    const auto settings = ::config::factory_reset();
    if (settings)
      return {.ok = true, .name = "erased"};
    return {.ok = false, .name = ::config::reset_error_name(settings.error())};
  }
  static factory_reset::Step remove_ca() {
    const auto ca = remove_upload_ca();
    return {.ok = ca != CaFiles::Error, .name = ca_files_name(ca)};
  }
  static factory_reset::Step renew_thing() {
    ThingIdStore store;
    const auto thing = thing_id::renew(
        store, std::span<char, thing_id::kTextBytes>{thing_text},
        [](std::array<std::uint8_t, 16> &id) {
          esp_fill_random(id.data(), id.size());
        });
    if (thing) {
      // The new Thing has no file yet. Without this record its first boot
      // would take the missing one for a lost one.
      const auto found =
          writer_state->names.begin(slot_store, thing_text, true);
      oslog.printf("PARQUET NAMES state=%s\n", slot_names::found_name(found));
      return {.ok = true, .name = "renewed"};
    }
    return {.ok = false, .name = thing_id::stage_name(thing.error().stage)};
  }
  static factory_reset::Step renew_device() {
    DeviceSaltStore store;
    const auto salt = device_id::renew(store, fill_salt);
    if (salt)
      return {.ok = true, .name = "renewed"};
    return {.ok = false, .name = device_id::stage_name(salt.error().stage)};
  }
  static void clear_gate() {
    if (pin_gate_state)
      pin_gate_state->clear();
  }
  static void report(const factory_reset::Report &report) {
    oslog.printf("OS FACTORY_RESET ok=%u bonds=%s settings=%s ca=%s thing=%s "
                 "device=%s file=%s reboot=1\n",
                 report.ok() ? 1U : 0U, report.bonds.name, report.settings.name,
                 report.ca.name, report.thing.name, report.device.name,
                 report.file_closed ? "closed" : "partial");
  }
  // The line leaves the console before the restart.
  static void settle() {
    stamp_heartbeat();
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  // As on the erase path. PSRAM keeps its bytes over a software restart, so
  // no secret line or request may stay in a slot.
  static void release_secrets() {
    serial_secret.release();
    control_secret.release();
    parked.waiting = false;
    parked.secret = false;
    wipe_bytes(parked.request);
  }
  [[noreturn]] static void restart() { esp_restart(); }
};

[[noreturn]] void run_factory_reset(std::size_t &count, bool &storage_ready) {
  ResetSteps steps{.count = count, .storage_ready = storage_ready};
  (void)factory_reset::run(steps);
  // run() ends in steps.restart(), which does not return.
  esp_restart();
}

void storage_worker(void *) {
  // begin() gives the start signal right after it prints PARQUET BEGIN, so
  // every worker line of a boot follows that boot's BEGIN. Nothing between
  // the task create and the signal can fail, and the wait is bounded anyway.
  // The wait is far below the worker watchdog timeout, which ages from the
  // heartbeat begin() seeded, and a blocked task leaves the idle tasks free.
  // Only a begin() starved for the whole wait can reach the timeout. The
  // worker then starts anyway, because a worker that never starts would drop
  // every sample until the watchdog reset. Its lines may then come before
  // BEGIN, so it says so first.
  const bool released =
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kWorkerStartWaitMs)) != 0;
  if (!released) {
    ++errors;
    oslog.printf("PARQUET ERROR operation=worker-start-wait waited_ms=%lu "
                 "order=unordered\n",
                 static_cast<unsigned long>(kWorkerStartWaitMs));
  }
  // Startup scans below are covered from the first instruction.
  stamp_heartbeat();
  bool storage_ready;
  {
    BusLock lock;
    storage_ready =
        mounted && opensensor::logger::detail::ensure_directory(kDirectory);
  }
  storage_ok = storage_ready;
  if (storage_ready) {
    if (!measure_volume())
      governor.write_failed(uptime_seconds());
    publish_storage(storage::State::Retry);
    const unsigned quarantined = quarantine_partials();
    oslog.printf("PARQUET RECOVERY quarantined=%u repaired=0 deleted=0\n",
                 quarantined);
  } else {
    ++errors;
    oslog.printf("PARQUET ERROR operation=mount-or-directory "
                 "samples_will_be_dropped=true remount=%s\n",
                 hooks.storage_remount ? "retry" : "none");
    if (hooks.storage_remount)
      governor.write_failed(uptime_seconds());
    const auto state = static_cast<std::uint8_t>(governor.state());
    portENTER_CRITICAL(&storage_mutex);
    sd_state = state;
    worker_failed = true; // fail means "not writing"
    portEXIT_CRITICAL(&storage_mutex);
    publish_status();
  }
  start_flash_root();
  if (storage_ready || flash_ready)
    list_files(false);
  std::size_t count = 0;
  Sample row;
  Command command;
  power::PauseSweep pause_sweep;
  for (;;) {
    stamp_heartbeat();
    // Starts or deletes the upload task (#297). Never waits on it.
    upload_port::service_task();
    // A copy back never holds card files through a LIST job, an emergency
    // close or a card that left Ready.
    if (copy_back::copying() && !copy_back::allowed(storage_ready))
      copy_back::cancel("paused");
    service_emergency_close(count, storage_ready);
    // Sample priority is retained without sleeping before every control
    // request. Successful producers signal after copying to a queue.
    if (xQueueReceive(samples, &row, 0) == pdTRUE) {
      if ((!storage_ready && !hooks.storage_remount && !flash_ready) ||
          count == kMaxRows || !row_dated(row)) {
        ++dropped;
      } else {
        // A batch from another window can only leave RAM through a write.
        // While the card cannot take it, the new row is the one dropped. A
        // commit that wrote the rows and then failed its finalize or free
        // space read still left room, so the row is kept.
        if (!fits_batch(row, count) &&
            !admit_unfitted_row(
                can_commit(storage_ready),
                [&] { return governed_commit(count, true); },
                [&] { return fits_batch(row, count); })) {
          // The failed commit may have ended writability, and continue skips
          // the mirror below, so the drain stops before its next row.
          rows_writable = can_commit(storage_ready);
          rows_to_flash = commit_to_flash();
          ++dropped;
          continue;
        }
        writer_state->rows[count++] = row;
        buffered = count;
        if (count >= rows_per_group() && can_commit(storage_ready))
          governed_commit(count, false);
      }
    }
    // A pause never leaves a file open. A row taken from the queue after the
    // critical close opened a new one, so close it once more (#167).
    if (pause_sweep.due(pause_generation.load(), battery_paused.load(),
                        count || writer_state->telemetry.open(),
                        uxQueueMessagesWaiting(samples) == 0,
                        emergency_close.active() || emergency_close.pending()))
      emergency_close.request();
    service_storage(count, storage_ready);
    service_presence(storage_ready);
    // A recheck can resume without a probe write. A full batch would
    // otherwise drop every later sample. A failed commit leaves writable().
    if (count >= rows_per_group() && can_commit(storage_ready))
      governed_commit(count, false);
    // Logs a change of target or of flash room even while no row waits.
    if (flash_root)
      (void)choose_target();
    rows_writable = can_commit(storage_ready);
    rows_to_flash = commit_to_flash();
    storage_decided = true;
    // One bounded LIST step per pass, after samples and commits, so a large
    // card never holds the worker for a whole walk. The walk's reads stamp
    // the heartbeat, a stuck peer is bounded by its deliver wait.
    if (archive_session.listing()) {
      WorkerState state{count, storage_ready};
      active_state = &state;
      current_abort = archive_session.list_tag();
      archive_session.step(archive_ready(storage_ready));
      current_abort = nullptr;
      active_state = nullptr;
    }
    // A request the job holds back moves to the parked slot, so requests
    // behind it from other links still run between steps
    // (os_logger_list_job.h).
    const bool listing = archive_session.listing();
    const bool has_head = xQueuePeek(commands, &command, 0) == pdTRUE;
    const ble::ControlRequest *head = has_head ? control_of(command) : nullptr;
    const auto take =
        listjob::take(listing, parked.waiting, has_head,
                      head && archive_session.must_wait_for_list(*head));
    if (take == listjob::Take::Wait) {
      if (listing) {
        // One tick per step, so a walk of cached entries into a ring with
        // room still lets IDLE run for the task watchdog.
        vTaskDelay(1);
      } else if (!copy_back::copying() && upload_port::service(storage_ready)) {
        // One upload job per pass (#144), never while a copy back holds a
        // card handle, then a tick for IDLE like a LIST step.
        vTaskDelay(1);
      } else if (copy_back::service(storage_ready)) {
        // One copy back step per pass, then a tick for IDLE, like a LIST
        // step. Samples and requests still come first on the next pass.
        vTaskDelay(1);
      } else {
        // Drain pending samples before sleeping. Queue-then-signal also
        // covers an enqueue racing this check: the signal remains pending
        // until taken.
        work::wait_if_idle(samples, worker_wakeup);
      }
      continue;
    }
    if (take == listjob::Take::Park) {
      xQueueReceive(commands, &command, 0);
      // A held SET_CONFIG stays in its slot, only the flag says so.
      parked.secret = command.source == Command::Source::ControlSecret;
      if (!parked.secret)
        parked.request = command.control;
      parked.waiting = true;
      wipe_bytes(command.control);
      continue;
    }
    if (take == listjob::Take::Parked) {
      parked.waiting = false;
      if (parked.secret) {
        parked.secret = false;
        if (const auto *request = control_secret.held())
          serve_control(*request, count, storage_ready);
        // The PSK or PIN is wiped after its answer is sent.
        control_secret.release();
      } else {
        serve_control(parked.request, count, storage_ready);
        wipe_bytes(parked.request);
      }
      continue;
    }
    xQueueReceive(commands, &command, 0);
    if (command.source == Command::Source::Network) {
      const auto &anchor = command.network_time;
      if (set_clock(anchor.seconds, anchor.monotonic_us,
                    opensensor::utc::Network, nullptr, nullptr,
                    anchor.subsecond_us)) {
        oslog.printf(
            "PARQUET TIME epoch_s=%lld source=network monotonic_us=%lld\n",
            static_cast<long long>(anchor.seconds),
            static_cast<long long>(anchor.monotonic_us));
        publish_status();
      }
      continue;
    }
    if (command.source == Command::Source::Control) {
      serve_control(command.control, count, storage_ready);
      wipe_bytes(command.control);
      continue;
    }
    if (command.source == Command::Source::ControlSecret) {
      if (const auto *request = control_secret.held())
        serve_control(*request, count, storage_ready);
      // The PSK or PIN is wiped after its answer is sent.
      control_secret.release();
      continue;
    }
    // A PIN checked serial command (#171). config-hex runs inside
    // serve_secret_line(), erase and reset run below.
    std::optional<secret_command::Verb> authorised;
    if (command.source == Command::Source::SerialSecret) {
      authorised = serve_secret_line();
      if (!authorised)
        continue;
    }
    if (authorised == secret_command::Verb::FactoryReset) {
      run_factory_reset(count, storage_ready);
    } else if (authorised == secret_command::Verb::EraseArchive) {
      // Physical UART only: radio controls cannot reach this dispatcher.
      // Pause acquisition before closing files or deleting the archive. Stay
      // paused even on failure so a reset cannot be undone by a queued command.
      if (!storage_ready) {
        opensensor::console::printf(
            "PARQUET ERASE_ARCHIVE ok=0 reason=no-storage\n");
        continue;
      }
      // Card roots only. The flash fallback root is not erased, its files
      // stay for the next boot's copy back (decision record 0004).
      copy_back::cancel("erase");
      archive_reset = true;
      archive_erase = ArchiveErase::Running;
      archive_session.close();
      writer_state->crc_cache.clear();
      std::uint32_t files_removed = 0, directories_removed = 0;
      bool erased;
      {
        BusLock lock;
        bool closed = true;
        for (auto *target :
             {&writer_state->telemetry, writer_state->benchmark}) {
          if (target && target->file) {
            closed &= std::fclose(target->file) == 0;
            target->file = nullptr;
          }
        }
        // Only the configured archive roots. The benchmark root is not
        // archive data and stays untouched. Every visited entry stamps the
        // heartbeat, so a large archive is not mistaken for a stall.
        opensensor::logger::detail::ArchiveResetIo io;
        io.progress = stamp_heartbeat;
        erased =
            closed &&
            opensensor::logger::detail::erase_archive(
                kDirectory, kDirectory, config.legacy_directory, files_removed,
                directories_removed, io) &&
            (!config.legacy_directory ||
             opensensor::logger::detail::erase_archive(
                 config.legacy_directory, kDirectory, config.legacy_directory,
                 files_removed, directories_removed, io));
      }
      count = 0;
      buffered = open_rows = open_groups = 0;
      storage_ok = false;
      worker_failed = !erased;
      archive_erase = erased ? ArchiveErase::Erased : ArchiveErase::Failed;
      xQueueReset(samples);
      xQueueReset(commands);
      // The reset dropped any marker, so wipe the slots it stood for.
      serial_secret.release();
      control_secret.release();
      parked.waiting = false;
      parked.secret = false;
      wipe_bytes(parked.request);
      if (erased) {
        partials_seen = partials_quarantined = 0;
        quarantine_bytes = 0;
        unlisted_files = false;
      } else
        ++errors;
      opensensor::console::printf(
          "PARQUET ERASE_ARCHIVE ok=%u files=%lu "
          "directories=%lu reboot_required=1\n",
          erased ? 1U : 0U, static_cast<unsigned long>(files_removed),
          static_cast<unsigned long>(directories_removed));
      publish_status();
      for (;;) {
        stamp_heartbeat();
        vTaskDelay(pdMS_TO_TICKS(1000));
      }
    } else if (std::strcmp(command.text, "parquet owner-pin") == 0) {
      // Physical serial only. Bypass oslog so the PIN never enters LOG_TAIL.
      // Control requests use a separate opcode dispatcher above and cannot
      // reach this command. No PIN is printed at boot. It stays open in
      // fixed mode, the way a headless owner learns the PIN the destructive
      // commands ask for (#171, security-hardening.md).
      const auto pair = ::config::pair_mode();
      if (pair == ::config::PairMode::Fixed) {
        auto pin = ::config::owner_pin();
        opensensor::console::printf("OS OWNER_PIN %06lu\n",
                                    static_cast<unsigned long>(pin));
        wipe_bytes(pin);
      } else
        opensensor::console::printf(
            "OS OWNER_PIN ERROR mode=%s reason=use-pairing-display\n",
            ::config::pair_name(pair));
    } else if (std::strcmp(command.text, "parquet wifi-profile") == 0) {
#if CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE
      // Credential-bearing output never passes through the log ring.
      char profile[256];
      auto settings = ::config::get();
      const auto length =
          format_wifi_profile(settings, profile, sizeof(profile));
      wipe_bytes(settings);
      if (length)
        opensensor::console::write(
            reinterpret_cast<const std::uint8_t *>(profile), length);
      else
        oslog.println("OS WIFI_PROFILE ERROR reason=capacity");
      wipe_bytes(profile);
#else
      // The PSK readback is off in every shipped image (#171).
      oslog.println("OS WIFI_PROFILE ERROR reason=disabled");
#endif
    } else if (std::strcmp(command.text, "parquet status") == 0) {
      // The deployment id the next footer writes: the open file's snapshot,
      // else the first buffered row's, else the live owner setting.
      const auto live = ::config::deployment_id();
      const OutputFile &current = writer_state->telemetry;
      const char *deployment = footer::next_deployment(
          current.open() ? current.deployment.text.data() : nullptr,
          count ? writer_state->rows[0].deployment.text.data() : nullptr,
          live.text.data());
      oslog.printf(
          "PARQUET STATUS buffered=%u open_rows=%lu "
          "open_groups=%lu finalized=%lu "
          "dropped=%lu errors=%lu queue_peak=%lu failed=%s sd_state=%s "
          "sd_free_kib=%llu thing=%s "
          "codec=%s schema=%s config=%s deployment=%s "
          "calibration=%s\n",
          unsigned(count), static_cast<unsigned long>(open_rows.load()),
          static_cast<unsigned long>(open_groups.load()),
          static_cast<unsigned long>(finalized.load()),
          static_cast<unsigned long>(dropped.load()),
          static_cast<unsigned long>(errors.load()),
          static_cast<unsigned long>(queue_peak.load()),
          worker_failed.load() ? "true" : "false",
          storage::state_name(governor.state()),
          static_cast<unsigned long long>(governor.free_bytes() / 1024),
          thing_text, codec_name(selected_codec), config.schema_name,
          config.configuration_id, footer::deployment_id(config, deployment),
          config.calibration_id);
    } else if (std::strcmp(command.text, "parquet schema") == 0) {
      oslog.printf("PARQUET SCHEMA BEGIN schema=%s columns=%u sha256=%s "
                   "desc=%s desc_bytes=%u\n",
                   config.schema_name, unsigned(field_count),
                   config.dictionary_sha256, config.descriptor_sha256,
                   unsigned(config.descriptor_bytes));
      for (std::size_t i = 0; i < field_count; ++i) {
        const auto &field = config.fields[i];
        oslog.printf("PARQUET FIELD name=%s type=%u procedure=%s unit=%s "
                     "validity=%s property=%s\n",
                     field.name, unsigned(field.type), field.procedure,
                     field.unit, field.validity, field.property_uri);
        vTaskDelay(pdMS_TO_TICKS(1) > 0 ? pdMS_TO_TICKS(1) : 1);
      }
      oslog.println("PARQUET SCHEMA END");
    } else if (std::strcmp(command.text, "parquet codec-test") == 0) {
      // Diagnostic copies only spend space a Ready card does not need.
      if (!count || !storage_writable(count, storage_ready) ||
          governor.state() != storage::State::Ready) {
        oslog.printf("PARQUET ERROR operation=codec-test reason=%s\n",
                     count ? storage::state_name(governor.state()) : "empty");
      } else if (!alloc_benchmark()) {
        ++errors;
        oslog.printf("PARQUET ERROR operation=allocate mem=psram bytes=%u "
                     "purpose=codec-test\n",
                     unsigned(sizeof(OutputFile) + kStagingBytes));
      } else {
        const auto previous = governor.state();
        const bool ok = write_benchmark(count, Codec::Uncompressed) &&
                        write_benchmark(count, Codec::Lz4Raw);
        free_benchmark();
        // A failed diagnostic copy does not pause telemetry; the next
        // telemetry write is the card test.
        std::uint64_t free_bytes = 0;
        if (measure_free(free_bytes))
          governor.observe_free(free_bytes, uptime_seconds());
        publish_storage(previous);
        // Keep the original batch for normal telemetry rotation. Benchmark
        // copies live under the bench root, outside the synced archive.
        if (ok)
          oslog.printf(
              "PARQUET BENCH END rows=%u retained_for_telemetry=true\n",
              unsigned(count));
      }
    } else if (std::strcmp(command.text, "parquet codec none") == 0 ||
               std::strcmp(command.text, "parquet codec lz4") == 0) {
      // A file holds one codec: finish the open one before switching.
      if ((count || writer_state->telemetry.open()) &&
          (!commit_writable(count, storage_ready) ||
           !governed_commit(count, true))) {
        oslog.printf("PARQUET ERROR operation=codec reason=storage-%s\n",
                     storage::state_name(governor.state()));
        continue;
      }
      const Codec requested =
          command.text[14] == 'l' ? Codec::Lz4Raw : Codec::Uncompressed;
      const auto saved = codec_store::select(selected_codec, requested);
      if (!saved)
        oslog.printf("PARQUET ERROR operation=codec-store reason=%s\n",
                     codec_store::error_name(saved.error()));
      oslog.printf("PARQUET CONFIG codec=%s persistent=%s\n",
                   codec_name(selected_codec), saved ? "true" : "false");
    } else if (std::strcmp(command.text, "parquet flush") == 0) {
      flush_batch(count, storage_ready);
#if CONFIG_OS_LOGGER_BENCH_STALL
    } else if (bench::is_stall_command(command.text)) {
      bench_stall(command.text);
#endif
    } else if (std::strncmp(command.text, "parquet time ", 13) == 0) {
      char *end = nullptr;
      const auto seconds = std::strtoll(command.text + 13, &end, 10);
      const auto mono = command.received_mono_us;
      std::int64_t skew_ns = 0;
      std::int32_t previous = kClockNone;
      if (!end || *end ||
          !set_clock(seconds, mono, kClockHost, &skew_ns, &previous)) {
        oslog.println("PARQUET ERROR operation=time reason=invalid-epoch");
        continue;
      }
      report_host_clock("serial", seconds, mono, previous, skew_ns);
      publish_status();
    } else if (listjob::serial_walks_archive(command.text) &&
               archive_session.listing()) {
      // A second walk would need a second set of directory handles.
      oslog.println("PARQUET ERROR operation=list reason=busy-list");
    } else if (std::strcmp(command.text, "parquet list") == 0)
      list_files();
    else if (std::strncmp(command.text, "parquet get ", 12) == 0)
      send_file(command.text + 12);
    else
      oslog.println("PARQUET ERROR operation=command reason=unknown-command");
  }
}

// Main loop only, written by report_battery().
power::Tracker power_tracker;

// ---- Hold queue (decision record 0005). Rows taken before the first UTC
// anchor of the boot wait in one PSRAM block and are dated, in capture order,
// when it arrives. Main task only, except the two atomics STATUS and
// notices() read. A reset drops the block, so no undated row is ever stored.
// The file labels of a held row, all a hold slot keeps (#260).
struct HeldLabels {
  ::config::LocationSettings location{};
  ::config::DeploymentId deployment{};
  static HeldLabels of(const Sample &row) {
    return {.location = row.location, .deployment = row.deployment};
  }
  [[nodiscard]] bool same(const Sample &row) const {
    return same_file_labels(*this, row);
  }
  void apply(Sample &row) const {
    row.location = location;
    row.deployment = deployment;
  }
};
// A Sample is a Row plus its labels and nothing else. A new label member of
// LocationSample must join HeldLabels, or a held row would lose it.
static_assert(sizeof(Sample) == sizeof(Row) + sizeof(HeldLabels));
struct HoldBlock {
  hold::Ring<Sample, HeldLabels> ring;
  Sample scratch{}; // the drain's row, here so it costs no main task stack
  std::uint32_t drained = 0;
};
HoldBlock *held = nullptr;

// The five clock fields of a row from one anchor, or the unanchored values
// when generation is 0. Shared by collect() and the drain, so a held row is
// dated exactly as a row taken after the anchor.
void stamp_clock(Row &row, std::int32_t generation, std::int32_t source,
                 std::int64_t mono_anchor, std::int64_t utc_anchor) {
  integer(row, "clock_status", generation ? source : kClockNone);
  integer(row, "clock_epoch", generation);
  if (!generation)
    return;
  counter(row, "event_time_utc_us",
          opensensor::utc::estimate_us(row.data[monotonic_field], mono_anchor,
                                       utc_anchor));
  counter(row, "clock_anchor_mono_us", mono_anchor);
  counter(row, "clock_anchor_utc_us", opensensor::utc::ns_to_us(utc_anchor));
}

// Called by begin() when the RTC did not date the boot. The block is the
// smaller of CONFIG_OS_LOGGER_HOLD_HOURS and CONFIG_OS_LOGGER_HOLD_MAX_KIB,
// halved down to one hour when PSRAM is short. Without it, rows taken before
// the anchor drop and count in rows_dropped.
void begin_hold() {
  std::array<telemetry::PhysicalType, telemetry::kMaxColumns> types{};
  for (std::size_t i = 0; i < field_count; ++i)
    types[i] = config.fields[i].type;
  const auto layout = hold::layout(std::span(types).first(field_count));
  std::size_t rows = hold::capacity(
      layout, CONFIG_OS_LOGGER_HOLD_HOURS, config.sample_interval_ms,
      std::size_t{CONFIG_OS_LOGGER_HOLD_MAX_KIB} * 1024U);
  const std::size_t floor_rows =
      hold::capacity(layout, 1, config.sample_interval_ms, SIZE_MAX);
  void *block = nullptr;
  while (rows && !block) {
    block = heap_caps_aligned_calloc(
        alignof(HoldBlock), 1, sizeof(HoldBlock) + rows * layout.record_bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!block)
      rows = rows > floor_rows ? std::max(rows / 2, floor_rows) : 0;
  }
  if (!block) {
    oslog.println("PARQUET ERROR operation=allocate mem=psram purpose=hold "
                  "rows=0 held=dropped");
    return;
  }
  auto *storage = static_cast<std::byte *>(block) + sizeof(HoldBlock);
  held = new (block) HoldBlock{
      .ring = {layout,
               std::span<std::byte>(storage, rows * layout.record_bytes)}};
  oslog.printf("PARQUET HOLD state=ready rows=%u row_bytes=%u bytes=%u "
               "hours=%u\n",
               unsigned(rows), unsigned(layout.record_bytes),
               unsigned(rows * layout.record_bytes),
               unsigned(CONFIG_OS_LOGGER_HOLD_HOURS));
}

// Main task, every poll. Once the boot has an anchor, dates the held rows in
// order and hands them to the worker until its queue is full. A row leaves the
// ring only after the worker queue took it. An empty ring frees the block,
// since the anchor never goes away within a boot.
void drain_hold() {
  if (!held)
    return;
  hold::Anchor first;
  portENTER_CRITICAL(&clock_mutex);
  first = first_anchor;
  portEXIT_CRITICAL(&clock_mutex);
  if (!first.generation)
    return;
  // Held rows wait while no root can take them, rather than reaching the
  // worker only to drop there, and through a battery pause (#167).
  if (!rows_writable.load() || battery_paused.load())
    return;
  auto &ring = held->ring;
  Sample &row = held->scratch;
  while (ring.front(row)) {
    // A row from before the first anchor has epoch 0 and takes that anchor.
    // A row held behind it after the anchor keeps its stamp from capture.
    if (row.data[clock_epoch] == 0)
      stamp_clock(row, first.generation, first.source, first.mono_us,
                  first.utc_ns);
    if (!rows_writable.load() || battery_paused.load() ||
        !work::enqueue(samples, &row, worker_wakeup))
      break;
    ring.pop();
    ++held->drained;
  }
  held_rows = static_cast<std::uint32_t>(ring.size());
  if (ring.size())
    return;
  oslog.printf("PARQUET HOLD state=drained rows=%lu dropped=%lu epoch=%ld\n",
               static_cast<unsigned long>(held->drained),
               static_cast<unsigned long>(ring.dropped()),
               static_cast<long>(first.generation));
  held->~HoldBlock();
  heap_caps_free(held);
  held = nullptr;
  hold_dropping = false;
}

void collect(std::int64_t now, std::int64_t scheduled) {
  Sample row{};
  const auto labels = ::config::sample_labels();
  row.location = labels.location;
  row.deployment = labels.deployment;
  if (hooks.collect)
    hooks.collect(row, now, scheduled, hooks.context);
  if (sensor_check == selftest::Check::Pending && sensor_field < field_count &&
      row.valid[sensor_field])
    sensor_check = selftest::Check::Pass;
  const std::array<std::size_t, 4> location_fields = {
      field_index("h3_cell_id"), field_index("h3_resolution"),
      field_index("location_source"), geometry_field};
  if (std::all_of(location_fields.begin(), location_fields.end(),
                  [](std::size_t index) { return index < field_count; })) {
    // The GNSS cell labels this row only. It never enters row.location, so a
    // moving Thing does not split files when its cell changes. The phone cell
    // (#140) is in row.location, labels moving rows only and never splits.
    std::optional<opensensor::gnss::Fix> fix;
    if (opensensor::gnss::Fix latest{};
        hooks.gnss_fix && hooks.gnss_fix(latest, hooks.context))
      fix = latest;
    const auto chosen =
        opensensor::gnss::select_location(row.location, fix, now);
    apply_cell(row, chosen.cell, chosen.source, location_fields);
  }
  integer(row, "schema_version", config.schema_version);
  counter(row, "device_id", device);
  counter(row, "boot_id_hi", boot_hi);
  counter(row, "boot_id_lo", boot_lo);
  counter(row, "sequence", sample_sequence++);
  counter(row, "monotonic_us", now);
  counter(row, "scheduled_us", scheduled);
  counter(row, "sample_jitter_us", now - scheduled);
  std::int64_t utc_anchor, mono_anchor;
  std::int32_t generation, source;
  portENTER_CRITICAL(&clock_mutex);
  utc_anchor = anchor_utc_ns;
  mono_anchor = anchor_mono_us;
  generation = clock_generation;
  source = clock_source;
  portEXIT_CRITICAL(&clock_mutex);
  // Decision record 0005. Nothing is stored before setup. Before the first
  // anchor, and while earlier rows still wait, a row joins the hold queue
  // undated and the drain dates it.
  // The setup check reads the same location as the row's labels, so a change
  // between the two cannot store a row with the old ones.
  const auto admit =
      hold::admit(!::config::setup_pending(labels.location, labels.setup),
                  generation != 0, held_rows.load() != 0);
  const bool hold_row = admit == hold::Admit::Hold;
  // Stamped even when held behind earlier rows, so LIVE keeps its UTC. The
  // drain keeps that stamp, only rows from before the first anchor take it.
  stamp_clock(row, generation, source, mono_anchor, utc_anchor);
  counter(row, "heap_free_bytes", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  counter(row, "heap_min_free_bytes",
          heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  counter(row, "psram_free_bytes", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  if (total_kib.load()) { // also set by a later remount
    counter(row, "sd_total_bytes", std::int64_t(total_kib.load()) * 1024);
    counter(row, "sd_used_bytes", std::int64_t(used_kib.load()) * 1024);
  }
  counter(row, "rows_dropped", dropped.load());
  counter(row, "sample_deadlines_missed", missed_deadlines.load());
  counter(row, "storage_errors", errors.load());
  counter(row, "files_finalized", finalized.load());
  counter(row, "last_write_us", write_us.load());
  counter(row, "last_sync_us", sync_us.load());
  integer(row, "queue_high_water", queue_peak.load());
  counter(row, "collection_completed_mono_us", esp_timer_get_time());
  const char *fate = "stored";
  // A battery pause stores nothing and holds nothing (#167). The collect
  // hook reported the battery just above, so the pausing row is skipped too.
  // LIVE, STATUS and this line go on.
  if (battery_paused.load()) {
    fate = "battery";
  } else if (admit == hold::Admit::Skip) {
    fate = "setup";
  } else if (hold_row && held) {
    auto &ring = held->ring;
    const auto before = ring.dropped();
    ring.push(row);
    dropped += ring.dropped() - before;
    held_rows = static_cast<std::uint32_t>(ring.size());
    hold_dropping = ring.dropped() != 0;
    fate = "held";
  } else if (hold_row || !work::enqueue(samples, &row, worker_wakeup)) {
    ++dropped;
    fate = "dropped";
  }
  const auto depth =
      static_cast<std::uint32_t>(uxQueueMessagesWaiting(samples));
  if (depth > queue_peak.load())
    queue_peak = depth;
  publish_live(row, now);
  publish_status();
  oslog.printf("PARQUET ROW sequence=%lld monotonic_us=%lld jitter_us=%lld "
               "buffered=%lu dropped=%lu state=%s held=%lu\n",
               static_cast<long long>(row.data[sequence]),
               static_cast<long long>(now),
               static_cast<long long>(now - scheduled),
               static_cast<unsigned long>(buffered.load()),
               static_cast<unsigned long>(dropped.load()), fate,
               static_cast<unsigned long>(held_rows.load()));
}
// Hourly, and once a minute after begin: stack high water marks (bytes left)
// for every app task and the heap minimums, so stacks are sized from
// measurements. Called on the board task, which reports itself by name.
// `parquet mem` on the serial console forces a report without moving the
// schedule. tools/stack_budget.py gives the static counterpart (issue #37).
void report_runtime(std::int64_t now, bool force = false) {
  static std::int64_t next_report_us = 0;
  if (!next_report_us)
    next_report_us = now + 60LL * 1000000LL;
  if (!force) {
    if (now < next_report_us)
      return;
    next_report_us = now + 3600LL * 1000000LL;
  }
  const auto stack_free = [](const char *name) {
    TaskHandle_t task = xTaskGetHandle(name);
    return task ? long(uxTaskGetStackHighWaterMark(task)) : -1L;
  };
  oslog.printf(
      "DIAG tasks %s=%u parquet-sd=%ld os-lan=%ld os_ble_error=%ld "
      "nimble_host=%ld tcpip=%ld uptime_s=%lld esp_timer=%ld sys_evt=%ld "
      "os-upload=%ld\n",
      pcTaskGetName(nullptr), unsigned(uxTaskGetStackHighWaterMark(nullptr)),
      worker_task ? long(uxTaskGetStackHighWaterMark(worker_task)) : -1L,
      stack_free("os-lan"), stack_free("os_ble_error"),
      stack_free("nimble_host"), stack_free("tcpip"),
      static_cast<long long>(now / 1000000), stack_free("esp_timer"),
      stack_free("sys_evt"), upload_port::stack_free());
  constexpr auto kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr auto kDma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
  // dma_min adds the minimum of each heap region, so it never reads above the
  // real low, see README.md. Nothing may hook the allocations of other tasks
  // to get closer (#297).
  oslog.printf(
      "DIAG heap internal_free=%lu internal_min=%lu internal_largest=%lu "
      "dma_free=%lu dma_min=%lu dma_largest=%lu psram_free=%lu "
      "psram_min=%lu psram_largest=%lu\n",
      static_cast<unsigned long>(heap_caps_get_free_size(kInternal)),
      static_cast<unsigned long>(heap_caps_get_minimum_free_size(kInternal)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(kInternal)),
      static_cast<unsigned long>(heap_caps_get_free_size(kDma)),
      static_cast<unsigned long>(heap_caps_get_minimum_free_size(kDma)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(kDma)),
      static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
      static_cast<unsigned long>(
          heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)),
      static_cast<unsigned long>(
          heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
}

// Once per boot. Marks the running app valid only on a healthy verdict.
void service_self_test(std::int64_t now) {
  if (self_test_done)
    return;
  const selftest::Inputs inputs{.sd = storage_ok.load()
                                          ? selftest::Check::Pass
                                          : selftest::Check::Pending,
                                .sensor = sensor_check,
                                .radio = radio_check,
                                .elapsed_ms = (now - self_test_start_us) / 1000,
                                .deadline_ms = config.self_test_deadline_ms};
  const auto outcome = selftest::decide(inputs);
  if (outcome.verdict == selftest::Verdict::Pending)
    return;
  self_test_done = true;
  const auto state = ossync::ota::running_state();
  const auto mark = ossync::ota::confirm_running_app(outcome.verdict, state);
  char line[selftest::kLineBytes];
  if (selftest::format_line(inputs, outcome, state, mark, line))
    oslog.print(line);
}
} // namespace

// The storage worker state copy back reads and moves, os_logger_copy_back.h.
// The storage worker task alone calls these.
namespace copy_back::worker {
const char *flash_root() { return oslogger::flash_root; }
bool flash_mounted() { return oslogger::flash_ready; }
const char *card_root() { return kDirectory; }
bool may_copy(bool storage_ready) {
  return flash_ready && flash_holds_files && storage_ready &&
         storage_ok.load() && governor.state() == storage::State::Ready &&
         !archive_session.listing() && !emergency_close.active() &&
         !emergency_close.preempt(uptime_ms()) && !battery_paused.load();
}
void flash_empty() { flash_holds_files = false; }
void count_error() { ++errors; }
bool reserve_copy_count() {
  if (copy_count.reserve(copy_count_store))
    return true;
  log_copy_count_error();
  return false;
}
void file_moved(bool copied) {
  if (copied)
    card_writes = archive_target::CardWrites::Passed;
  copy_count.copied();
  mount_epoch = list_since::next_epoch(mount_epoch.load());
}
void measure_after_move(bool copied, std::int64_t now) {
  measure_flash();
  // A failed answer leaves Ready like a failed commit, and the next pass
  // waits for the probe.
  if (copied) {
    const auto previous = governor.state();
    std::uint64_t free_bytes = 0;
    if (measure_free(free_bytes))
      governor.observe_free(free_bytes, now);
    else
      governor.write_failed(now);
    publish_storage(previous);
  }
}
void copy_failed(flash_copy::Failure failure, int error, std::int64_t now) {
  if (archive_target::copy_fails_card(
          card_writes, flash_copy::card_write_failure(failure, error))) {
    const auto previous = governor.state();
    card_writes = archive_target::CardWrites::Failed;
    card_failed_at = now;
    governor.write_failed(now);
    publish_storage(previous);
  }
}
std::int64_t uptime_seconds() { return oslogger::uptime_seconds(); }
void stamp_heartbeat() { oslogger::stamp_heartbeat(); }
bool make_directories(const char *path) {
  return oslogger::make_directories(path);
}
} // namespace copy_back::worker

std::size_t field_index(const char *name) {
  if (!name)
    return field_count;
  for (std::size_t i = 0; i < field_count; ++i)
    if (std::strcmp(config.fields[i].name, name) == 0)
      return i;
  return field_count;
}
void integer(Row &row, const char *name, std::int32_t value) {
  const auto index = field_index(name);
  if (index < field_count &&
      config.fields[index].type == telemetry::PhysicalType::Int32)
    row.integer(index, value);
}
void counter(Row &row, const char *name, std::int64_t value) {
  const auto index = field_index(name);
  if (index < field_count &&
      config.fields[index].type == telemetry::PhysicalType::Int64)
    row.counter(index, value);
}
void number(Row &row, const char *name, float value) {
  const auto index = field_index(name);
  if (index < field_count &&
      config.fields[index].type == telemetry::PhysicalType::Float)
    row.number(index, value);
}

void lock_bus() {
  if (hooks.lock_bus)
    hooks.lock_bus(hooks.context);
  else if (spi_mutex)
    xSemaphoreTake(spi_mutex, portMAX_DELAY);
}
void unlock_bus() {
  if (hooks.unlock_bus)
    hooks.unlock_bus(hooks.context);
  else if (spi_mutex)
    xSemaphoreGive(spi_mutex);
}

using opensensor::logger::roots::path_within;

// True when the optional flash fallback root is unset, or an absolute path of
// at most 31 bytes that neither holds nor sits below the card archive, the
// codec-test root or the legacy root (os_logger_roots.h).
bool fallback_root_valid(const Config &configuration) {
  return opensensor::logger::roots::fallback_valid(
      {.output = configuration.output_directory,
       .benchmark = configuration.benchmark_directory,
       .legacy = configuration.legacy_directory,
       .fallback = configuration.fallback_directory});
}

// True for a SHA-256 digest as 64 lowercase hex characters.
bool sha256_hex(const char *text) {
  return text && std::strlen(text) == 64 &&
         std::ranges::all_of(std::string_view{text}, [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

#if CONFIG_OS_LOGGER_WORKER_WDT
// Watchdog state shared by begin(), poll() and the supervisor timer. The
// supervisor state belongs to start_worker_watchdog() until the timer starts
// and to the timer after that.
std::atomic<bool> wdt_armed{false};
std::atomic<bool> wdt_cleared{false};
std::atomic<bool> wdt_recovered{false};
// The guard's count as the supervisor last left it. The guard itself belongs
// to the supervisor timer, so poll() reads this copy instead.
std::atomic<std::uint32_t> wdt_consecutive{0};
watchdog::Supervisor wdt_supervisor;

// The task watchdog has one global config shared with the idle tasks and any
// other user. A trip switches only its panic flag, and a recovery puts back
// the config the IDF started with.
esp_task_wdt_config_t task_wdt_config(bool panic) {
  std::uint32_t idle_core_mask = 0;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
  idle_core_mask |= 1U;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
  idle_core_mask |= 2U;
#endif
  return {CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000U, idle_core_mask, panic};
}
#ifdef CONFIG_ESP_TASK_WDT_PANIC
constexpr bool kTaskWdtPanic = true;
#else
constexpr bool kTaskWdtPanic = false;
#endif

// The worker's task watchdog user, as watchdog::apply() and the start steps
// in os_logger_watchdog_apply.h use it.
struct IdfTaskWdt {
  bool add_user() {
    esp_task_wdt_user_handle_t user = nullptr;
    if (esp_task_wdt_add_user("parquet-sd", &user) != ESP_OK)
      return false;
    worker_wdt = user;
    return true;
  }
  bool reset_user() {
    return esp_task_wdt_reset_user(worker_wdt.load()) == ESP_OK;
  }
  bool reconfigure(bool panic) {
    const auto config = task_wdt_config(panic);
    return esp_task_wdt_reconfigure(&config) == ESP_OK;
  }
  // Unregisters the user so nothing is left armed without a feeder. A worker
  // stamp racing this sees a cleared handle or one the IDF no longer lists.
  void delete_user() {
    if (auto *user = worker_wdt.exchange(nullptr))
      esp_task_wdt_delete_user(user);
  }
};

void supervise_worker(void *);

struct IdfSupervisorTimer {
  esp_timer_handle_t handle = nullptr;
  bool create() {
    static const esp_timer_create_args_t args{supervise_worker, nullptr,
                                              ESP_TIMER_TASK, "os-wdt", true};
    return esp_timer_create(&args, &handle) == ESP_OK;
  }
  bool start() {
    return esp_timer_start_periodic(handle, 1000000ULL) == ESP_OK;
  }
  void destroy() {
    esp_timer_delete(handle);
    handle = nullptr;
  }
};

// Runs every second in the esp_timer task. The task watchdog has one global
// period (CONFIG_ESP_TASK_WDT_TIMEOUT_S) shared with the idle tasks, so this
// feeds the worker's user on its behalf while the heartbeat is younger than
// the logger timeout. Long single SD calls between stamps are therefore safe.
// Once the heartbeat expires it stops feeding, records the pending stall in
// RTC memory and switches the task watchdog to panic, so the next period
// names "parquet-sd" and resets with a core dump. A worker that moves again
// first is recovered. The pending stall is withdrawn and the original config
// comes back, so a later stall trips again. watchdog::supervise() decides and
// watchdog::tick() applies it.
void supervise_worker(void *) {
  IdfTaskWdt twdt;
  const auto result = watchdog::tick(
      wdt_supervisor, stall_guard, twdt, esp_timer_get_time(),
      worker_heartbeat_us.load(), CONFIG_OS_LOGGER_WORKER_WDT_TIMEOUT_S,
      CONFIG_OS_LOGGER_WORKER_WDT_HEALTHY_S, kTaskWdtPanic);
  wdt_consecutive = stall_guard.consecutive;
  if (result.cleared)
    wdt_cleared = true;
  if (result.recovered)
    wdt_recovered = true;
  wdt_armed = wdt_supervisor.armed;
}

const char *watchdog_mode_name() { return wdt_armed.load() ? "armed" : "warn"; }

void start_worker_watchdog() {
  IdfTaskWdt twdt;
  IdfSupervisorTimer timer;
  auto boot = watchdog::prepare(wdt_supervisor, stall_guard, twdt, timer,
                                esp_reset_reason() == ESP_RST_TASK_WDT,
                                esp_timer_get_time());
  // Published before the timer runs. After launch() the guard belongs to it.
  const std::uint32_t consecutive = stall_guard.consecutive;
  wdt_consecutive = consecutive;
  wdt_armed = boot.armed;
  if (boot.stall_reset)
    oslog.printf("PARQUET ERROR operation=worker-watchdog-reset "
                 "consecutive=%lu\n",
                 static_cast<unsigned long>(consecutive));
  watchdog::launch(boot, wdt_supervisor, twdt, timer);
  if (!boot.supervised)
    wdt_armed = false;
  oslog.printf("PARQUET WATCHDOG mode=%s timeout_s=%u consecutive=%lu "
               "max_consecutive=%lu healthy_s=%u supervised=%u\n",
               boot.armed ? "armed" : "warn",
               unsigned(CONFIG_OS_LOGGER_WORKER_WDT_TIMEOUT_S),
               static_cast<unsigned long>(consecutive),
               static_cast<unsigned long>(watchdog::kMaxConsecutive),
               unsigned(CONFIG_OS_LOGGER_WORKER_WDT_HEALTHY_S),
               boot.supervised ? 1U : 0U);
}
#else
const char *watchdog_mode_name() { return "off"; }
#endif

// Sets up the optional STAC sidecar (#142). A failure here prints one line
// and leaves the sidecar off. It never stops logging.
void begin_stac() {
  if (!config.stac_columns || config.stac_column_count == 0)
    return;
  const stac::Accumulator::Layout layout{
      .columns = {config.stac_columns, config.stac_column_count},
      .time_field = event_time_utc_us,
      .cell_field = field_index("h3_cell_id"),
      .sequence_field = sequence,
      .field_count = field_count,
  };
  if (config.stac_column_count > stac::kMaxColumns ||
      layout.cell_field >= field_count) {
    oslog.println("PARQUET ERROR operation=stac-config reason=bad-layout "
                  "sidecar=false");
    return;
  }
  void *memory = heap_caps_calloc(1, sizeof(StacState),
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!memory) {
    oslog.printf("PARQUET ERROR operation=allocate mem=psram bytes=%u "
                 "purpose=stac-item sidecar=false\n",
                 unsigned(sizeof(StacState)));
    return;
  }
  auto *state = static_cast<StacState *>(memory);
  new (state) StacState{};
  const auto configured = state->accumulator.configure(layout);
  if (!configured) {
    oslog.printf("PARQUET ERROR operation=stac-config reason=%s "
                 "sidecar=false\n",
                 stac::item_error_name(configured.error()));
    state->~StacState();
    heap_caps_free(memory);
    return;
  }
  stac_state = state;
  oslog.printf("PARQUET STAC sidecar=true columns=%u psram_bytes=%u\n",
               unsigned(config.stac_column_count), unsigned(sizeof(StacState)));
}

bool begin(const Config &configuration, const Hooks &board_hooks,
           bool sd_mounted) {
  if (writer_state || accepting || !configuration.fields ||
      configuration.column_count == 0 ||
      configuration.column_count > telemetry::kMaxColumns ||
      bool(board_hooks.lock_bus) != bool(board_hooks.unlock_bus) ||
      ((sd_mounted || board_hooks.storage_remount) &&
       (!board_hooks.storage_total_bytes || !board_hooks.storage_used_bytes ||
        !board_hooks.storage_free_bytes)))
    return false;
  config = configuration;
  hooks = board_hooks;
  field_count = config.column_count;
  if (!config.schema_name || !config.firmware || !config.dictionary_version ||
      !config.dictionary_uri || !config.dictionary_sha256 ||
      !config.configuration_id || !config.configuration ||
      !config.time_semantics || !config.board || !config.output_directory ||
      config.output_directory[0] != '/' ||
      std::strlen(config.output_directory) > 31 ||
      !config.benchmark_directory || config.benchmark_directory[0] != '/' ||
      std::strlen(config.benchmark_directory) > 31 ||
      path_within(config.benchmark_directory, config.output_directory) ||
      path_within(config.output_directory, config.benchmark_directory) ||
      !fallback_root_valid(config) ||
      !cadence::valid_sample_interval(config.sample_interval_ms) ||
      !config.deployment_id || !config.deployment_id[0] ||
      !config.calibration_id || !config.calibration_id[0] ||
      !ble::wire::valid_name_prefix(config.ble_name_prefix) ||
      !config.descriptor || config.descriptor_bytes == 0 ||
      std::strlen(config.descriptor) != config.descriptor_bytes ||
      !sha256_hex(config.descriptor_sha256) || !config.template_href ||
      !config.template_href[0])
    return false;
  if (const auto footer_config = footer::check_config(config); !footer_config) {
    oslog.printf("PARQUET ERROR operation=footer-config reason=%s "
                 "logging=false\n",
                 footer::error_name(footer_config.error()));
    return false;
  }
  control_replies.descriptor = {config.descriptor, config.descriptor_bytes};
  control_replies.gnss_cell = hooks.gnss_fix ? gnss_readback : nullptr;
  sample_us = cadence::period_us(config.sample_interval_ms);
  for (std::size_t i = 0; i < field_count; ++i) {
    const auto &field = config.fields[i];
    if (!field.name || !field.unit || !field.procedure || !field.validity ||
        !field.property_uri)
      return false;
    for (std::size_t j = 0; j < i; ++j)
      if (std::strcmp(field.name, config.fields[j].name) == 0)
        return false;
  }
  if (!valid_live_keys(config.fields, field_count))
    return false;
  sequence = field_index("sequence");
  event_time_utc_us = field_index("event_time_utc_us");
  clock_epoch = field_index("clock_epoch");
  const auto monotonic = field_index("monotonic_us");
  if (sequence == field_count || event_time_utc_us == field_count ||
      clock_epoch == field_count || monotonic == field_count ||
      config.fields[sequence].type != telemetry::PhysicalType::Int64 ||
      config.fields[event_time_utc_us].type != telemetry::PhysicalType::Int64 ||
      config.fields[monotonic].type != telemetry::PhysicalType::Int64 ||
      config.fields[clock_epoch].type != telemetry::PhysicalType::Int32)
    return false;
  monotonic_field = monotonic;
  if (config.self_test_field) {
    sensor_field = field_index(config.self_test_field);
    sensor_check = sensor_field < field_count ? selftest::Check::Pending
                                              : selftest::Check::Fail;
  } else {
    sensor_field = field_count;
    sensor_check = selftest::Check::Pass;
  }
  self_test_start_us = esp_timer_get_time();
  // A chip reset keeps the PIN failure count, so a lockout starts again in
  // full (#171).
  pin_gate_state.emplace(pin_retained, self_test_start_us);
  // Location columns are optional, but present ones must have the shape
  // apply_cell writes, and a GEOMETRY column needs the location fields.
  geometry_field = field_index("geometry");
  {
    const auto cell = field_index("h3_cell_id");
    const auto resolution = field_index("h3_resolution");
    const auto source = field_index("location_source");
    const bool any = cell < field_count || resolution < field_count ||
                     source < field_count || geometry_field < field_count;
    const auto is = [](std::size_t index, PhysicalType type,
                       LogicalType logical) {
      return index < field_count && config.fields[index].type == type &&
             logical_for(type, config.fields[index].unit) == logical;
    };
    if (any &&
        !(is(cell, PhysicalType::Int64, LogicalType::None) &&
          is(resolution, PhysicalType::Int32, LogicalType::None) &&
          is(source, PhysicalType::Int32, LogicalType::Uint8) &&
          is(geometry_field, PhysicalType::ByteArray, LogicalType::Geometry))) {
      oslog.println("PARQUET ERROR operation=location-fields logging=false");
      return false;
    }
  }
  kDirectory = config.output_directory;
  kBenchDirectory = config.benchmark_directory;
  flash_root = config.fallback_directory;
  mounted = sd_mounted;
  const auto identity = thing_identity();
  if (!identity) {
    const thing_id::Error &error = identity.error();
    oslog.printf(thing_id::kFaultLine, thing_id::stage_name(error.stage),
                 error.code);
    if (hooks.thing_id_fault)
      hooks.thing_id_fault(error, hooks.context);
    return false;
  }
  // A failed read never stops logging. It falls back to the default codec and
  // says why, and the stored value is left for the owner to replace.
  const auto boot_codec = codec_store::apply_boot(selected_codec);
  if (boot_codec.fallback)
    oslog.printf("PARQUET CODEC codec=%s source=default reason=%s\n",
                 codec_name(boot_codec.codec),
                 codec_store::error_name(*boot_codec.fallback));
  else
    oslog.printf("PARQUET CODEC codec=%s source=nvs\n",
                 codec_name(boot_codec.codec));
  // Rows, footers, INFO and the BLE name carry the salted id, never the
  // factory MAC (#172).
  if (const auto id = device_identity(); !id) {
    oslog.printf(device_id::kFaultLine, device_id::stage_name(id.error().stage),
                 id.error().code);
    return false;
  } else {
    device = *id;
  }
  device_id::format(device,
                    std::span<char, device_id::kTextBytes>{device_text});
  std::uint32_t random[4];
  esp_fill_random(random, sizeof(random));
  std::memcpy(&boot_hi, random, 8);
  std::memcpy(&boot_lo, random + 2, 8);
  std::snprintf(boot_text, sizeof(boot_text), "%016llx%016llx",
                static_cast<unsigned long long>(boot_hi),
                static_cast<unsigned long long>(boot_lo));
  spi_mutex = xSemaphoreCreateMutex();
  sync_config = config.sync ? *config.sync : ossync::ServiceConfig{};
  samples = xQueueCreate(sync_config.sample_queue_depth, sizeof(Sample));
  commands = xQueueCreate(sync_config.command_queue_depth, sizeof(Command));
  // Created before the worker: wakeups do not depend on task-handle
  // publication.
  worker_wakeup = xSemaphoreCreateBinary();
  writer_state = static_cast<WriterState *>(heap_caps_calloc(
      1, sizeof(WriterState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!spi_mutex || !samples || !commands || !worker_wakeup || !writer_state) {
    if (!writer_state)
      oslog.printf("PARQUET ERROR operation=allocate mem=psram bytes=%u "
                   "purpose=writer-state logging=false\n",
                   unsigned(sizeof(WriterState)));
    else
      oslog.println("PARQUET ERROR operation=allocate logging=false");
    return false;
  }
  new (writer_state) WriterState{};
  // Before the worker, the BLE host and the LAN task can produce.
  attach_psram(serial_secret, "serial-secret");
  attach_psram(control_secret, "control-secret");
  writer_state->telemetry.staging = staging_telemetry;
  // A damaged record waits for the first file, which knows the time and the
  // card (restore_name_record).
  const auto names = writer_state->names.begin(
      slot_store, thing_text, *identity == thing_id::Origin::Created);
  oslog.printf("PARQUET NAMES state=%s\n", slot_names::found_name(names));
  prepare_columns();
  begin_stac();
  // Before the worker starts, so the first row of the boot is already dated
  // when the RTC holds an earlier host sync.
  seed_clock_from_rtc();
  if (!clock_generation)
    begin_hold();
  next_sample_us = esp_timer_get_time() + sample_us;
  // Seed the heartbeat so a worker that blocks before its first stamp ages
  // out like any other stall, for the worker-stall warning and the watchdog.
  worker_heartbeat_us = esp_timer_get_time();
  if (xTaskCreate(storage_worker, "parquet-sd",
                  static_cast<std::uint32_t>(config.worker_stack_bytes),
                  nullptr, config.worker_priority, &worker_task) != pdPASS) {
    oslog.println("PARQUET ERROR operation=task logging=false");
    return false;
  }
#if CONFIG_OS_LOGGER_WORKER_WDT
  start_worker_watchdog();
#else
  oslog.println("PARQUET WATCHDOG mode=off");
#endif
  accepting = true;
  // The CRC-32 check value through the ROM routine OPEN uses on the device.
  const auto *check_bytes = reinterpret_cast<const std::uint8_t *>("123456789");
  const char *crc_check =
      opensensor::crc::crc32({check_bytes, 9}) == 0xcbf43926U ? "ok" : "bad";
  oslog.printf("PARQUET BEGIN schema=%s columns=%u sample_s=%u "
               "max_rows=%u max_row_groups=%u psram_workspace_bytes=%u "
               "row_bytes=%u boot=%s thing=%s "
               "codec=%s crc32_check=%s integers=%s\n",
               config.schema_name, unsigned(field_count),
               unsigned(config.sample_interval_ms / 1000), unsigned(kMaxRows),
               unsigned(kMaxRowGroups), unsigned(sizeof(WriterState)),
               unsigned(sizeof(Sample)), boot_text, thing_text,
               codec_name(selected_codec), crc_check,
               encoding::name(encoding::kIntegers));
  // Releases the worker held in storage_worker() until BEGIN is out.
  xTaskNotifyGive(worker_task);
  return true;
}

// Queues one serial line. A line that carries the PIN or a credential is
// copied into serial_secret and the queue gets only a marker (#171).
bool enqueue_line(const Command &input) {
  if (!secret_command::carries_secret(input.text))
    return work::enqueue(commands, &input, worker_wakeup);
  // The line goes straight from the console buffer into the PSRAM slot, no
  // copy of it stays on this stack.
  if (!serial_secret.put_with([&input](SerialLine &slot) {
        std::memcpy(slot.data(), input.text, slot.size());
      }))
    return false;
  Command marker{};
  marker.source = Command::Source::SerialSecret;
  marker.received_mono_us = input.received_mono_us;
  if (work::enqueue(commands, &marker, worker_wakeup))
    return true;
  serial_secret.release();
  return false;
}

void poll() {
  if (!accepting || archive_reset.load())
    return;
  const auto now = esp_timer_get_time();
  // Only an actual SNTP callback provides network time. Never treat an
  // arbitrary system clock or mere Wi-Fi association as UTC evidence.
  static Command network_command{};
  static bool network_pending = false;
  if (!network_pending)
    network_pending = lan::take_time_anchor(network_command.network_time);
  if (network_pending) {
    network_command.source = Command::Source::Network;
    if (work::enqueue(commands, &network_command, worker_wakeup))
      network_pending = false;
  }
  {
    static std::int64_t last_stall_warning_us = 0;
    const auto heartbeat = worker_heartbeat_us.load();
    // Warn only. The reset decision belongs to the watchdog supervisor.
    if (work::check_stall(now, heartbeat, last_stall_warning_us) ==
        work::StallAction::Warn) {
      const char *state_name = "?";
      if (worker_task) {
        switch (eTaskGetState(worker_task)) {
        case eRunning:
          state_name = "running";
          break;
        case eReady:
          state_name = "ready";
          break;
        case eBlocked:
          state_name = "blocked";
          break;
        case eSuspended:
          state_name = "suspended";
          break;
        case eDeleted:
          state_name = "deleted";
          break;
        default:
          break;
        }
      }
      const auto elapsed_s =
          static_cast<long long>((now - heartbeat) / 1000000);
      const unsigned stack_free =
          worker_task ? unsigned(uxTaskGetStackHighWaterMark(worker_task)) : 0U;
      oslog.printf("PARQUET ERROR operation=worker-stall seconds=%lld "
                   "state=%s stack_free=%u watchdog=%s\n",
                   elapsed_s, state_name, stack_free, watchdog_mode_name());
    }
  }
#if CONFIG_OS_LOGGER_WORKER_WDT
  if (wdt_recovered.exchange(false))
    oslog.printf("PARQUET WATCHDOG mode=%s consecutive=%lu reason=recovered\n",
                 watchdog_mode_name(),
                 static_cast<unsigned long>(wdt_consecutive.load()));
  if (wdt_cleared.exchange(false))
    oslog.printf("PARQUET WATCHDOG mode=%s consecutive=0 reason=healthy\n",
                 watchdog_mode_name());
#endif
  report_runtime(now);
  if (const auto step = cadence::advance(now, next_sample_us, sample_us);
      step.due) {
    missed_deadlines += step.skipped;
    sample_sequence += step.skipped;
    collect(now, step.deadline_us);
    next_sample_us = step.next_us;
  }
  drain_hold();
  service_self_test(now);
  service_rtc_write(esp_timer_get_time());
  static Command input{};
  static std::size_t length = 0;
  static bool overflow = false;
  input.source = Command::Source::Serial;
  for (unsigned limit = 0; limit < 128; ++limit) {
    const int byte = opensensor::console::read();
    if (byte < 0)
      break;
    if (byte == '\r')
      continue;
    if (byte == '\n') {
      input.text[length] = '\0';
      input.received_mono_us = esp_timer_get_time();
      // Answered here, so the board task reports even while the worker is busy.
      if (!overflow && std::strcmp(input.text, "parquet mem") == 0)
        report_runtime(input.received_mono_us, true);
      else if (overflow || !enqueue_line(input))
        oslog.println(
            "PARQUET ERROR operation=command reason=too-long-or-busy");
      // A line with a PIN or a credential went to serial_secret, any other
      // to the queue. No line stays in this static buffer.
      wipe_bytes(input.text);
      length = 0;
      overflow = false;
    } else if (byte >= 32 && byte <= 126) {
      if (length + 1 < sizeof(input.text))
        input.text[length++] = static_cast<char>(byte);
      else
        overflow = true;
    }
  }
}
bool start_links(bool display_detected) {
  if (!accepting)
    return false;
  static const ble::Identity identity{
      .thing = thing_text,
      .device = device_text,
      .boot = boot_text,
      .schema = config.schema_name,
      .columns = unsigned(field_count),
      .dictionary_sha256 = config.dictionary_sha256,
      .firmware = config.firmware,
      .descriptor_sha256 = config.descriptor_sha256,
      .name_prefix = config.ble_name_prefix};
  const bool started =
      ossync::begin(identity, enqueue_request, display_detected, sync_config)
          .ble_started;
  radio_check = started ? selftest::Check::Pass : selftest::Check::Fail;
  // The worker's startup publish ran before BLE was enabled and was dropped,
  // and the next sample is up to 10 s away. Publishing here makes the current
  // flags the flip baseline before a peer can connect, authenticate and send
  // SET_CONFIG, so a setup change gets its own flag_window_ms (#147).
  if (started)
    publish_advert();
  // The uploader (#144), off unless CONFIG_OS_UPLOAD_ENABLE. It needs no
  // radio of its own, Wi-Fi station comes up with the sync service.
  upload_port::start({.thing = thing_text,
                      .board = config.board,
                      .boot = boot_text,
                      .firmware = config.firmware,
                      .template_json = config.descriptor,
                      .template_bytes = config.descriptor_bytes,
                      .template_sha256 = config.descriptor_sha256,
                      .template_href = config.template_href,
                      .wake_worker = [] { xSemaphoreGive(worker_wakeup); },
                      .card_ready = [] { return storage_ok.load(); }});
  return started;
}

bool enqueue_request(const ble::ControlRequest &request) {
  if (archive_reset.load() || !commands || !worker_wakeup ||
      request.length == 0 || request.length > sizeof(request.bytes))
    return false;
  // BLE and LAN invoke this concurrently; xQueueSend copies this local value.
  Command command{};
  command.received_mono_us = request.received_mono_us;
  if (request.bytes[0] == ble::kOpSetConfig) {
    // A SET_CONFIG may carry a Wi-Fi PSK or a PIN. It waits in
    // control_secret and the queue gets only a marker (#171). A second one
    // while the first waits is refused like a full queue.
    if (!control_secret.put(request))
      return false;
    command.source = Command::Source::ControlSecret;
    if (work::enqueue(commands, &command, worker_wakeup))
      return true;
    control_secret.release();
    return false;
  }
  command.source = Command::Source::Control;
  command.control = request;
  const bool queued = work::enqueue(commands, &command, worker_wakeup);
  // No secret op reaches here. Wiped anyway, the copy is not needed.
  wipe_bytes(command.control);
  return queued;
}

void report_battery(opensensor::battery::State state, std::int32_t millivolts) {
  // The worker owns the close. Raising the intent never touches the card.
  // The pause and its generation are set before the wake, so the worker
  // sees them on the pass that runs the close.
  const auto change = power::report(power_tracker, emergency_close, state, [] {
    pause_generation.fetch_add(1);
    battery_paused = true;
    if (worker_wakeup)
      xSemaphoreGive(worker_wakeup);
  });
  battery_paused = power_tracker.paused();
  if (!change.changed)
    return;
  char line[96];
  if (power::format_line(line, sizeof(line), state, millivolts, change))
    oslog.println(line);
  if (change.finalize || change.resume)
    publish_notices();
  if (hooks.power_shed)
    hooks.power_shed(state, hooks.context);
}

const char *thing_text_id() { return thing_text; }
const char *device_text_id() { return device_text; }
const char *firmware_text_id() { return config.firmware; }

ClockView clock_view() {
  ClockView view{};
  std::int64_t utc_anchor, mono_anchor;
  std::int32_t generation, source;
  portENTER_CRITICAL(&clock_mutex);
  utc_anchor = anchor_utc_ns;
  mono_anchor = anchor_mono_us;
  generation = clock_generation;
  source = clock_source;
  portEXIT_CRITICAL(&clock_mutex);
  view.epoch = generation;
  view.source = generation ? source : kClockNone;
  view.source_name = clock_source_name(view.source);
  view.rtc_state = rtc_state.load();
  if (generation)
    view.utc_ns = utc_anchor + (esp_timer_get_time() - mono_anchor) * 1000;
  return view;
}

opensensor::notice::Set notices() {
  portENTER_CRITICAL(&clock_mutex);
  const bool anchored = clock_generation != 0;
  portEXIT_CRITICAL(&clock_mutex);
  return derive_notices(
      {.setup_pending = ::config::setup_pending(),
       .storage_decided = storage_decided.load(),
       .rows_writable = rows_writable.load(),
       // worker_failed follows the card alarm, which a board spooling to
       // flash also raises, so only an archive erase parks the writer.
       .writer_parked = archive_erase.load() != ArchiveErase::None,
       .anchored = anchored,
       .hold_dropped = hold_dropping.load(),
       .rows_to_flash = rows_to_flash.load(),
       .battery_paused = battery_paused.load(),
       .upload_stopped = upload_port::stopped()});
}

LoggingView logging_view() {
  portENTER_CRITICAL(&storage_mutex);
  const auto state = static_cast<storage::State>(sd_state.load());
  const bool failed = worker_failed.load();
  portEXIT_CRITICAL(&storage_mutex);
  return {.stopped =
              logging_stopped_reason({.started = accepting,
                                      .archive_erase = archive_erase.load(),
                                      .storage_ok = storage_ok.load(),
                                      .failed = failed,
                                      .sd_state = state,
                                      .battery_paused = battery_paused.load()}),
          .sd_state = storage::state_name(state),
          .dropped = dropped.load()};
}
} // namespace oslogger
