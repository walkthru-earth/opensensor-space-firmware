#include "telemetry_logger.h"
#include "debug_log.h"
#include "ltr553.h"
#include "m5_sources.h"
#include "power_registers.h"
#include "sensor_modules.h"
#include "telemetry_contract.h"
#include <M5Unified.h>
#include <ctime>
#include <fat_capacity.h>
#include <os_battery_health.h>
#include <os_logger.h>
#include <os_stac_item.h>
#include <utc_clock.h>

namespace telemetry {
namespace {
using namespace contract;
Ltr553 light_sensor;
PmsSnapshot latest;
// The power module's read of this row, kept for the battery stop so the
// PMIC is read once per row. Main task only.
board_modules::PowerRead row_power{};
// The ltr553 module init. Starts the LTR-553 on the M5Unified internal I2C
// bus and prints whether it answered.
bool start_light() {
  // Every Ltr553Error means the sensor is not available, so the log line
  // stays light_available=true or false.
  const bool light = light_sensor.begin().has_value();
  oslog.printf("PARQUET HARDWARE board=cores3 light_available=%s\n",
               light ? "true" : "false");
  return light;
}

// The sensor modules (#17 step 6) read through these, in table order. The
// table holds a non-const pointer to them, so they are constinit, not const.
constinit board_modules::Sources sources{
    .latest = &latest,
    .read_imu = m5_sources::read_imu,
    .read_light = [] { return m5_sources::read_light(light_sensor); },
    .read_power =
        [] {
          row_power = m5_sources::read_supply();
          return row_power;
        },
    .probe_pms = probe_pms,
    .start_light = start_light,
};
constexpr auto kModules = board_modules::table(sources);

// The battery stop (#167). The classifier takes the VBAT ADC of this row,
// VBUS good overrides it, and the logger pauses recording on a critical
// entry. A failed VBAT read or no cell in range counts as invalid, so the
// state falls to unknown after the debounce and never pauses.
opensensor::battery::Monitor battery_monitor{kBatteryThresholds};

void report_battery(std::int64_t now_us) {
  const auto &supply = row_power.supply;
  const auto assessment =
      battery_monitor.update({.now_ms = now_us / 1000,
                              .vcell_ok = supply.battery_mv.has_value(),
                              .millivolts = supply.battery_mv.value_or(0)});
  oslogger::report_battery(
      opensensor::battery::with_external_power(
          assessment.state, power::external_power_of(supply)),
      supply.battery_mv.value_or(-1));
}

// The PMSA003 for the footer `sensors` and `health` (decision 0008). It
// reports no model, only the firmware byte of its frame.
void report_sensor() {
  oslogger::report_sensor_errors({.checksum = latest.checksum_errors,
                                  .length = latest.length_errors,
                                  .last_error = latest.error});
  if (!latest.present)
    return;
  power::IntText firmware;
  oslogger::report_sensor(
      {.model = kSensorModel,
       .prefix = "",
       .firmware = power::int_text(latest.firmware, firmware, "")});
}

void collect(oslogger::Row &row, std::int64_t now, std::int64_t, void *) {
  board_modules::collect(kModules, row, now);
  report_battery(now);
  report_sensor();
}
} // namespace

board_modules::PowerRead read_power_now() { return m5_sources::read_supply(); }

void set_charge_current() {
  std::uint8_t before = 0;
  const bool read_ok =
      M5.Power.Axp2101.readRegister(power::kAxpChargeCurrent, &before, 1);
  // Bits 7:5 are read only and read 0, so only the current bits are written.
  const auto code = power::charge_current_code(kChargeCurrentMa);
  const bool write_ok =
      M5.Power.Axp2101.writeRegister8(power::kAxpChargeCurrent, code);
  std::uint8_t after = 0;
  const bool verify_ok =
      M5.Power.Axp2101.readRegister(power::kAxpChargeCurrent, &after, 1);
  const bool applied =
      write_ok && verify_ok && (after & power::kChargeCurrentMask) == code;
  power::IntText before_text;
  power::IntText after_text;
  oslog.printf(
      "DIAG charger register=0x62 before_ma=%s after_ma=%s target_ma=%d "
      "applied=%s\n",
      power::int_text(read_ok ? power::charge_current_ma(before) : std::nullopt,
                      before_text, "null"),
      power::int_text(verify_ok ? power::charge_current_ma(after)
                                : std::nullopt,
                      after_text, "null"),
      static_cast<int>(kChargeCurrentMa), applied ? "true" : "false");
}

namespace {
bool rtc_read(std::int64_t &seconds, void *) {
  if (!M5.Rtc.isEnabled() || M5.Rtc.getVoltLow())
    return false;
  m5::rtc_datetime_t rtc{};
  if (!M5.Rtc.getDateTime(&rtc))
    return false;
  const int year = rtc.date.year;
  const int month = rtc.date.month;
  const int day = rtc.date.date;
  if (year < 2020 || year > 2099 || month < 1 || month > 12 ||
      rtc.time.hours < 0 || rtc.time.hours > 23 || rtc.time.minutes < 0 ||
      rtc.time.minutes > 59 || rtc.time.seconds < 0 || rtc.time.seconds > 59)
    return false;
  constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const int max_day = days[month - 1] + (month == 2 && year % 4 == 0);
  if (day < 1 || day > max_day)
    return false;
  seconds =
      opensensor::utc::days_from_civil(year, unsigned(month), unsigned(day)) *
          86400 +
      rtc.time.hours * 3600 + rtc.time.minutes * 60 + rtc.time.seconds;
  return opensensor::utc::supported_epoch(seconds);
}

bool rtc_write(std::int64_t seconds, void *) {
  if (!M5.Rtc.isEnabled())
    return false;
  const auto value = static_cast<std::time_t>(seconds);
  std::tm utc{};
  if (!::gmtime_r(&value, &utc))
    return false;
  if (!M5.Rtc.setDateTime(m5::rtc_datetime_t(utc)))
    return false;
  std::int64_t readback = 0;
  return rtc_read(readback, nullptr) && readback >= seconds &&
         readback - seconds <= 1;
}

// The STAC File Item statistics columns (#142), the numeric measurement
// columns of the board template in template order.
constexpr auto kStatColumns =
    opensensor::stac::stat_columns<opensensor::stac::stat_count(
        kFields, std::span(kSemantics))>(kFields, std::span(kSemantics));
static_assert(opensensor::stac::stat_columns_valid(kStatColumns, kFields,
                                                   std::span(kSemantics)),
              "every STAC statistics column must have a gate the Item reads");

// OpenSensor BLE name prefix, so the board advertises OS-xxxx.
constexpr char kBleNamePrefix[] = "OS-";
oslogger::Config logger_config;
std::uint64_t cached_total_bytes = 0;
std::uint64_t cached_used_bytes = 0;

void refresh_capacity() {
  // Called only by the archive worker under the shared display/storage mutex.
  // Also after a remount, so a card inserted after boot reports capacity.
  // The card pointer lives in main.cpp, so this asks the "/sd" mount alone.
  // A failed query reports 0 for both.
  const auto capacity = opensensor::storage::fat_capacity("/sd");
  cached_total_bytes = capacity ? capacity->total_bytes : 0;
  cached_used_bytes = capacity ? capacity->used_bytes() : 0;
}
} // namespace

namespace {
// Set by the thing_id_fault hook, on the main task inside oslogger::begin.
std::optional<oslogger::thing_id::Error> thing_fault;
} // namespace

std::optional<oslogger::thing_id::Error> thing_id_fault() {
  return thing_fault;
}

bool begin_logger(bool sd_mounted, const char *fallback_directory) {
  logger_config = {
      .fields = kFields,
      .column_count = field_count,
      .schema_version = kSchemaVersion,
      .schema_name = kSchemaName,
      .firmware = kFirmware,
      .created_by = kCreatedBy,
      .dictionary_version = kDictionaryVersion,
      .dictionary_uri = kDictionaryUri,
      .dictionary_sha256 = kDictionarySha256,
      .configuration_id = kConfigurationId,
      .configuration = kConfiguration,
      .time_semantics = kTimeSemantics,
      .board = kBoard,
      .output_directory = "/sd/output",
      .legacy_directory = "/sd/parquet",
      .fallback_directory = fallback_directory,
      .ble_name_prefix = kBleNamePrefix,
      .descriptor = kTemplateJson,
      .descriptor_bytes = sizeof(kTemplateJson) - 1,
      .descriptor_sha256 = kDescriptorSha256,
      .template_href = kTemplateHref,
      .self_test_field = kSelfTestField,
      .stac_columns = kStatColumns.data(),
      .stac_column_count = kStatColumns.size(),
  };
  const oslogger::Hooks hooks{
      .collect = collect,
      .storage_total_bytes =
          [](void *) {
            refresh_capacity();
            return cached_total_bytes;
          },
      .storage_used_bytes =
          [](void *) {
            refresh_capacity();
            return cached_used_bytes;
          },
      .storage_free_bytes = [](std::uint64_t &free_bytes,
                               void *) { return sd_free_bytes(free_bytes); },
      .storage_cluster_bytes = [](void *) { return sd_cluster_bytes(); },
      .storage_volume_serial = [](void *) { return sd_volume_serial(); },
      .storage_remount = [](void *) { return remount_sd(); },
      .storage_present = [](void *) { return sd_present(); },
      .rtc_read = rtc_read,
      .rtc_write = rtc_write,
      .thing_id_fault = [](const oslogger::thing_id::Error &error,
                           void *) { thing_fault = error; },
  };
  return oslogger::begin(logger_config, hooks, sd_mounted);
}

void init_modules(bool pms_uart_ready) {
  sources.pms_uart_ready = pms_uart_ready;
  ossensor::init_all(kModules);
}
PmsReading pms_reading(bool present, std::int64_t now_us,
                       std::int64_t received_mono_us, std::int64_t wake_mono_us,
                       std::uint8_t sensor_error) {
  const auto status = contract::pms_status_of(present, now_us, received_mono_us,
                                              wake_mono_us, sensor_error);
  // Class names are string literals, so data() is terminated.
  return {.status = status,
          .name = contract::pms_status_name(status).data(),
          .age_ms = embedded_sensor_codecs::plantower::frame_age_ms(
              now_us, received_mono_us)};
}
std::int64_t pms_wake_after_frame(std::int64_t wake_mono_us, bool seen,
                                  std::int64_t previous_mono_us,
                                  std::int64_t frame_mono_us) {
  return contract::pms_wake_after_frame(wake_mono_us, seen, previous_mono_us,
                                        frame_mono_us);
}
void poll_logger(const PmsSnapshot &pms) {
  latest = pms;
  oslogger::poll();
}
void lock_display() { oslogger::lock_bus(); }
void unlock_display() { oslogger::unlock_bus(); }
bool start_links(bool display_detected) {
  return oslogger::start_links(display_detected);
}
bool enqueue_request(const ble::ControlRequest &request) {
  return oslogger::enqueue_request(request);
}
const char *thing_text_id() { return oslogger::thing_text_id(); }
const char *device_text_id() { return oslogger::device_text_id(); }
const char *firmware_text_id() { return oslogger::firmware_text_id(); }
ClockView clock_view() {
  const auto view = oslogger::clock_view();
  return {view.utc_ns, view.epoch, view.source, view.rtc_state,
          view.source_name};
}
} // namespace telemetry
