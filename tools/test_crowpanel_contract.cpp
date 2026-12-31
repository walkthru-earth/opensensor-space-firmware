#include "../firmware/esp-idf-crowpanel-epaper/logger/restore_order.h"
#include "../firmware/esp-idf-crowpanel-epaper/logger/sensor_modules.h"
#include "../firmware/esp-idf-crowpanel-epaper/logger/telemetry_contract.h"
#include "board_template.h"
#include "contract_rows.h"
#include "epaper_probe_test.h"
#include "epaper_ui/ui_model.h"
#include "footer_fixture.h"
#include "live_sample.h"
#include "live_widest.h"
#include <lz4_codec.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <os_logger_cadence.h>
#include <os_logger_footer.h>
#include <os_logger_live.h>
#include <os_logger_sensors.h>

using namespace telemetry;
using namespace telemetry::contract;
namespace sen63c = ossensor::sen63c;

// The e-paper UI reserves digit cells for the widest value the board can
// hand it, so its ranges follow the board's T and RH limits (#169) and the
// largest PM and CO2 words the SEN63C decode passes.
namespace ui = opensensor::ui;
static_assert(ui::info(ui::Metric::Temp).lowest ==
              board_modules::kTemperatureMinC);
static_assert(ui::info(ui::Metric::Temp).highest ==
              board_modules::kTemperatureMaxC);
static_assert(ui::info(ui::Metric::Rh).lowest ==
              board_modules::kHumidityMinPercent);
static_assert(ui::info(ui::Metric::Rh).highest ==
              board_modules::kHumidityMaxPercent);
static_assert(*embedded_sensor_codecs::Sen6x::decode_sen63c(
                   {0xFFFE, 0xFFFE, 0xFFFE, 0xFFFE, 0, 0, 0x7FFE})
                   .pm25_ug_m3 == ui::info(ui::Metric::Pm25).highest);
static_assert(*embedded_sensor_codecs::Sen6x::decode_sen63c(
                   {0xFFFE, 0xFFFE, 0xFFFE, 0xFFFE, 0, 0, 0x7FFE})
                   .co2_ppm == ui::info(ui::Metric::Co2).highest);

// The chart restore finds its columns by name. A name that is not in the table
// gives an empty chart after a reboot and no error (decision 0008).
namespace restore = opensensor::crowpanel::restore_order;
static_assert(
    std::ranges::all_of(restore::kMetricColumns, [](std::string_view name) {
      const auto index = oslogger::find_field(kFields, name);
      return index < field_count &&
             (kFields[index].type == PhysicalType::Float ||
              kFields[index].type == PhysicalType::Int32);
    }));
static_assert(kFields[oslogger::find_field(kFields, restore::kTimeColumn)]
                  .type == PhysicalType::Int64);

namespace {
bool sink(void *context, const std::uint8_t *bytes, std::size_t count) {
  return std::fwrite(bytes, 1, count, static_cast<FILE *>(context)) == count;
}

constexpr std::int64_t kStart = 1000000;
constexpr std::int64_t kNow = kStart + 2 * kSen6xPmWarmupUs;

// A measuring SEN63C with a fresh result at `now`, every value in range.
board_modules::Sen63cSnapshot measuring(std::int64_t now) {
  board_modules::Sen63cSnapshot s{};
  s.present = true;
  std::snprintf(s.model.data(), s.model.size(), "SEN63C");
  std::snprintf(s.firmware.data(), s.firmware.size(), "4.0");
  s.measuring = true;
  s.start_mono_us = now - 2 * kSen6xPmWarmupUs;
  s.has_values = true;
  s.received_mono_us = now - 250000;
  s.values.pm1_ug_m3 = 1.2F;
  s.values.pm25_ug_m3 = 3.4F;
  s.values.pm4_ug_m3 = 5.6F;
  s.values.pm10_ug_m3 = 7.8F;
  s.values.temperature_c = -3.7F;
  s.values.relative_humidity_percent = 63.4F;
  s.values.co2_ppm = std::int16_t{612};
  s.has_device_status = true;
  return s;
}

// Widest values a real producer writes while each key is valid. The
// microsecond `utc` takes INT64_MAX so no date horizon is assumed, 19 digits,
// and `seq` the INT32 maximum. `st` is one digit, so null is its widest. A
// mass is a u16 tenth below the 0xFFFF sentinel. `t` is clamped to -40..80 and
// `rh` to 0..100 by reading_of(). `co2` is a signed int16, so -32768 prints
// widest.
constexpr livewidest::Widest kWidest[] = {
    {"utc", std::numeric_limits<std::int64_t>::max(), 0.0F},
    {"seq", std::numeric_limits<std::int32_t>::max(), 0.0F},
    {"st", 4, 0.0F},
    {"pm1", 0, 6553.4F},
    {"pm25", 0, 6553.4F},
    {"pm10", 0, 6553.4F},
    {"pm4", 0, 6553.4F},
    {"t", 0, -40.0F},
    {"rh", 0, 100.0F},
    {"co2", -32768, 0.0F},
};
// Measured 2026-12-23 with every declared key present, a one digit code
// counted as null since null is wider, and each float at its field's
// decimals (all print one). 480 bytes is the most one BLE JSON value takes.
// The all null object is what the board sends on overflow. A change here means
// a LIVE key, its widest value or its decimals changed, update the numbers.
constexpr std::size_t kWidestLiveBytes = 142;
constexpr std::size_t kAllNullLiveBytes = 109;
void assert_live_keys(const oslogger::Field *table, std::size_t count) {
  const auto bytes = livewidest::measure(table, count, kWidest);
  const auto nulls = livewidest::all_null(table, count);
  if (bytes != kWidestLiveBytes || nulls != kAllNullLiveBytes) {
    std::fprintf(stderr, "LIVE widest %zu bytes, all null %zu bytes\n", bytes,
                 nulls);
    std::abort();
  }
  assert(bytes <= ble::kMaxJson && nulls <= ble::kMaxJson);
}

void assert_status_gates() {
  using namespace board_modules;
  // Missing until the sensor answers and runs.
  board_modules::Sen63cSnapshot none{};
  assert(status_of(none, kNow) == sen63c::kStatusMissing);
  auto stopped = measuring(kNow);
  stopped.measuring = false;
  assert(status_of(stopped, kNow) == sen63c::kStatusMissing);
  const auto idle = reading_of(stopped, kNow);
  assert(!idle.temperature_c && !idle.since_start_s && idle.device_status);
  // Warm-up runs from the last start, and a start after the row warms.
  auto s = measuring(kNow);
  s.start_mono_us = kNow - kSen6xPmWarmupUs + 1;
  assert(status_of(s, kNow) == sen63c::kStatusWarming);
  s.start_mono_us = kNow - kSen6xPmWarmupUs;
  assert(status_of(s, kNow) == sen63c::kStatusValid);
  s.start_mono_us = kNow + 1;
  assert(status_of(s, kNow) == sen63c::kStatusWarming);
  assert(!reading_of(s, kNow).since_start_s);
  // RH and T read through the PM warm-up.
  s.start_mono_us = kNow - 1000000;
  const auto warm = reading_of(s, kNow);
  assert(warm.temperature_c && warm.relative_humidity_percent &&
         !warm.pm25_ug_m3 && !warm.co2_ppm && warm.since_start_s == 1U);
  // Stale after kSen6xStaleAfterUs, inclusive edge still fresh.
  s = measuring(kNow);
  s.received_mono_us = kNow - kSen6xStaleAfterUs;
  assert(status_of(s, kNow) == sen63c::kStatusValid);
  s.received_mono_us = kNow - kSen6xStaleAfterUs - 1;
  assert(status_of(s, kNow) == sen63c::kStatusStale);
  assert(!reading_of(s, kNow).temperature_c);
  // A result stamped after the row is fresh.
  s.received_mono_us = kNow + 5;
  assert(status_of(s, kNow) == sen63c::kStatusValid);
  // A PM error keeps RH and T, an RHT error drops them, a fan speed warning
  // is no error.
  s = measuring(kNow);
  s.device_status = embedded_sensor_codecs::Sen6xStatus::kPmError;
  auto r = reading_of(s, kNow);
  assert(r.status == sen63c::kStatusSensorError && r.temperature_c &&
         !r.pm25_ug_m3 && r.device_status == 0x800U);
  s.device_status = embedded_sensor_codecs::Sen6xStatus::kRhtError;
  r = reading_of(s, kNow);
  assert(r.status == sen63c::kStatusSensorError && !r.temperature_c &&
         !r.relative_humidity_percent);
  s.device_status = embedded_sensor_codecs::Sen6xStatus::kFanSpeedWarning;
  assert(status_of(s, kNow) == sen63c::kStatusValid);
  // Range gates null one value, never the row.
  s = measuring(kNow);
  s.values.relative_humidity_percent = 100.1F;
  s.values.temperature_c = 80.0F;
  r = reading_of(s, kNow);
  assert(r.status == sen63c::kStatusValid && !r.relative_humidity_percent &&
         r.temperature_c == 80.0F && r.pm25_ug_m3 == 3.4F);
  s.values.temperature_c = -40.1F;
  assert(!reading_of(s, kNow).temperature_c);
  // A sentinel value stays null.
  s = measuring(kNow);
  s.values.co2_ppm.reset();
  s.values.pm4_ug_m3.reset();
  r = reading_of(s, kNow);
  assert(!r.co2_ppm && !r.pm4_ug_m3 && r.pm10_ug_m3);
}

// The module writes only its columns, and collect restarts the status
// latch from the newest read so a cleared error reaches one row.
void assert_module() {
  board_modules::Sen63cSnapshot snapshot = measuring(kNow);
  constinit static board_modules::Sources sources{};
  sources.sensor = &snapshot;
  static constexpr auto kTable = board_modules::table(sources);
  static_assert(kTable[0].procedure == sen63c::kProcedure);
  snapshot.device_status = embedded_sensor_codecs::Sen6xStatus::kPmError;
  snapshot.device_status_latest = 0;
  Sample first{}, second{};
  board_modules::collect(kTable, first, kNow);
  assert(first.data[sensor_status] == sen63c::kStatusSensorError &&
         first.data[sensor_flags] == 0x800);
  assert(sources.last.status == sen63c::kStatusSensorError);
  board_modules::collect(kTable, second, kNow);
  assert(second.data[sensor_status] == sen63c::kStatusValid &&
         second.data[sensor_flags] == 0 && second.valid[co2_ppm] &&
         second.data[co2_ppm] == 612);
  for (std::size_t i = 0; i < field_count; ++i) {
    const bool own = kFields[i].procedure == std::string_view{"sen63c"};
    assert(own || !second.valid[i]);
  }
}

// The sen63c init (#17). init_all starts the sensor only on a bus the
// board started, and maps each failure to its manifest init error.
int sensor_starts = 0;
bool sensor_answers = true;
bool fake_start_sensor() {
  ++sensor_starts;
  return sensor_answers;
}
void assert_module_init() {
  constinit static board_modules::Sources sources{.start_sensor =
                                                      fake_start_sensor};
  static constexpr auto kTable = board_modules::table(sources);
  const auto no_bus = ossensor::init_module(kTable[0]);
  assert(!no_bus && sensor_starts == 0 &&
         no_bus.error() ==
             ossensor::init_error(sen63c::InitError::bus_unavailable));
  sources.bus_ready = true;
  ossensor::init_all(kTable);
  assert(sensor_starts == 1);
  sensor_answers = false;
  const auto absent = ossensor::init_module(kTable[0]);
  assert(!absent && sensor_starts == 2 &&
         absent.error() == ossensor::init_error(sen63c::InitError::absent));
}

void assert_gates() {
  assert_status_gates();
  assert_module();
  assert_module_init();
  epaperprobe::check();
  contractrows::check_apply_clock();
}

// The synthetic snapshot of row i. Rows 0 to 7 each exercise one gate, the
// rest are valid. Row 7 has bit 31 of the status register, which the INT32
// column must keep.
board_modules::Sen63cSnapshot snapshot_for(std::size_t i, std::int64_t now) {
  auto s = measuring(now);
  switch (i) {
  case 0:
    s = {};
    break;
  case 1:
    s.start_mono_us = now - 1000000;
    break;
  case 2:
    s.received_mono_us = now - kSen6xStaleAfterUs - 1;
    break;
  case 3:
    s.device_status = embedded_sensor_codecs::Sen6xStatus::kPmError;
    break;
  case 4:
    s.device_status = embedded_sensor_codecs::Sen6xStatus::kRhtError;
    break;
  case 5:
    s.values.relative_humidity_percent = 101.0F;
    break;
  case 6:
    s.values.co2_ppm.reset();
    break;
  case 7:
    s.device_status = 0x80000001U;
    break;
  default:
    break;
  }
  return s;
}

// The footer `sensors` as collect() reports them, each_sensor on a snapshot.
const footerfixture::Setup &setup() {
  static const auto result = [] {
    footerfixture::Setup found;
    const auto keep = [&found](const oslogger::SensorReport &sensor) {
      footerfixture::report(found.sensors, sensor);
    };
    board_modules::each_sensor(board_modules::Sen63cSnapshot{}, keep);
    assert(found.sensors.entries().empty()); // nothing answered
    board_modules::each_sensor(measuring(kNow), keep);
    return found;
  }();
  return result;
}
} // namespace

namespace {
// The board template (#85) from the board tables, and the bytes the firmware
// embeds. tools/board_template.py compares the two and hashes the embedded
// bytes as desc.
std::string board_template() {
  const boardtemplate::Board board{
      .id = kSchemaName,
      .title = kTemplateTitle,
      .keywords = kTemplateKeywords,
      .dictionary_href = kDictionaryUri,
      .dict = kDictionarySha256,
      .sample_interval_ms = oslogger::cadence::kDefaultSampleIntervalMs,
      .proto_min = ble::kProtocolVersion,
  };
  return boardtemplate::build(board, kFields, kSemantics, kClasses, kDerived);
}
bool template_mode(const char *mode) {
  if (std::strcmp(mode, "template") == 0) {
    const auto text = board_template();
    std::fwrite(text.data(), 1, text.size(), stdout);
    return true;
  }
  if (std::strcmp(mode, "embedded") == 0) {
    std::fwrite(kTemplateJson, 1, sizeof(kTemplateJson) - 1, stdout);
    return true;
  }
  return false;
}
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && template_mode(argv[1]))
    return 0;
  if (argc == 2 && std::strcmp(argv[1], "dictionary") == 0) {
    std::printf("{\"schema\":\"%s\",\"schema_version\":%d,"
                "\"dictionary\":\"%s\",\"firmware\":\"%s\",\"sha256\":\"%s\","
                "\"uri\":\"%s\",\"descriptor_sha256\":\"%s\",\"fields\":[",
                kSchemaName, int(kSchemaVersion), kDictionaryVersion, kFirmware,
                kDictionarySha256, kDictionaryUri, kDescriptorSha256);
    for (std::size_t i = 0; i < field_count; ++i) {
      const auto &field = kFields[i];
      std::printf(
          "%s{\"name\":\"%s\",\"type\":%u,\"procedure\":\"%s\","
          "\"unit\":\"%s\",\"validity\":\"%s\",\"property\":\"%s\","
          "\"field_id\":%ld,\"live\":\"%s\",\"decimals\":%u}",
          i ? "," : "", field.name, unsigned(field.type), field.procedure,
          field.unit, field.validity, field.property_uri, long(field.field_id),
          field.live_key ? field.live_key : "", unsigned(field.decimals));
    }
    std::puts("]}");
    return 0;
  }
  assert_live_keys(kFields, field_count);
  if (argc == 2 && std::strcmp(argv[1], "live") == 0) {
    livesample::print(kFields, field_count);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "footer") == 0) {
    footerfixture::print(setup());
    return 0;
  }
  if (argc != 4 && argc != 5)
    return 2;
  assert_gates();
  const bool located = argc == 5 && std::strcmp(argv[4], "located") == 0;
  const bool compressed = std::strcmp(argv[2], "lz4") == 0;
  const bool corrected = std::strcmp(argv[3], "corrected") == 0;
  static contractrows::Row rows[contractrows::kRows]{};
  Column columns[field_count]{};
  static Workspace workspace{};
  Lz4Workspace lz4{};
  const auto compression = lz4.configuration();
  for (std::size_t i = 0; i < contractrows::kRows; ++i) {
    contractrows::write(rows[i], i, located, corrected);
    const auto now = contractrows::mono_us(i);
    board_modules::write_sen63c(
        rows[i], board_modules::reading_of(snapshot_for(i, now), now));
  }
  contractrows::check_self_test(rows[0], rows[8]);
  prepare_columns(columns, rows);
  FILE *file = std::fopen(argv[1], "wb");
  if (!file)
    return 3;
  Writer writer;
  auto result = writer.begin(sink, file, workspace, columns, field_count,
                             compressed ? &compression : nullptr);
  if (result.ok)
    result = writer.row_group(90, sequence);
  // The two footer keys the logger writes, built by the firmware code. geo
  // takes its bbox from the rows written, so it follows the row group.
  static char json[oslogger::footer::kMaxJsonBytes + 1];
  static char geo[oslogger::footer::kMaxGeoJsonBytes + 1];
  const auto metadata = oslogger::footer::metadata(
      footerfixture::build(json, setup(), 1, compressed,
                           contractrows::clock_of(rows)),
      footerfixture::geo(geo, writer, geometry), true);
  if (result.ok)
    result = writer.finish(metadata.entries.data(), metadata.count, kFirmware,
                           kCreatedBy);
  const bool closed = std::fclose(file) == 0;
  return result.ok && closed ? 0 : 4;
}
