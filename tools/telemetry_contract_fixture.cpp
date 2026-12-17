#include "../firmware/common/src/lz4_codec.h"
#include "../firmware/esp-idf-cores3/bringup/power_registers.h"
#include "../firmware/esp-idf-cores3/bringup/telemetry_contract.h"

#include "board_template.h"
#include "footer_fixture.h"
#include "live_sample.h"
#include "live_widest.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <os_gnss.h>
#include <os_logger_cadence.h>
#include <os_logger_footer.h>
#include <os_logger_live.h>
#include <os_logger_location.h>

using namespace telemetry;
using namespace telemetry::contract;

// CoreS3 power columns (#166). A failed register read leaves its column null,
// never a fabricated 0, and a good read decodes as M5Unified did.
namespace power_rows {
using namespace telemetry::power;
constexpr Byte ok(std::uint8_t value) { return {.ok = true, .value = value}; }
constexpr Word14 ok14(std::int32_t mv) {
  return {.ok = true,
          .high = static_cast<std::uint8_t>(mv >> 8),
          .low = static_cast<std::uint8_t>(mv & 0xFF)};
}
// Every read fails, as with a stuck bus. All five columns are null.
constexpr Reading failed = decode(Registers{});
static_assert(!failed.vbus_mv && !failed.battery_mv &&
              !failed.battery_percent && !failed.external_5v &&
              !failed.usb_output && !failed.vbus_good);
// A normal row on USB with a charged cell and both outputs on.
constexpr Reading normal =
    decode({.status = ok(kVbusGood),
            .vbus = ok14(5012),
            .battery = ok14(4105),
            .level = ok(87),
            .port0 = ok(kExternal5vBit | kUsbOutputBit)});
static_assert(normal.vbus_mv == 5012 && normal.battery_mv == 4105 &&
              normal.battery_percent == 87 && normal.external_5v == true &&
              normal.usb_output == true && normal.vbus_good == true);
// Each expander bit drives only its own output.
constexpr Reading only_5v = decode({.status = {},
                                    .vbus = {},
                                    .battery = {},
                                    .level = {},
                                    .port0 = ok(kExternal5vBit)});
constexpr Reading only_usb = decode({.status = {},
                                     .vbus = {},
                                     .battery = {},
                                     .level = {},
                                     .port0 = ok(kUsbOutputBit)});
static_assert(only_5v.external_5v == true && only_5v.usb_output == false &&
              only_usb.external_5v == false && only_usb.usb_output == true);
// Real off states stay real values, not null.
constexpr Reading off = decode({.status = ok(0),
                                .vbus = {},
                                .battery = ok14(3700),
                                .level = ok(0),
                                .port0 = ok(0)});
static_assert(off.vbus_mv == 0 && off.battery_percent == 0 &&
              off.external_5v == false && off.usb_output == false &&
              off.vbus_good == false);
// External power for the battery stop (#167). VBUS good counts only with the
// USB OTG output read as off, since that output drives VBUS from the cell.
static_assert(external_power_of(normal) == std::nullopt);
static_assert(external_power_of(off) == false);
static_assert(external_power_of(decode({.status = ok(kVbusGood),
                                        .vbus = {},
                                        .battery = {},
                                        .level = {},
                                        .port0 = ok(kExternal5vBit)})) == true);
static_assert(external_power_of(decode({.status = ok(kVbusGood),
                                        .vbus = {},
                                        .battery = {},
                                        .level = {},
                                        .port0 = {}})) == std::nullopt);
static_assert(external_power_of(failed) == std::nullopt);
// VBUS good stays known when only its ADC read failed (#167).
static_assert(decode({.status = ok(kVbusGood),
                      .vbus = {},
                      .battery = {},
                      .level = {},
                      .port0 = {}})
                  .vbus_good == true);
// VBUS good but its ADC read failed, and an ADC near full scale.
static_assert(!vbus_mv_of(ok(kVbusGood), {}));
static_assert(vbus_mv_of(ok(kVbusGood), ok14(kAdcInvalidMin)) == 0 &&
              vbus_mv_of(ok(kVbusGood), ok14(kAdcInvalidMin - 1)) ==
                  kAdcInvalidMin - 1);
// The status read failed, so VBUS is unknown even with a good ADC word.
static_assert(!vbus_mv_of({}, ok14(5000)));
// battery_mv outside its plausible range is null, the edges are kept.
static_assert(!battery_mv_of(ok14(0)) &&
              !battery_mv_of(ok14(kBatteryMinMv - 1)) &&
              !battery_mv_of(ok14(kBatteryMaxMv + 1)) &&
              battery_mv_of(ok14(kBatteryMinMv)) == kBatteryMinMv &&
              battery_mv_of(ok14(kBatteryMaxMv)) == kBatteryMaxMv);
// The fuel gauge byte above 100 (a negative int8) is null.
static_assert(battery_percent_of(ok(100)) == 100 &&
              !battery_percent_of(ok(101)) && !battery_percent_of(ok(0xFF)));
// Only the 14 ADC bits count.
static_assert(raw14({.ok = true, .high = 0xFF, .low = 0xFF}) == kAdcFullScale);
// The battery gate is the plausible range telemetry_semantics.inc declares.
constexpr const opensensor::semantics::Column *battery_semantics =
    opensensor::semantics::find_column(kSemantics, "battery_mv");
static_assert(
    battery_semantics != nullptr &&
    opensensor::semantics::decimal_value(battery_semantics->plausible_min) ==
        kBatteryMinMv &&
    opensensor::semantics::decimal_value(battery_semantics->plausible_max) ==
        kBatteryMaxMv);
// DIAG and device page text. Absent is null or --, a real 0 stays 0 (#199).
constexpr bool text_is(const char *a, const char *b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}
static_assert(text_is(bool_text(std::nullopt, "on", "off", "null"), "null") &&
              text_is(bool_text(true, "on", "off", "null"), "on") &&
              text_is(bool_text(false, "on", "off", "null"), "off"));
inline void check_int_text() {
  IntText buffer;
  assert(std::strcmp(int_text(std::nullopt, buffer, "--"), "--") == 0);
  assert(std::strcmp(int_text(0, buffer, "--"), "0") == 0);
  assert(std::strcmp(int_text(5012, buffer, "null"), "5012") == 0);
  assert(std::strcmp(int_text(-2147483647 - 1, buffer, "null"),
                     "-2147483648") == 0);
}
} // namespace power_rows

namespace {
bool sink(void *context, const std::uint8_t *bytes, std::size_t count) {
  return std::fwrite(bytes, 1, count, static_cast<FILE *>(context)) == count;
}
} // namespace

namespace {
// Every board LIVE key must be accepted by begin(), and a row with every LIVE
// key valid at its widest real value must still fit one BLE JSON value.
// Widest values a real producer writes while each key is valid. INT64
// counters and the microsecond `utc` take INT64_MAX so no uptime or date
// horizon is assumed, 19 digits.
// Status codes are one digit and PMS words are u16.
constexpr std::int64_t kI64 = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kU16 = 65535;
// `imu_t` is BMI270 int16/512 + 23, so -41.0 is its widest. `vbus` and
// `bat` are M5Unified int16_t mV. `chg` is ChargingStatus (0..2), mapped
// from M5Unified getChargeState() in telemetry_logger.cpp. `t` and `rh`
// have no producer yet (sht20_unresolved). They take a signed int16 deci
// degree and 100.0 so a future sensor cannot push the row over silently.
// `lst` is the LTR-553 status code, 0..4, so null is its widest.
constexpr livewidest::Widest kWidest[] = {
    {"seq", kI64, 0.0F},  {"mono", kI64, 0.0F},   {"utc", kI64, 0.0F},
    {"pms", 9, 0.0F},     {"c1", kU16, 0.0F},     {"c25", kU16, 0.0F},
    {"c10", kU16, 0.0F},  {"pm1", kU16, 0.0F},    {"pm25", kU16, 0.0F},
    {"pm10", kU16, 0.0F}, {"n03", kU16, 0.0F},    {"n05", kU16, 0.0F},
    {"n1", kU16, 0.0F},   {"n25", kU16, 0.0F},    {"n5", kU16, 0.0F},
    {"n10", kU16, 0.0F},  {"imu_t", 0, -41.0F},   {"als", kU16, 0.0F},
    {"lst", 4, 0.0F},     {"vbus", -32768, 0.0F}, {"bat", -32768, 0.0F},
    {"pct", 100, 0.0F},   {"chg", 2, 0.0F},       {"t", 0, -3276.8F},
    {"rh", 0, 100.0F},
};
// Measured 2026-11-18 with every declared key present, a one digit code or
// a 100 percent counted as null since null is wider, and each float at its
// field's decimals (t prints two). The widest object is 344 bytes, 480 - 344 =
// 136 bytes of headroom. The all-null object sent on overflow is 276 bytes. A
// change here means a LIVE key, its widest value or its decimals changed,
// update the numbers.
constexpr std::size_t kWidestLiveBytes = 344;
constexpr std::size_t kAllNullLiveBytes = 276;
void assert_live_keys(const oslogger::Field *table, std::size_t count) {
  const auto bytes = livewidest::measure(table, count, kWidest);
  const auto nulls = livewidest::all_null(table, count);
  assert(bytes <= ble::kMaxJson);
  assert(bytes == kWidestLiveBytes);
  assert(nulls <= ble::kMaxJson);
  assert(nulls == kAllNullLiveBytes);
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

// One PMS status rule for the row, the screen and the MEAS line (#165, #169).
// Warm-up runs from the last wake, boot (0) until a frame ends a silence
// (#39). A frame silent for 2^32 ms plus 1 s is stale. The old uint32 ms clock
// in main.cpp wrapped that age to 1 s, a fresh frame.
constexpr std::int64_t kSilentUs = ((std::int64_t{1} << 32) + 1000) * 1000;
static_assert(pms_status_of(false, 60000000, 0, 0, 0) == kPmsMissing);
static_assert(pms_status_of(true, kPmsWarmupUs - 1, kPmsWarmupUs - 2, 0, 0) ==
              kPmsWarming);
static_assert(pms_status_of(true, kPmsWarmupUs - 1, 0, 0, 3) == kPmsWarming);
static_assert(pms_status_of(true, kPmsWarmupUs, kPmsWarmupUs - 100, 0, 0) ==
              kPmsValid);
static_assert(pms_status_of(true, 60000000, 55000000, 0, 0) == kPmsValid);
static_assert(pms_status_of(true, 60000000, 54999000, 0, 0) == kPmsStale);
static_assert(pms_status_of(true, 60000000, 59000000, 0, 3) == kPmsSensorError);
static_assert(pms_status_of(true, 5000000 + kSilentUs, 5000000, 0, 0) ==
              kPmsStale);
// A real wake stamp (#39). The window runs from the wake, valid at exactly
// kPmsWarmupUs after it, and a wake after the row time is warming.
constexpr std::int64_t kWokeUs = 3600000000LL;
static_assert(pms_status_of(true, kWokeUs, kWokeUs, kWokeUs, 0) == kPmsWarming);
static_assert(pms_status_of(true, kWokeUs + kPmsWarmupUs - 1,
                            kWokeUs + kPmsWarmupUs - 2, kWokeUs,
                            0) == kPmsWarming);
static_assert(pms_status_of(true, kWokeUs + kPmsWarmupUs,
                            kWokeUs + kPmsWarmupUs - 100, kWokeUs,
                            0) == kPmsValid);
static_assert(pms_status_of(true, kWokeUs - 1, kWokeUs - 2, kWokeUs, 0) ==
              kPmsWarming);
// The board rule main.cpp runs for each frame. A gap of more than
// kPmsRewakeAfterMs (the stale limit) after an earlier frame is a new wake.
// The first frame and a gap the row does not call stale keep the wake.
static_assert(kPmsRewakeAfterMs == kPmsStaleAfterMs);
static_assert(pms_wake_after_frame(0, false, 0, 40000000) == 0);
static_assert(pms_wake_after_frame(0, true, 60000000, 65000999) == 0);
static_assert(pms_wake_after_frame(0, true, 60000000, 65001000) == 65001000);
static_assert(pms_wake_after_frame(65001000, true, 65001000, 66001000) ==
              65001000);
// A sensor that went quiet at 60 s and came back at 70.5 s while the CoreS3
// kept running. Its fresh frames read warming for 30 s, then valid.
constexpr std::int64_t kBackUs = 70500000;
constexpr std::int64_t kRewoke =
    pms_wake_after_frame(0, true, 60000000, kBackUs);
static_assert(kRewoke == kBackUs);
static_assert(pms_status_of(true, 70000000, 60000000, 0, 0) == kPmsStale);
static_assert(pms_status_of(true, kBackUs + 9500000, kBackUs + 9000000, kRewoke,
                            0) == kPmsWarming);
static_assert(pms_status_of(true, kBackUs + kPmsWarmupUs - 1,
                            kBackUs + kPmsWarmupUs - 500000, kRewoke,
                            0) == kPmsWarming);
static_assert(pms_status_of(true, kBackUs + kPmsWarmupUs,
                            kBackUs + kPmsWarmupUs - 500000, kRewoke,
                            0) == kPmsValid);
static_assert(static_cast<std::uint32_t>(kSilentUs / 1000) == 1000);
static_assert(pms_status_name(kPmsMissing) == "missing" &&
              pms_status_name(kPmsWarming) == "warming" &&
              pms_status_name(kPmsStale) == "stale" &&
              pms_status_name(kPmsSensorError) == "sensor-error" &&
              pms_status_name(kPmsValid) == "valid" &&
              pms_status_name(static_cast<PmsStatus>(9)) == "unknown");
} // namespace

// Row equality of the CoreS3 module collect, cores3_collect_equality.cpp.
int cores3_collect_equality();

int main(int argc, char **argv) {
  power_rows::check_int_text();
  assert_live_keys(kFields, field_count);
  if (argc == 2 && template_mode(argv[1]))
    return 0;
  if (argc == 2 && std::strcmp(argv[1], "collect") == 0)
    return cores3_collect_equality();
  if (argc == 2 && std::strcmp(argv[1], "live") == 0) {
    livesample::print(kFields, field_count);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "footer") == 0) {
    footerfixture::print();
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "dictionary") == 0) {
    std::printf("{\"schema\":\"%s\",\"schema_version\":%d,"
                "\"dictionary\":\"%s\",\"firmware\":\"%s\",\"sha256\":\"%s\","
                "\"uri\":\"%s\",\"descriptor_sha256\":\"%s\",\"fields\":[",
                kSchemaName, int(kSchemaVersion), kDictionaryVersion, kFirmware,
                kDictionarySha256, kDictionaryUri, kDescriptorSha256);
    for (std::size_t i = 0; i < field_count; ++i) {
      const auto &f = kFields[i];
      // Dictionary tokens are compile-time literals, validated by the host.
      std::printf("%s{\"name\":\"%s\",\"type\":%u,\"procedure\":\"%s\","
                  "\"unit\":\"%s\",\"validity\":\"%s\",\"property\":\"%s\","
                  "\"field_id\":%zu,\"live\":\"%s\",\"decimals\":%u}",
                  i ? "," : "", f.name, unsigned(f.type), f.procedure, f.unit,
                  f.validity, f.property_uri, i + 1,
                  f.live_key ? f.live_key : "", unsigned(f.decimals));
    }
    std::puts("]}");
    return 0;
  }
  if (argc != 4 && argc != 5)
    return 2;
  const bool located = argc == 5 && std::strcmp(argv[4], "located") == 0;
  const bool compressed = std::strcmp(argv[2], "lz4") == 0;
  const bool anchored = std::strcmp(argv[3], "anchored") == 0;
  oslogger::LocationSample<Sample> rows[90]{};
  const config::LocationSettings location =
      located ? config::LocationSettings{0x8828308281fffffULL, 8, "US"}
              : config::LocationSettings{};
  Column columns[field_count]{};
  Workspace workspace{};
  Lz4Workspace lz4{};
  const auto compression = lz4.configuration();
  for (std::size_t i = 0; i < 90; ++i) {
    auto &row = rows[i];
    row.location = location;
    // The production path of collect(), with no receiver fix.
    const auto chosen =
        opensensor::gnss::select_location(row.location, std::nullopt, 0);
    oslogger::apply_cell(
        row, chosen.cell, chosen.source,
        {h3_cell_id, h3_resolution, location_source, geometry});
    const auto now = std::int64_t(20000000 + i * 10000000);
    row.integer(schema_version, kSchemaVersion);
    row.counter(sequence, i);
    row.counter(monotonic_us, now);
    row.counter(scheduled_us, now - 123);
    row.counter(sample_jitter_us, 123);
    apply_clock(row, now, 15000000, 1788890000000000000LL, anchored ? 1 : 0);
    row.counter(collection_completed_mono_us, now + 1234);
    if (i > 0) {
      row.counter(pms_received_mono_us, now - 250000);
      row.counter(pms_age_ms, 250);
      row.integer(pms_status, 4);
      for (std::size_t j = 0; j < 12; ++j)
        row.integer(static_cast<Field>(pm1_cf1_ug_m3 + j), i + j);
    } else
      row.integer(pms_status, 0);
    row.number(accel_x_g, 0.125F);
    row.number(ambient_temperature_c, std::numeric_limits<float>::quiet_NaN());
    assert(!row.valid[ambient_temperature_c]);
    assert(!row.valid[battery_current_ma]);
  }
  // A new anchor must not change a previously captured row.
  Sample corrected{};
  const auto old_utc = rows[1].data[event_time_utc_us];
  apply_clock(corrected, 30000000, 25000000, 1788889000000000000LL, 2);
  assert(corrected.data[clock_epoch] == 2);
  assert(corrected.data[event_time_utc_us] == 1788889005000000LL);
  assert(rows[1].data[event_time_utc_us] == old_utc);
  // An RTC-restored anchor is dated like a host one but carries code 2; with
  // no anchor the source code is ignored and the status stays 0.
  Sample restored{}, unanchored{};
  apply_clock(restored, 30000000, 25000000, 1788889000000000000LL, 1,
              kClockRtc);
  assert(restored.data[clock_status] == kClockRtc);
  assert(restored.data[clock_epoch] == 1);
  assert(restored.data[event_time_utc_us] == 1788889005000000LL);
  Sample network{};
  apply_clock(network, 30000000, 25000000, 1788889000123456000LL, 2,
              kClockNetwork);
  assert(network.data[clock_status] == kClockNetwork);
  assert(network.valid[event_time_utc_us] &&
         network.data[event_time_utc_us] == 1788889005123456LL);
  assert(network.valid[clock_anchor_mono_us] &&
         network.valid[clock_anchor_utc_us]);
  apply_clock(unanchored, 30000000, 0, 0, 0, kClockRtc);
  assert(unanchored.data[clock_status] == kClockNone);
  assert(!unanchored.valid[event_time_utc_us]);
  prepare_columns(columns, rows);
  FILE *file = std::fopen(argv[1], "wb");
  if (!file)
    return 3;
  // Same calls as the logger: one row group per 90-row batch, rows ascending
  // by sequence, firmware identity in created_by.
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
      footerfixture::build(json, 900, 1, compressed),
      footerfixture::geo(geo, writer, geometry), true);
  if (result.ok)
    result = writer.finish(metadata.entries.data(), metadata.count, kFirmware,
                           kCreatedBy);
  const bool closed = std::fclose(file) == 0;
  return result.ok && closed ? 0 : 4;
}
