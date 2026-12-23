#pragma once

#include "os_logger_cadence.h"
#include "os_logger_sensors.h"
#include "os_logger_thing_id.h"
#include <ble_sync.h>
#include <cstddef>
#include <cstdint>
#include <numeric_sample.h>
#include <os_battery_health.h>
#include <os_notices.h>
#include <parquet_writer.h>
#include <string_view>
#include <sync_service.h>

namespace opensensor::gnss {
struct Fix;
} // namespace opensensor::gnss
namespace opensensor::stac {
struct StatColumn;
} // namespace opensensor::stac

namespace oslogger {
using Row = opensensor::NumericSample<telemetry::kMaxColumns>;
struct Field {
  const char *name = nullptr;
  telemetry::PhysicalType type = telemetry::PhysicalType::Int32;
  const char *procedure = nullptr;
  const char *unit = nullptr;
  const char *validity = nullptr;
  const char *property_uri = nullptr;
  // Short JSON key for the LIVE snapshot, or nullptr to keep the field out of
  // LIVE. Keys are [a-z0-9_]{1,15} and unique within the table.
  const char *live_key = nullptr;
  // Digits after the point when a Float prints in LIVE, 0..kMaxLiveDecimals.
  // Each board sets it per field from the sensor resolution. Integer fields
  // keep 0 and ignore it.
  std::uint8_t decimals = 0;
  // The Parquet and Iceberg field_id, opensensor::columns::field_id of the
  // name (column_ids.h, decision 0008). Above 0 and unique in the table.
  std::int32_t field_id = 0;
};
// All pointed-to descriptors and strings must outlive the runtime. The schema
// must include the columns of runtime_columns() (os_logger_columns.h), which
// the runtime writes itself. No row is stored without a UTC time.
// INT64 fields with unit "us_since_unix_epoch" are written as
// TIMESTAMP(MICROS, UTC). Each leaf's Parquet field_id is Field::field_id, from
// the column list all boards share, so the order of `fields` carries no
// meaning to a reader.
struct Config {
  const Field *fields = nullptr;
  std::size_t column_count = 0;
  std::int32_t schema_version = 0;
  const char *schema_name = nullptr;
  const char *firmware = nullptr;
  // Passed to Writer.finish; nullptr keeps the historical writer default.
  const char *created_by = nullptr;
  const char *dictionary_version = nullptr;
  const char *dictionary_uri = nullptr;
  const char *dictionary_sha256 = nullptr;
  const char *configuration_id = nullptr;
  const char *configuration = nullptr;
  const char *time_semantics = nullptr;
  const char *board = nullptr;
  const char *output_directory = "/sd/output";
  // Optional legacy archive root; no board path is assumed.
  const char *legacy_directory = nullptr;
  // Optional archive root on the internal flash volume for a board without a
  // card (decision record 0004), "/flash/output" when the board mounted it.
  // nullptr when the board has no such volume. New files go there while no
  // card is writable, and the worker copies them back once the card is Ready.
  const char *fallback_directory = nullptr;
  // Free bytes the flash volume keeps. Below it no new file is created
  // there (decision record 0004, item 6). The default is a little more than
  // two 15 minute windows of the CoreS3 schema.
  std::uint64_t fallback_reserve_bytes = 128ULL * 1024ULL;
  // codec-test copies live here, outside the listed and synced archive.
  const char *benchmark_directory = "/sd/bench";
  // Sync service tuning; nullptr keeps the shared defaults.
  const ossync::ServiceConfig *sync = nullptr;
  // Storage worker task. Its stack stays in internal RAM: the worker commits
  // NVS (SET_CONFIG, thing id), and a flash write disables the cache that a
  // PSRAM stack needs. Size from the hourly DIAG tasks line plus 25 percent.
  unsigned worker_priority = 3;
  std::size_t worker_stack_bytes = 24576;
  // Sample period, also written as footer acquisition.sample_interval_ms. It
  // must pass cadence::valid_sample_interval(). Row groups hold the rows of
  // one rotation window, at most cadence::kMaxBatchRows.
  std::uint32_t sample_interval_ms = cadence::kDefaultSampleIntervalMs;
  // Footer thing.deployment_id and acquisition.calibration_id. Non empty
  // text, "unknown" until a board or deployment knows better.
  const char *deployment_id = "unknown";
  const char *calibration_id = "unknown";
  // Required board constant for ble::Identity::name_prefix. The mDNS host is
  // the BLE name in lower case. CoreS3 and Waveshare pass "OS-".
  const char *ble_name_prefix = nullptr;
  // Required stac-opensensor board template (#85), the generated kTemplateJson
  // of telemetry_template.h without its NUL, and desc, its SHA-256 from
  // telemetry_descriptor_digest.h. `parquet schema` reports both.
  const char *descriptor = nullptr;
  std::size_t descriptor_bytes = 0;
  const char *descriptor_sha256 = nullptr;
  // Required footer template.href (#88), where the template whose SHA-256 is
  // descriptor_sha256 is published. One board constant, kTemplateHref.
  const char *template_href = nullptr;
  // Boot self test (#40). A row field that must hold a valid value at least
  // once before the deadline. nullptr skips the sensor check. The SD card
  // must be ready and the BLE stack started by the same deadline, then the
  // logger prints one SELFTEST line and marks the running app valid.
  const char *self_test_field = nullptr;
  std::uint32_t self_test_deadline_ms = 180000;
  // Optional STAC File Item sidecar (#142). The board statistics table from
  // opensensor::stac::stat_columns(), checked with stat_columns_valid(). When
  // set, the worker writes `<file>.json` next to each finalized dated file.
  // nullptr or 0 writes no sidecar. A pointer and a count, so this header
  // needs no STAC or H3 include.
  const opensensor::stac::StatColumn *stac_columns = nullptr;
  std::size_t stac_column_count = 0;
};
// Shared default for each board's sampling and UI task: above the idle
// housekeeping, below the storage worker (3), the LAN task (4) and the BLE
// error task (4).
constexpr unsigned kBoardTaskPriority = 2;
struct Hooks {
  void *context = nullptr;
  // Main loop only. Set hardware fields. The runtime supplies identity, clock
  // and location after this callback.
  void (*collect)(Row &, std::int64_t now, std::int64_t scheduled,
                  void *context) = nullptr;
  // Storage worker only, after the board has mounted its filesystem, called
  // with the bus lock held. free returns false when the volume cannot answer.
  std::uint64_t (*storage_total_bytes)(void *) = nullptr;
  std::uint64_t (*storage_used_bytes)(void *) = nullptr;
  bool (*storage_free_bytes)(std::uint64_t &free_bytes, void *) = nullptr;
  std::uint32_t (*storage_cluster_bytes)(void *) = nullptr; // 0 when unknown
  // Optional. FAT volume serial of the mounted card, read after every
  // successful mount and remount with the bus lock held. 0 when unknown. It
  // is the LIST_SINCE mount epoch, so a swapped card gets a full listing.
  std::uint32_t (*storage_volume_serial)(void *) = nullptr;
  // Optional. Unmount and mount the card again so a reinserted card or space
  // freed on a PC becomes visible. Called by the storage worker with the bus
  // lock held and no file open. Never formats. Returns true when mounted.
  bool (*storage_remount)(void *) = nullptr;
  // Optional. True when the mounted card still answers its status command
  // (SD CMD13). The storage worker calls it with the bus lock held about
  // every storage::kPresenceSeconds while the card may take rows. False is a
  // write failure, so a pulled card goes to Retry before the next batch
  // commit. Must not touch the filesystem.
  bool (*storage_present)(void *) = nullptr;
  // Supply both or neither. Otherwise the engine owns its own bus mutex.
  void (*lock_bus)(void *) = nullptr;
  void (*unlock_bus)(void *) = nullptr;
  // Main loop only. read must reject unset/invalid RTC or voltage-low data;
  // write must verify readback. Values are UTC seconds, never local time.
  bool (*rtc_read)(std::int64_t &utc_seconds, void *) = nullptr;
  bool (*rtc_write)(std::int64_t utc_seconds, void *) = nullptr;
  // Optional, main loop only. Called once per battery state change reported
  // through report_battery(), after the POWER STATE line. The default is no
  // action. A board may switch off loads here. It must not block, reset or
  // sleep. The runtime already finalizes the open file and pauses recording
  // on a critical entry (#167).
  void (*power_shed)(opensensor::battery::State, void *) = nullptr;
  // Optional. Copy the newest GNSS fix into `fix` and return true, or
  // return false when there is none. The fix holds an H3 cell and its
  // monotonic time, never coordinates. Must not block or touch the receiver
  // UART. Called on the main loop once per row, and on the storage worker for
  // GET_CONFIG page 1 location.gnss_cell (#147), so it must be safe from any
  // task, as opensensor::gnss::latest() is. A moving Thing uses a fix no older
  // than opensensor::gnss::kFixMaxAgeUs, at H3 res 8 (#139), as
  // location_source 2, and writes location nulls otherwise. A set
  // location.phone_cell wins over the fix, as location_source 3 (#140). A
  // fixed Thing ignores both for rows. nullptr means the board has no receiver,
  // and page 1 then omits location.gnss_cell.
  bool (*gnss_fix)(opensensor::gnss::Fix &fix, void *) = nullptr;
  // Optional. Called once from begin(), on its task, when the Thing id in
  // NVS parquet/thing cannot load (#225), after the PARQUET ERROR
  // operation=thing-identity line and before begin() returns false. The
  // error names the stage and the ESP-IDF error, so the board can show the
  // fault on its screen or LED. Logging stays off for the boot and the
  // stored value is never rewritten. Must not block.
  void (*thing_id_fault)(const thing_id::Error &, void *) = nullptr;
};
// One singleton per firmware image; call once after hardware/storage setup.
bool begin(const Config &, const Hooks &, bool sd_mounted);
void poll();
// Main loop only, normally from the collect hook or the board's PMIC poll.
// Prints one POWER STATE line per change and, once per critical entry,
// raises the emergency close intent and wakes the storage worker, which
// closes the open file. A critical entry also pauses recording (#167). No
// row is stored or held until Ok or external power is reported, while LIVE,
// STATUS and the screen keep updating and the notice battery_low is raised.
// A board on a PMIC that reports its input passes ExternalPowerLikely while
// that input is present (opensensor::battery::with_external_power). Never
// touches the card, resets or sleeps.
// `gauge` is the mode of a fuel gauge for the POWER STATE line, such as
// "hibernate", and nullptr on a board without one.
void report_battery(opensensor::battery::State state, std::int32_t millivolts,
                    const char *gauge = nullptr);
// Main loop only, normally from the collect hook. Tells the footer `sensors`
// that this sensor answered. It stays listed until the next boot, and a new
// report with the same prefix replaces it. Never pass a serial number that a
// sensor reported, there is no member for one.
void report_sensor(const SensorReport &report);
// Main loop only. The frame counters of a Plantower main sensor for the footer
// `health`. A board that never calls it writes no sensor_ member.
void report_sensor_errors(const SensorErrors &errors);
bool start_links(bool display_detected);
bool enqueue_request(const ble::ControlRequest &);
void lock_bus();
void unlock_bus();
const char *thing_text_id();
const char *device_text_id();
const char *firmware_text_id();
struct ClockView {
  std::int64_t utc_ns = 0;
  std::int32_t epoch = 0;
  std::int32_t source = 0;
  std::int32_t rtc_state = 0;
  const char *source_name = "none";
};
ClockView clock_view();
// Logging state for a board screen (#165). `stopped` is empty while rows reach
// the card, else the reason from logging_stopped_reason. `dropped` counts rows
// lost since boot, as STATUS "d". Every input is atomic or read under its
// lock, so any task may call it.
struct LoggingView {
  std::string_view stopped = "not started";
  const char *sd_state = "retry";
  std::uint32_t dropped = 0;
};
LoggingView logging_view();
// The notices a Thing shows its owner (decision record 0005), safe from any
// task. STATUS carries the bits as `nt`, so the phone shows the same thing as
// the board screen. A screen shows opensensor::notice::top() of the set and
// polls it on each redraw, no event is posted.
opensensor::notice::Set notices();
} // namespace oslogger
