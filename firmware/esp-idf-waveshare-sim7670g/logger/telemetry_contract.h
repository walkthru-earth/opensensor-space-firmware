#pragma once

#include "telemetry_descriptor_digest.h"
#include "telemetry_dictionary_digest.h"
#include "telemetry_logical.h"
#include "telemetry_template.h"
#include <algorithm>
#include <column_ids.h>
#include <column_semantics.h>
#include <cstring>
#include <embedded_sensor_codecs/max17048.h>
#include <embedded_sensor_codecs/pms_frame.h>
#include <embedded_sensor_codecs/pms_status.h>
#include <iterator>
#include <max17048/max17048_module.h>
#include <os_battery_health.h>
#include <os_logger.h>
#include <os_logger_live.h>
#include <pinned_uri.h>
#include <pms5003t/pms5003t_module.h>
#include <sen63c/sen63c_module.h>
#include <span>
#include <sps30/sps30_module.h>
#include <string_view>
#include <utc_clock.h>

namespace telemetry {
namespace contract {
// Schema v8 and dictionary v11 store only what is necessary (decision
// 0008). Names, types, units and field ids come from registry/columns.json of
// stac-opensensor, one list for all boards. This is a new baseline. An older
// file has another schema and never joins the same Iceberg table. From here
// the field table is append only.
constexpr std::int32_t kSchemaVersion = 8;
constexpr const char *kSchemaName = "waveshare-sim7670g-telemetry-v8";
constexpr const char *kDictionaryVersion = "waveshare-sim7670g-telemetry-v11";
constexpr const char *kFirmware = "idf-waveshare-parquet-v2.41";
constexpr const char *kCreatedBy = "opensensor-space-firmware version 0.3";
// Footer thing.board, the board slug of the template path. The free text name
// is the template title (stac-opensensor 83787768).
constexpr const char *kBoard = "waveshare-esp32-s3-sim7670g";
// Footer sensors[] models and prefixes (decision 0008). The PMS5003T does not
// report its model, so this is the one the build expects. The bring-up refuses
// any other product at the two I2C addresses.
constexpr const char *kSensorModel = "PMS5003T";
constexpr const char *kSen6xModel = "SEN63C";
constexpr const char *kSen6xPrefix = "sen6x_";
constexpr const char *kSps30Model = "SPS30";
constexpr const char *kSps30Prefix = "sps30_";
// Raw telemetry_fields.inc at a pinned commit on main (#89), so the bytes at
// the URI hash to kDictionarySha256. It is also the template describedby href.
// Written by `pixi run pin-uris`, checked by pinned-uris-test.
constexpr const char *kDictionaryUri =
    "https://raw.githubusercontent.com/walkthru-earth/"
    "opensensor-space-firmware/"
    "b7ca67c2cd2f7f5dbec6a555b2b57a4c736af4df/"
    "firmware/esp-idf-waveshare-sim7670g/logger/telemetry_fields.inc";
static_assert(opensensor::pinned::names(
                  kDictionaryUri, "firmware/esp-idf-waveshare-sim7670g/logger/"
                                  "telemetry_fields.inc"),
              "kDictionaryUri is the raw field table at a full commit");
constexpr const char *kConfigurationId = "waveshare-sim7670g-acquisition-v6";
// Uncalibrated starting point. Change only with a dated discharge run and a
// new configuration id, kConfiguration embeds the same numbers. A critical
// entry finalizes the open file once and pauses recording until the cell
// reads Ok or external power again (#167, v4). The MAX17048 has no VBUS
// input, so only the voltage ends the pause.
constexpr opensensor::battery::Thresholds kBatteryThresholds{};
constexpr std::int64_t kPmsWarmupUs = 30000000;
constexpr std::uint32_t kPmsStaleAfterMs = 5000;
// A frame after more than this silence is a new PMS wake (#39). It equals the
// stale limit, so a row that read stale is followed by warming, never by
// valid. A 5 to 10 s gap can fall between two rows and show no stale row.
// kConfiguration already records it as pms_stale_after_ms.
constexpr std::uint32_t kPmsRewakeAfterMs = kPmsStaleAfterMs;
// The PMS5003T tail gates, the -10 to 60 Cel and 0 to 100 % ranges of
// telemetry_semantics.inc (#169). They reject decoded values outside those
// ranges, nothing more, and a real negative temperature stays valid. A PMSA003
// or PMS5003 wired by mistake sends the counts above 5 and 10 um in these two
// words. A count that decodes out of range stays null. A small count, or 65535
// that decodes as -0.1 Cel, passes as a reading (pms5003t.md).
constexpr std::int16_t kPmsTemperatureMinDeciC = -100;
constexpr std::int16_t kPmsTemperatureMaxDeciC = 600;
constexpr std::uint16_t kPmsHumidityMaxDeciPercent = 1000;
// SEN63C (#292). PM meets its specification 30 s after a start and a result
// comes every second (SEN6x datasheet table 2 and section 4.8.1), so older than
// 3 s is stale. The climate range is the sensor's operating range (#169). The
// other SEN63C boards use the same numbers. The board changes no sensor
// setting, so altitude, CO2 self calibration and the temperature offset keep
// their power-on defaults.
constexpr std::int64_t kSen6xPmWarmupUs = 30000000;
constexpr std::int64_t kSen6xStaleAfterUs = 3000000;
constexpr float kSen6xTemperatureMinC = -40.0F;
constexpr float kSen6xTemperatureMaxC = 80.0F;
// SPS30 (#292), datasheet v2.0. Table 1 gives 30 s as the longest start-up
// time and 4.1 one reading per second. The board reads the float format, and
// 65535 is the largest value the sensor's own integer format can send (4.3).
// A larger or negative float is no reading and stays null.
constexpr std::int64_t kSps30WarmupUs = 30000000;
constexpr std::int64_t kSps30StaleAfterUs = 3000000;
constexpr float kSps30MaxValue = 65535.0F;
constexpr const char *kConfiguration =
    "{\"sample_interval_ms\":10000,\"pms_warmup_us\":30000000,"
    "\"pms_stale_after_ms\":5000,\"pms_uart_rx\":1,\"pms_uart_tx\":2,"
    "\"pms_baud\":9600,\"pms_model\":\"PMS5003T\","
    "\"battery_presence\":\"explicit-owner-configuration\","
    "\"battery_percent\":\"gauge-soc-uncapped\","
    "\"snapshot\":\"latest-available-not-average\","
    "\"sensor_serial\":\"owner-provisioned-nvs\","
    "\"battery_health\":{\"source\":\"max17048-vcell\","
    "\"external_power_mv\":4240,\"external_power_hysteresis_mv\":20,"
    "\"low_enter_mv\":3500,\"critical_enter_mv\":3350,"
    "\"hysteresis_mv\":75,\"debounce_samples\":3,\"settling_minutes\":60,"
    "\"calibration\":\"uncalibrated-defaults\","
    "\"critical_action\":\"finalize-and-pause-until-recovery\"},"
    "\"i2c_sda\":15,\"i2c_scl\":16,\"i2c_hz\":100000,"
    "\"sen6x\":{\"model\":\"SEN63C\",\"address\":107,"
    "\"pm_warmup_us\":30000000,\"stale_after_us\":3000000,"
    "\"temperature_range_c\":[-40,80],\"humidity_range_percent\":[0,100],"
    "\"settings\":\"power-on-defaults\"},"
    "\"sps30\":{\"address\":105,\"format\":\"float32\","
    "\"warmup_us\":30000000,\"stale_after_us\":3000000,"
    "\"max_value\":65535}}";
constexpr const char *kUnknown = "unknown";
constexpr const char *kTimeSemantics =
    "event_time_utc_us estimates the start of the sample; the time since "
    "boot is event_time_utc_us - clock.anchor_utc_us + clock.anchor_mono_us, "
    "exact after the last clock correction of the file; the PMS5003T values "
    "are its newest checksum-valid frame, at most 5 s old; the SEN63C and "
    "SPS30 values are the newest one second result, at most 3 s old; the "
    "clock uncertainty is unknown; a row from before the first time source "
    "is dated later from that anchor";

enum Field : std::size_t {
#define FIELD(name, type, procedure, unit, validity, live, decimals) name,
#include "telemetry_fields.inc"
#undef FIELD
  field_count
};
using Definition = oslogger::Field;
// The dictionary carries each LIVE key, so the digest covers it. "" keeps a
// field out of the LIVE snapshot. The shared logger emits keys in
// field-table order.
constexpr const char *live_or_null(const char *key) {
  return key[0] == '\0' ? nullptr : key;
}
// LIVE digits after the point, in the dictionary so the digest covers them.
// Integer fields carry 0, a Float carries 0..kMaxLiveDecimals from its
// sensor resolution.
template <std::size_t N> constexpr bool decimals_fit(const Definition (&f)[N]) {
  return std::all_of(std::begin(f), std::end(f), [](const Definition &field) {
    return field.decimals <=
           (field.type == PhysicalType::Float ? oslogger::kMaxLiveDecimals : 0);
  });
}
// Column semantics for the STAC template (#84). telemetry_semantics.inc stays
// out of the dict digest. It is the single source of each FIELD property_uri,
// a board neutral id looked up by name at compile time, so only the property
// strings reach the image.
static constexpr opensensor::semantics::Column kSemantics[] = {
#define SEM(name, ucum, role, cf_standard_name, aggregate, plausible_min,      \
            plausible_max, settle_s, valid_when, property, sensor_vendor,      \
            sensor_model)                                                      \
  {#name,                                                                      \
   ucum,                                                                       \
   opensensor::semantics::Role::role,                                          \
   cf_standard_name,                                                           \
   opensensor::semantics::Aggregate::aggregate,                                \
   #plausible_min,                                                             \
   #plausible_max,                                                             \
   settle_s,                                                                   \
   valid_when,                                                                 \
   property,                                                                   \
   sensor_vendor,                                                              \
   sensor_model},
#include "telemetry_semantics.inc"
#undef SEM
};
constexpr Definition kFields[] = {
#define FIELD(name, type, procedure, unit, validity, live, decimals)           \
  {#name,                                                                      \
   PhysicalType::type,                                                         \
   #procedure,                                                                 \
   unit,                                                                       \
   #validity,                                                                  \
   opensensor::semantics::property_of(kSemantics, #name),                      \
   live_or_null(live),                                                         \
   decimals,                                                                   \
   opensensor::columns::field_id(#name)},
#include "telemetry_fields.inc"
#undef FIELD
};
static_assert(field_count == 50, "Version the schema when changing fields");
static_assert(field_count <= kMaxColumns,
              "More columns than OS_MAX_COLUMNS. The board CMakeLists.txt sets "
              "it with os_set_column_limit(), kColumnCeiling is the most");
static_assert(
    decimals_fit(kFields),
    "decimals is 0 for integer fields and at most kMaxLiveDecimals for Float");

static_assert(opensensor::semantics::aligned(kFields, kSemantics),
              "telemetry_semantics.inc must list every FIELD in order");
static_assert(opensensor::semantics::well_formed(kFields, kSemantics),
              "telemetry_semantics.inc has a malformed row");
static_assert(opensensor::semantics::every_property_set(kFields),
              "every FIELD needs a property from telemetry_semantics.inc");
// The boot self test waits for one valid PM2.5 of the main sensor (#40). An
// unknown name would fail the check on every boot, and then no image is ever
// marked valid, so the name comes from the table.
constexpr const char *kSelfTestField = kFields[pm25_ug_m3].name;
static_assert(kFields[pm25_ug_m3].type == PhysicalType::Float);
using Sample = oslogger::Row;

// The unit label picks the logical type (telemetry_logical.h), which changes
// what readers present, never the stored slot.
constexpr LogicalType logical_type(const Definition &field) {
  return logical_for(field.type, field.unit);
}
template <typename Row>
inline void prepare_columns(Column *columns, Row *rows) {
  for (std::size_t i = 0; i < field_count; ++i)
    columns[i] = Column{kFields[i].name,          kFields[i].type,
                        &rows[0].data[i],         sizeof(Row),
                        &rows[0].valid[i],        sizeof(Row),
                        logical_type(kFields[i]), kFields[i].field_id};
}

enum ClockSource : std::int32_t {
  kClockNone = opensensor::utc::None,
  kClockHost = opensensor::utc::Host,
  kClockNetwork = opensensor::utc::Network,
};
// No RTC is available in this board contract. Caller supplies a coherent
// host or SNTP anchor; each captured row keeps its original epoch permanently.
inline void apply_clock(Sample &row, std::int64_t now, std::int64_t mono_anchor,
                        std::int64_t utc_anchor, std::int32_t generation,
                        std::int32_t source = kClockHost) {
  row.integer(time_source, generation ? source : kClockNone);
  if (generation) {
    row.counter(event_time_utc_us,
                opensensor::utc::estimate_us(now, mono_anchor, utc_anchor));
  }
}

struct PmsSnapshot {
  embedded_sensor_codecs::plantower::Frame frame{};
  std::uint32_t age_ms = 0;
  std::int64_t received_mono_us = 0;
  std::uint32_t frames = 0;
  std::uint32_t checksum_errors = 0;
  std::uint32_t length_errors = 0;
  // Monotonic time the PMS last woke. esp_timer starts at 0 on boot and the
  // sensor is powered from boot, so the default is the boot wake. take_frame
  // moves it when a frame ends a silence (#39). A future sleep control sets
  // it when it wakes the sensor.
  std::int64_t last_wake_mono_us = 0;
  bool present = false;
};
// True while the PMS is inside its warm-up window after the last wake. A
// clock reading earlier than the wake (a wake stamped after the snapshot
// time) counts as warming, so a row never reads valid before the window.
[[nodiscard]] constexpr bool pms_warming(std::int64_t now,
                                         std::int64_t last_wake_mono_us) {
  return embedded_sensor_codecs::plantower::warming(now, last_wake_mono_us,
                                                    kPmsWarmupUs);
}
// One checksum-valid frame that arrived at `at` on the board UART. The wake
// moves first, from the shared rule in pms_status.h, while the previous frame
// time still describes the silence before this frame. A sensor that lost its
// own power while the ESP32 kept running is then warming for kPmsWarmupUs.
constexpr void take_frame(PmsSnapshot &pms,
                          const embedded_sensor_codecs::plantower::Frame &frame,
                          std::int64_t at) {
  pms.last_wake_mono_us = embedded_sensor_codecs::plantower::wake_after_frame(
      pms.last_wake_mono_us, pms.present, pms.received_mono_us, at,
      kPmsRewakeAfterMs);
  pms.frame = frame;
  pms.received_mono_us = at;
  ++pms.frames;
  pms.present = true;
}
// The board LED state from poll_board in main.cpp. 0 is logging off or no
// card, 1 is a PMS that is silent for more than 5 s, warming or reporting an
// error, 2 is logging with a fresh, warm, error free frame. It reads
// latest.last_wake_mono_us like the row, so a sensor that came back after a
// silence is not green during its warm-up.
[[nodiscard]] constexpr unsigned indicator_state(bool logging, bool mounted,
                                                 const PmsSnapshot &pms,
                                                 std::int64_t now) {
  const bool fresh = pms.present && now - pms.received_mono_us <= 5000000LL;
  const bool warming = pms_warming(now, pms.last_wake_mono_us);
  return !logging || !mounted                               ? 0
         : !fresh || warming || pms.frame.sensor_error != 0 ? 1
                                                            : 2;
}
// The sensor_status codes. Each value is the status constant
// tools/plugin_contract.py generates from the pms5003t manifest, and the
// plugin gate fails when a generated header differs from its manifest. The
// board names stay because telemetry_classes.inc, the pinned reference collect
// and the tests spell the codes with them.
enum PmsStatus : std::int32_t {
  kPmsMissing = ossensor::pms5003t::kStatusMissing,
  kPmsWarming = ossensor::pms5003t::kStatusWarming,
  kPmsStale = ossensor::pms5003t::kStatusStale,
  kPmsSensorError = ossensor::pms5003t::kStatusSensorError,
  kPmsValid = ossensor::pms5003t::kStatusValid,
  kPmsModelMismatch = ossensor::pms5003t::kStatusModelMismatch,
  // Reserved for the PMS duty cycle (#39). The sensor is asleep through its
  // SET pin. No code path writes it yet.
  kPmsSleeping = ossensor::pms5003t::kStatusSleeping,
};

static_assert(kBatteryThresholds.external_power_mv == 4240 &&
                  kBatteryThresholds.external_power_hysteresis_mv == 20 &&
                  kBatteryThresholds.low_enter_mv == 3500 &&
                  kBatteryThresholds.critical_enter_mv == 3350 &&
                  kBatteryThresholds.hysteresis_mv == 75 &&
                  kBatteryThresholds.debounce_samples == 3 &&
                  kBatteryThresholds.settling_minutes == 60,
              "kConfiguration embeds these thresholds; update both");

// One classifier input from the basic and extended gauge reads. VCELL and
// SOC are each trusted only when their own read and range check passed, so
// a bad SOC never hides a low cell voltage.
inline opensensor::battery::Sample
battery_sample(std::int64_t now_ms,
               const embedded_sensor_codecs::Max17048Reading &reading,
               const embedded_sensor_codecs::Max17048Extended &ext) {
  opensensor::battery::Sample sample;
  sample.now_ms = now_ms;
  sample.vcell_ok = reading.vcell_valid();
  sample.millivolts = reading.millivolts;
  sample.soc_ok = reading.soc_valid();
  sample.raw_soc = reading.raw_soc;
  sample.crate_ok = ext.crate.ok;
  sample.crate_milli_percent_per_hour = ext.crate_milli_percent_per_hour();
  sample.status_ok = ext.status.ok;
  sample.reset_indicator =
      ext.status_bit(embedded_sensor_codecs::Max17048Extended::kStatusRi);
  return sample;
}

// The gauge mode of the POWER STATE line, for the discharge run of #61. No
// column holds it (decision 0008).
[[nodiscard]] constexpr const char *
gauge_mode_name(const embedded_sensor_codecs::Max17048Extended &ext) {
  return !ext.mode.ok ? "null" : ext.hibernating() ? "hibernate" : "active";
}

struct BatteryHealth {
  bool battery_installed = false; // explicit owner configuration only
  embedded_sensor_codecs::Max17048Reading reading{};
  embedded_sensor_codecs::Max17048Extended extended{};
  opensensor::battery::Assessment assessment{};
};

// Status legends of the code columns. telemetry_classes.inc names the same
// values for the board template (#85), and the static_assert below keeps the
// two equal. The legends are compile time checks only, the footer carries no
// code meanings (#88).
constexpr const char *kPmsStatusLegend =
    "0=missing,1=warming,2=stale,3=sensor-error,4=valid,5=model-mismatch,"
    "6=sleeping";
constexpr const char *kBatteryHealthStateLegend =
    "0=unknown,1=external-power-likely,2=ok,3=low,4=critical,5=settling; "
    "VCELL thresholds in acquisition.config are uncalibrated";
// sen6x_status and sps30_status.
constexpr const char *kSensirionStatusLegend =
    "0=missing,1=warming,2=stale,3=sensor-error,4=valid";

// classification:classes for the board template (#85), out of the dict
// digest like kSemantics.
static constexpr opensensor::semantics::Class kClasses[] = {
#define CLASS(column, value, name, nodata)                                     \
  {#column, static_cast<std::int64_t>(value), name, nodata},
#include "telemetry_classes.inc"
#undef CLASS
};
// Code columns with no classes. The two device status registers are bitmasks.
static constexpr std::string_view kClasslessColumns[] = {"sen6x_flags",
                                                         "sps30_flags"};
static_assert(opensensor::semantics::classes_complete(kSemantics, kClasses,
                                                      kClasslessColumns),
              "every code or boolean column needs telemetry_classes.inc rows");
static_assert(
    opensensor::semantics::matches_legend(kClasses, "sensor_status",
                                          kPmsStatusLegend) &&
        opensensor::semantics::matches_legend(kClasses, "battery_health_state",
                                              kBatteryHealthStateLegend) &&
        opensensor::semantics::matches_legend(kClasses, "sen6x_status",
                                              kSensirionStatusLegend) &&
        opensensor::semantics::matches_legend(kClasses, "sps30_status",
                                              kSensirionStatusLegend),
    "telemetry_classes.inc and the status legends differ");
// The clock sources this board writes, in code order. time_source rows
// must be exactly these, each named by opensensor::utc::source_name.
static constexpr std::int64_t kClockSources[] = {kClockNone, kClockHost,
                                                 kClockNetwork};
static_assert(
    opensensor::semantics::matches_codes(kClasses, "time_source", kClockSources,
                                         [](std::int64_t code) {
                                           return opensensor::utc::source_name(
                                               static_cast<std::int32_t>(code));
                                         }),
    "time_source classes must be the board's clock sources");

// opensensor:derived of the modelResult columns (#85). This board has none.
static constexpr std::span<const opensensor::semantics::Derived> kDerived{};
static_assert(opensensor::semantics::derived_complete(kFields, kSemantics,
                                                      kDerived),
              "every modelResult column needs one kDerived entry");

// Board template title and keywords (#85). The title names the board and its
// sensors by make and model. Keywords are generic search terms.
constexpr const char *kTemplateTitle =
    "Waveshare ESP32-S3-SIM7670G-4G V2.0 with Plantower PMS5003T, Sensirion "
    "SEN63C, Sensirion SPS30 and Analog Devices MAX17048";
static constexpr std::string_view kTemplateKeywords[] = {
    "air quality",     "particulate matter", "PM2.5",          "carbon dioxide",
    "air temperature", "relative humidity",  "low-cost sensor"};
// Footer template href (#88, #89). The published template of this dict at
// the commit that last wrote it, whose bytes hash to kDescriptorSha256. It is
// outside the template, so pinning it never moves desc. Written by
// `pixi run pin-uris` after the template commit, checked by pinned-uris-test.
// A PR that moves dict or desc lands with a merge commit so that commit stays
// on main. Every other PR squashes.
constexpr const char *kTemplateHref =
    "https://raw.githubusercontent.com/walkthru-earth/"
    "opensensor-space-firmware/"
    "b50f93e510163cd7d151db253d67b0e0cde55852/"
    "docs/shared/templates/waveshare-esp32-s3-sim7670g/"
    "af5cb12e6541840adcf96908b8c48766f564d10306617aa93329a6cb86492b1c.json";
static_assert(opensensor::pinned::names_template(kTemplateHref,
                                                 "waveshare-esp32-s3-sim7670g",
                                                 kDictionarySha256),
              "kTemplateHref is the published template of this dict at a "
              "full commit");
} // namespace contract
} // namespace telemetry
