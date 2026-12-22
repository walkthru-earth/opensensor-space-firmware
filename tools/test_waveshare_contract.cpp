#include "../firmware/esp-idf-waveshare-sim7670g/logger/sensor_modules.h"
#include "../firmware/esp-idf-waveshare-sim7670g/logger/telemetry_contract.h"
#include "board_template.h"
#include "footer_fixture.h"
#include "live_sample.h"
#include "live_widest.h"
#include "waveshare_collect_reference.h"
#include "waveshare_sensor_bus.h"
#include <lz4_codec.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <os_gnss.h>
#include <os_logger_cadence.h>
#include <os_logger_footer.h>
#include <os_logger_live.h>
#include <os_logger_location.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace telemetry;
using namespace telemetry::contract;

namespace {
using Sen6xDriver = embedded_sensor_codecs::Sen6x;
bool sink(void *context, const std::uint8_t *bytes, std::size_t count) {
  return std::fwrite(bytes, 1, count, static_cast<FILE *>(context)) == count;
}
std::array<std::uint8_t, 32> sensor_bytes() {
  std::array<std::uint8_t, 32> bytes{};
  bytes[0] = 0x42;
  bytes[1] = 0x4d;
  bytes[3] = 28;
  for (std::size_t i = 0; i < 10; ++i)
    bytes[5 + 2 * i] = static_cast<std::uint8_t>(i + 1);
  bytes[24] = 0xff;
  bytes[25] = 0xdb; // signed -37 deciC
  bytes[26] = 2;
  bytes[27] = 122; // 63.4% RH
  bytes[28] = 7;
  std::uint16_t sum = 0;
  for (std::size_t i = 0; i < 30; ++i)
    sum += bytes[i];
  bytes[30] = static_cast<std::uint8_t>(sum >> 8);
  bytes[31] = static_cast<std::uint8_t>(sum);
  return bytes;
}
// The parser returns a frame only on the byte that completes one. The checks
// below keep the last frame and whether the last byte completed it.
bool push_frame(embedded_sensor_codecs::plantower::Parser &parser,
                std::uint8_t byte,
                embedded_sensor_codecs::plantower::Frame &frame) {
  const auto parsed = parser.push(byte);
  if (parsed)
    frame = *parsed;
  return parsed.has_value();
}
PmsSnapshot parsed_snapshot() {
  embedded_sensor_codecs::plantower::Parser parser{
      embedded_sensor_codecs::plantower::Model::Pms5003t};
  PmsSnapshot pms{};
  for (const auto byte : sensor_bytes())
    pms.present = push_frame(parser, byte, pms.frame);
  assert(pms.present && pms.frame.particle_count_fields == 4);
  assert(pms.frame.temperature_deci_c == -37);
  assert(pms.frame.humidity_deci_percent == 634);
  pms.frames = 1;
  pms.age_ms = 250;
  pms.checksum_errors = 2;
  pms.length_errors = 3;
  return pms;
}
// The module writes under test, in table order. pms5003t and the waveshare
// identity module share one snapshot, max17048 and battery_health one read.
void pms_modules(Sample &row, const PmsSnapshot &pms, std::int64_t now,
                 const SensorProfile &sensor = {}) {
  board_modules::write_pms(row, pms, now);
  board_modules::write_identity(row, pms, now, sensor);
}
void gauge_modules(Sample &row, const BatteryHealth &health) {
  board_modules::write_gauge(row, health);
  board_modules::write_health(row, health);
}
// Board-owned identity rules installed into the shared runtime policy hook.
// Every board LIVE key must be accepted by begin(), and a row with every LIVE
// key valid at its widest real value must still fit one BLE JSON value.
// Widest values a real producer writes while each key is valid. INT64
// counters and the microsecond `utc` take INT64_MAX so no uptime or date
// horizon is assumed, 19 digits.
// Status codes are one digit and PMS words are u16.
constexpr std::int64_t kI64 = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kU16 = 65535;
// `t` passes the -10.0..60.0 gate, so -10.0 is the widest it prints.
// `rh` is capped at 100.0. `bat` passes the MAX17048 2500..4500 mV check.
// `bstate` is opensensor::battery::State (0..5).
// The SEN63C sends PM as u16 tenths with 0xFFFF for unknown and CO2 as an
// int16 with 0x7FFF for unknown, so -32768 prints widest. `s25` passes the 0 to
// kSps30MaxValue gate.
constexpr livewidest::Widest kWidest[] = {
    {"seq", kI64, 0.0F},   {"mono", kI64, 0.0F}, {"utc", kI64, 0.0F},
    {"pms", 9, 0.0F},      {"c1", kU16, 0.0F},   {"c25", kU16, 0.0F},
    {"c10", kU16, 0.0F},   {"pm1", kU16, 0.0F},  {"pm25", kU16, 0.0F},
    {"pm10", kU16, 0.0F},  {"n03", kU16, 0.0F},  {"n05", kU16, 0.0F},
    {"n1", kU16, 0.0F},    {"n25", kU16, 0.0F},  {"t", 0, -10.0F},
    {"rh", 0, 100.0F},     {"bat", 4500, 0.0F},  {"pct", 100, 0.0F},
    {"bstate", 5, 0.0F},   {"sen", 9, 0.0F},     {"m1", 0, 6553.4F},
    {"m25", 0, 6553.4F},   {"m4", 0, 6553.4F},   {"m10", 0, 6553.4F},
    {"co2", -32768, 0.0F}, {"sps", 9, 0.0F},     {"s25", 0, 65535.0F},
};
// Measured 2026-12-22 with every declared key present, a one digit code or
// a 100 percent counted as null since null is wider, and each float at its
// field's decimals (all print one). The widest object is 367 bytes,
// 480 - 367 = 113 bytes of headroom. The all-null object sent on overflow is
// 297 bytes. A change here means a LIVE key, its widest value or its decimals
// changed, update the numbers.
constexpr std::size_t kWidestLiveBytes = 367;
constexpr std::size_t kAllNullLiveBytes = 297;
void assert_live_keys(const oslogger::Field *table, std::size_t count) {
  const auto bytes = livewidest::measure(table, count, kWidest);
  const auto nulls = livewidest::all_null(table, count);
  if (bytes != kWidestLiveBytes || nulls != kAllNullLiveBytes)
    std::fprintf(stderr, "LIVE widest %zu bytes, all null %zu bytes\n", bytes,
                 nulls);
  assert(bytes <= ble::kMaxJson);
  assert(bytes == kWidestLiveBytes);
  assert(nulls <= ble::kMaxJson);
  assert(nulls == kAllNullLiveBytes);
}
void assert_identity_rules() {
  using namespace pms5003t;
  assert(valid_serial("PMS5003T-202604081332"));
  assert(valid_serial("PMS5003T-202402291"));           // leap day
  assert(valid_serial("PMS5003T-20260408123456789"));   // 9 unit digits
  assert(!valid_serial("PMS5003T-202602291332"));       // not a leap year
  assert(!valid_serial("PMS5003T-202613011332"));       // month 13
  assert(!valid_serial("PMS5003T-202604001332"));       // day 0
  assert(!valid_serial("PMS5003T-199912311332"));       // before 2000
  assert(!valid_serial("PMS5003T-20260408"));           // no unit digits
  assert(!valid_serial("PMS5003T-202604081234567890")); // too long
  assert(!valid_serial("PMSA003-202604081332"));
  assert(!valid_serial("PMS5003T-2026040813A2"));
  assert(!valid_serial(nullptr));
  assert(serial_code(kVendor, kModel, "PMS5003T-20260408123456789") ==
         20260408123456789LL);
  assert(serial_code("Other", kModel, "PMS5003T-202604081332") == 0);
  assert(serial_code(kVendor, kModel, "PMS5003T-202602291332") == 0);
  assert(batch_eligible(kVendor, kModel, "PMS5003T-2026040813327"));
  assert(!batch_eligible(kVendor, kModel, "PMS5003T-202605011332"));
  assert(!batch_eligible(kVendor, "PMSA003", "PMS5003T-202604081332"));
}
embedded_sensor_codecs::Max17048Extended extended_ok() {
  embedded_sensor_codecs::Max17048Extended ext;
  ext.mode = {0x1000, true};
  ext.crate = {0xfff6, true};  // -10 LSB, -2.08 %/h
  ext.status = {0x4000, true}; // EnVr only
  return ext;
}
// A fake gauge bus so the driver, adapter and classifier run end to end.
struct GaugeBus {
  std::uint16_t vcell = 0;
  std::uint16_t soc = 0;
  bool nack_vcell = false;
  bool nack_soc = false;
  static bool read(void *context, std::uint8_t, std::uint8_t reg,
                   std::span<std::uint8_t> data) {
    const auto &bus = *static_cast<GaugeBus *>(context);
    const bool vcell = reg == embedded_sensor_codecs::Max17048::kRegVcell;
    if (!vcell && reg != embedded_sensor_codecs::Max17048::kRegSoc)
      return false;
    if (vcell ? bus.nack_vcell : bus.nack_soc)
      return false;
    const auto word = vcell ? bus.vcell : bus.soc;
    data[0] = static_cast<std::uint8_t>(word >> 8);
    data[1] = static_cast<std::uint8_t>(word & 0xff);
    return true;
  }
};
// 3300 mV every tick with a NACKed or implausible SOC reaches Critical
// after debounce_samples. battery_mv is written and SOC columns stay null.
void assert_voltage_only_critical() {
  for (const bool nack : {true, false}) {
    GaugeBus bus{0xa500, 0xffff, false, nack}; // 3300 mV
    const embedded_sensor_codecs::Max17048 gauge{{&bus, GaugeBus::read}};
    opensensor::battery::Monitor monitor{kBatteryThresholds};
    opensensor::battery::Assessment last;
    BatteryHealth health{};
    for (int tick = 1; tick <= kBatteryThresholds.debounce_samples + 2;
         ++tick) {
      health = {true, gauge.read(), extended_ok(), {}};
      assert(health.reading.vcell_valid() && !health.reading.soc_valid());
      last = monitor.update(
          battery_sample(tick * 10000, health.reading, health.extended));
      health.assessment = last;
      const bool debounced = tick >= kBatteryThresholds.debounce_samples;
      assert(last.state == (debounced ? opensensor::battery::State::Critical
                                      : opensensor::battery::State::Unknown));
      assert(!last.soc_trusted && last.minutes_to_empty == -1);
    }
    Sample row{};
    gauge_modules(row, health);
    assert(row.data[gauge_status] == 1 && row.valid[battery_mv] &&
           row.data[battery_mv] == 3300 && !row.valid[battery_percent] &&
           !row.valid[battery_soc_raw_percent] &&
           !row.valid[battery_minutes_to_empty]);
    assert(row.valid[battery_health_state] &&
           row.data[battery_health_state] ==
               static_cast<std::int32_t>(opensensor::battery::State::Critical));
    assert(row.valid[battery_charge_rate_percent_per_h] &&
           row.valid[gauge_status_flags] && row.valid[gauge_hibernating]);
  }
  // A NACKed VCELL with a good SOC keeps the percent and no voltage.
  GaugeBus bus{0xa500, 0x4b80, true, false};
  const embedded_sensor_codecs::Max17048 gauge{{&bus, GaugeBus::read}};
  Sample row{};
  board_modules::write_gauge(
      row, {.battery_installed = true, .reading = gauge.read()});
  assert(row.data[gauge_status] == 1 && !row.valid[battery_mv] &&
         row.valid[battery_percent] && row.data[battery_percent] == 75);
}
void assert_battery_gates() {
  assert(kBatteryThresholds.validate());
  // Mapping from the driver into the classifier input.
  auto ext = extended_ok();
  ext.status.raw = 0x4100;
  const auto reading = embedded_sensor_codecs::Max17048::decode(0xc800, 0x4b80);
  const auto sample = battery_sample(1234, reading, ext);
  assert(sample.now_ms == 1234 && sample.vcell_ok && sample.soc_ok &&
         sample.millivolts == 4000 && sample.raw_soc == 0x4b80 &&
         sample.crate_ok && sample.crate_milli_percent_per_hour == -2080 &&
         sample.status_ok && sample.reset_indicator);
  // VCELL and SOC map on their own. A wild SOC keeps the voltage.
  const auto wild_soc = battery_sample(
      0, embedded_sensor_codecs::Max17048::decode(0xd200, 0xffff), ext);
  assert(wild_soc.vcell_ok && wild_soc.millivolts == 4200 && !wild_soc.soc_ok);
  const auto wild_vcell = battery_sample(
      0, embedded_sensor_codecs::Max17048::decode(0xffff, 0x4b80), ext);
  assert(!wild_vcell.vcell_ok && wild_vcell.soc_ok);
  assert(!battery_sample(0, embedded_sensor_codecs::Max17048Reading{}, ext)
              .vcell_ok);
  // Not installed leaves every new column null.
  Sample absent{};
  gauge_modules(absent, {});
  for (const auto field :
       {battery_soc_raw_percent, battery_charge_rate_percent_per_h,
        gauge_status_flags, gauge_hibernating, battery_health_state,
        battery_minutes_to_empty})
    assert(!absent.valid[field]);
  // Each register keeps its own column.
  BatteryHealth partial{true, reading, extended_ok(), {}};
  partial.extended.crate.ok = false;
  partial.extended.mode.ok = false;
  Sample row{};
  gauge_modules(row, partial);
  assert(row.valid[battery_soc_raw_percent] &&
         !row.valid[battery_charge_rate_percent_per_h] &&
         row.valid[gauge_status_flags] &&
         row.data[gauge_status_flags] == 0x40 &&
         !row.valid[gauge_hibernating] && row.valid[battery_health_state] &&
         row.data[battery_health_state] == 0 &&
         !row.valid[battery_minutes_to_empty]);
  // An uncapped raw SOC above 100% is still written as measured.
  Sample over{};
  gauge_modules(
      over,
      {true, embedded_sensor_codecs::Max17048::decode(0xd5c0, 0x6bc9), {}, {}});
  float over_percent = 0;
  std::memcpy(&over_percent, &over.data[battery_soc_raw_percent],
              sizeof(over_percent));
  assert(over.valid[battery_soc_raw_percent] && over_percent > 107.7F &&
         over_percent < 107.8F);
  assert_voltage_only_critical();
  // A gauge reset at boot reports settling until the window ends.
  opensensor::battery::Monitor monitor{kBatteryThresholds};
  monitor.note_gauge_reset(0);
  opensensor::battery::Assessment last;
  for (int i = 1; i <= 3; ++i)
    last = monitor.update(battery_sample(i * 10000, reading, extended_ok()));
  assert(last.state == opensensor::battery::State::Settling &&
         !last.soc_trusted);
  last = monitor.update(battery_sample(3600000, reading, extended_ok()));
  assert(last.state == opensensor::battery::State::Ok &&
         last.minutes_to_empty == 2177);
}
// Warm-up runs from the last PMS wake, not from boot.
void assert_warmup_from_wake() {
  // Boot wake is 0, so the window matches the boot uptime gate.
  static_assert(pms_warming(0, 0) && pms_warming(kPmsWarmupUs - 1, 0));
  static_assert(!pms_warming(kPmsWarmupUs, 0));
  constexpr std::int64_t wake = 3600000000LL;
  static_assert(pms_warming(wake, wake) &&
                pms_warming(wake + kPmsWarmupUs - 1, wake));
  static_assert(!pms_warming(wake + kPmsWarmupUs, wake));
  // A wake stamped after the row time never reads as valid.
  static_assert(pms_warming(wake - 1, wake) && pms_warming(0, wake));
  // Large monotonic values near the end of the int64 range stay exact.
  constexpr auto late = std::numeric_limits<std::int64_t>::max() - 1;
  static_assert(pms_warming(late, late - kPmsWarmupUs + 1));
  static_assert(!pms_warming(late, late - kPmsWarmupUs));

  auto pms = parsed_snapshot();
  Sample boot{}, woke{}, warming{}, ready{}, early{};
  pms_modules(boot, pms, wake);
  assert(boot.data[pms_status] == kPmsValid && boot.valid[pm1_cf1_ug_m3]);
  pms.last_wake_mono_us = wake;
  pms_modules(woke, pms, wake);
  assert(woke.data[pms_status] == kPmsWarming && !woke.valid[pm1_cf1_ug_m3]);
  pms_modules(warming, pms, wake + kPmsWarmupUs - 1);
  assert(warming.data[pms_status] == kPmsWarming &&
         !warming.valid[ambient_temperature_c]);
  pms_modules(ready, pms, wake + kPmsWarmupUs);
  // After the window the row matches the boot case value for value.
  assert(ready.data == boot.data && ready.valid == boot.valid);
  pms_modules(early, pms, wake - 1);
  assert(early.data[pms_status] == kPmsWarming);
}
// The board UART path in poll_board (#39). take_frame moves the wake when a
// frame ends a silence longer than kPmsRewakeAfterMs, and the LED and the row
// both read it, so a sensor that lost its own power while the ESP32 kept
// running is warming, not valid, for kPmsWarmupUs after it comes back.
void assert_frame_gap_rewarms() {
  static_assert(kPmsRewakeAfterMs == kPmsStaleAfterMs);
  const auto frame = parsed_snapshot().frame;
  constexpr std::int64_t second = 1000000;
  PmsSnapshot pms{};
  // Logging off or no card is 0 whatever the sensor says.
  assert(indicator_state(false, true, pms, 0) == 0);
  assert(indicator_state(true, false, pms, 0) == 0);
  assert(indicator_state(true, true, pms, 40 * second) == 1); // no frame
  // Frames from 1 s keep the boot wake, so boot rows and the LED are as before.
  for (std::int64_t at = second; at <= 60 * second; at += second)
    take_frame(pms, frame, at);
  assert(pms.present && pms.frames == 60 && pms.last_wake_mono_us == 0 &&
         pms.received_mono_us == 60 * second);
  assert(indicator_state(true, true, pms, kPmsWarmupUs - 1) == 1);
  assert(indicator_state(true, true, pms, 60 * second) == 2);
  Sample boot{};
  pms_modules(boot, board_modules::aged(pms, 60 * second), 60 * second);
  assert(boot.data[pms_status] == kPmsValid && boot.valid[pm1_cf1_ug_m3]);
  // The LED keeps its own 5 s freshness edge, now - received <= 5 s.
  assert(indicator_state(true, true, pms, 65 * second) == 2);
  assert(indicator_state(true, true, pms, 65 * second + 1) == 1);
  // Silent from 60 s, back at 70.5 s. The row was stale in between.
  Sample silent{};
  pms_modules(silent, board_modules::aged(pms, 70 * second), 70 * second);
  assert(silent.data[pms_status] == kPmsStale);
  constexpr std::int64_t back = 70 * second + 500000;
  take_frame(pms, frame, back);
  assert(pms.last_wake_mono_us == back && pms.received_mono_us == back &&
         pms.frames == 61);
  for (std::int64_t at = back + second; at <= back + 40 * second; at += second)
    take_frame(pms, frame, at);
  assert(pms.last_wake_mono_us == back);
  // Fresh frames read warming until exactly 30 s after the new wake.
  for (const auto now : {back, 80 * second, back + kPmsWarmupUs - 1}) {
    Sample row{};
    pms_modules(row, board_modules::aged(pms, now), now);
    assert(row.data[pms_status] == kPmsWarming && !row.valid[pm1_cf1_ug_m3] &&
           !row.valid[ambient_temperature_c]);
    assert(indicator_state(true, true, pms, now) == 1);
  }
  Sample ready{};
  pms_modules(ready, board_modules::aged(pms, back + kPmsWarmupUs),
              back + kPmsWarmupUs);
  assert(ready.data[pms_status] == kPmsValid && ready.valid[pm1_cf1_ug_m3]);
  assert(indicator_state(true, true, pms, back + kPmsWarmupUs) == 2);
  // A gap at the stale edge keeps the wake, one more millisecond moves it.
  PmsSnapshot edge = pms;
  take_frame(edge, frame, edge.received_mono_us + 5000999);
  assert(edge.last_wake_mono_us == back);
  const auto moved = edge.received_mono_us + 5001000;
  take_frame(edge, frame, moved);
  assert(edge.last_wake_mono_us == moved);
  // After warm-up a nonzero sensor error byte keeps the LED off green.
  auto error_frame = frame;
  error_frame.sensor_error = 4;
  for (auto at = moved + second; at <= moved + kPmsWarmupUs; at += second)
    take_frame(edge, error_frame, at);
  assert(edge.last_wake_mono_us == moved);
  assert(indicator_state(true, true, edge, moved + kPmsWarmupUs) == 1);
  edge.frame.sensor_error = 0;
  assert(indicator_state(true, true, edge, moved + kPmsWarmupUs) == 2);
}
// Row equality fixture (#17 step 5). The module table and the pre-module
// collect in waveshare_collect_reference.h see the same board reads and
// must give byte identical rows. The fakes stand in for the UART snapshot,
// config::get and read_gauge.
PmsSnapshot fake_latest{};
config::Settings fake_settings{};
BatteryHealth fake_gauge{};
board_modules::Sen63cSnapshot fake_sen63c{};
board_modules::Sps30Snapshot fake_sps30{};
int gauge_reads = 0;
config::Settings read_fake_settings() { return fake_settings; }
BatteryHealth read_fake_gauge(std::int64_t) {
  ++gauge_reads;
  return fake_gauge;
}
constinit board_modules::Sources fake_sources{.latest = &fake_latest,
                                              .settings = read_fake_settings,
                                              .read_gauge = read_fake_gauge,
                                              .sen63c = &fake_sen63c,
                                              .sps30 = &fake_sps30};
constexpr auto kFakeModules = board_modules::table(fake_sources);
static_assert(kFakeModules.size() == 6);
static_assert(kFakeModules[0].procedure == "pms5003t" &&
              kFakeModules[1].procedure == "owner_provisioned_identity" &&
              kFakeModules[2].procedure == "max17048" &&
              kFakeModules[3].procedure == "battery_health" &&
              kFakeModules[4].procedure == "sen63c" &&
              kFakeModules[5].procedure == "sps30");

template <std::size_t N> void copy_text(char (&out)[N], const char *text) {
  std::snprintf(out, N, "%s", text);
}
config::Settings settings_for(const SensorProfile &sensor) {
  config::Settings settings{};
  copy_text(settings.sensor_vendor, sensor.vendor);
  copy_text(settings.sensor_model, sensor.model);
  copy_text(settings.sensor_serial, sensor.serial);
  settings.sensor_batch_candidate = sensor.batch_candidate;
  return settings;
}
// 2^32 ms plus 1 s, in microseconds.
constexpr std::int64_t kSilentUs = ((std::int64_t{1} << 32) + 1000) * 1000;
struct PmsCase {
  const char *name;
  PmsSnapshot latest;
  std::int64_t now;
};
std::vector<PmsCase> pms_cases() {
  constexpr std::int64_t now = 3 * kPmsWarmupUs;
  auto valid = parsed_snapshot();
  valid.received_mono_us = now - 250000;
  std::vector<PmsCase> cases{{"missing", PmsSnapshot{}, now},
                             {"valid", valid, now},
                             {"warming", valid, kPmsWarmupUs - 1}};
  cases[2].latest.received_mono_us = kPmsWarmupUs - 1 - 250000;
  auto edge = valid;
  edge.received_mono_us = now - 5000999; // age 5000 ms, still fresh
  cases.push_back({"stale edge", edge, now});
  auto stale = valid;
  stale.received_mono_us = now - 5001000;
  cases.push_back({"stale", stale, now});
  auto woke = valid;
  woke.last_wake_mono_us = now - 1000;
  cases.push_back({"warming after wake", woke, now});
  auto early = valid;
  early.last_wake_mono_us = now + 1;
  cases.push_back({"wake after row time", early, now});
  auto error = valid;
  error.frame.sensor_error = 9;
  cases.push_back({"sensor error", error, now});
  auto counts = valid;
  counts.frame.particle_count_fields = 6;
  cases.push_back({"model mismatch counts", counts, now});
  auto no_climate = valid;
  no_climate.frame.has_temperature_humidity = false;
  cases.push_back({"model mismatch climate", no_climate, now});
  auto wet = valid;
  wet.frame.humidity_deci_percent = 1001;
  cases.push_back({"rh over 1000", wet, now});
  auto full = valid;
  full.frame.humidity_deci_percent = 1000;
  full.frame.temperature_deci_c = 32767;
  full.frame.particle_counts = {65535, 0, 1, 2, 0, 0};
  cases.push_back({"rh 1000 and widest words", full, now});
  // Silent for 2^32 ms plus 1 s. The uint32 age used to wrap to 1000 ms and
  // the row read valid with a 49.7 day old frame (#169).
  auto silent = valid;
  silent.received_mono_us = 5000000;
  cases.push_back(
      {"silent 2^32 ms", silent, silent.received_mono_us + kSilentUs});
  auto cold = valid;
  cold.frame.temperature_deci_c = -101;
  cases.push_back({"temperature under range", cold, now});
  auto hot = valid;
  hot.frame.temperature_deci_c = 601;
  cases.push_back({"temperature over range", hot, now});
  auto edge_hot = valid;
  edge_hot.frame.temperature_deci_c = 600;
  cases.push_back({"temperature 60.0", edge_hot, now});
  auto edge_cold = valid;
  edge_cold.frame.temperature_deci_c = -100;
  cases.push_back({"temperature -10.0", edge_cold, now});
  auto future = valid;
  future.received_mono_us = now + 2000;
  cases.push_back({"frame after row time", future, now});
  return cases;
}
struct GaugeCase {
  const char *name;
  BatteryHealth health;
};
std::vector<GaugeCase> gauge_cases() {
  const auto good = embedded_sensor_codecs::Max17048::decode(0xc800, 0x4b80);
  auto soc_nack = good;
  soc_nack.soc_ok = false;
  auto vcell_nack = good;
  vcell_nack.vcell_ok = false;
  auto partial = extended_ok();
  partial.crate.ok = false;
  partial.mode.ok = false;
  opensensor::battery::Assessment critical{};
  critical.state = opensensor::battery::State::Critical;
  opensensor::battery::Assessment ok{};
  ok.state = opensensor::battery::State::Ok;
  ok.minutes_to_empty = 2177;
  auto empty = ok;
  empty.minutes_to_empty = 0;
  return {
      {"not installed", {}},
      {"not installed with stale read", {false, good, extended_ok(), ok}},
      {"both reads failed", {.battery_installed = true}},
      {"volts only", {true, soc_nack, extended_ok(), critical}},
      {"soc only", {true, vcell_nack, extended_ok(), {}}},
      {"wild soc",
       {true,
        embedded_sensor_codecs::Max17048::decode(0xd200, 0xffff),
        {},
        {}}},
      {"soc over 100",
       {true, embedded_sensor_codecs::Max17048::decode(0xd5c0, 0x6bc9),
        extended_ok(), ok}},
      {"extended reads failed", {true, good, {}, ok}},
      {"partial extended", {true, good, partial, ok}},
      {"valid", {true, good, extended_ok(), ok}},
      {"zero minutes to empty", {true, good, extended_ok(), empty}},
  };
}
void assert_row_equality() {
  const SensorProfile profiles[] = {
      {},
      {"Plantower", "PMS5003T", "PMS5003T-202604081332", true},
      {"Plantower", "PMS5003T", "PMS5003T-202604081332", false},
      {"Plantower", "PMS5003T", "PMS5003T-2026040813327", true},
      {"Plantower", "PMS5003T", "PMS5003T-202605011332", true},
      {"Other", "PMS5003T", "PMS5003T-202604081332", true},
  };
  std::size_t compared = 0;
  for (const auto &pms : pms_cases())
    for (const auto &gauge : gauge_cases())
      for (const auto &sensor : profiles) {
        fake_latest = pms.latest;
        fake_settings = settings_for(sensor);
        fake_gauge = gauge.health;
        Sample expected{}, actual{};
        reference::collect(expected, pms.now, fake_latest, fake_settings,
                           gauge.health);
        // The reference predates the SEN63C and SPS30 (#292). Absent ones
        // write status 0 and nothing else, so the other 62 columns are held
        // to the old code byte for byte.
        expected.integer(sen6x_status, 0);
        expected.integer(sps30_status, 0);
        const int reads = gauge_reads;
        board_modules::collect(kFakeModules, actual, pms.now);
        const bool same =
            std::memcmp(expected.data.data(), actual.data.data(),
                        sizeof(expected.data)) == 0 &&
            std::memcmp(expected.valid.data(), actual.valid.data(),
                        sizeof(expected.valid)) == 0;
        if (!same || gauge_reads != reads + 1) {
          std::fprintf(stderr, "row equality: %s, %s, serial \"%s\"\n",
                       pms.name, gauge.name, sensor.serial);
          std::abort();
        }
        ++compared;
      }
  assert(compared ==
         pms_cases().size() * gauge_cases().size() * std::size(profiles));
  // The fixture covers each status the brief names.
  Sample warming{}, missing{}, mismatch{}, failed{};
  fake_latest = pms_cases()[2].latest;
  fake_gauge = gauge_cases()[2].health;
  board_modules::collect(kFakeModules, warming, pms_cases()[2].now);
  assert(warming.data[pms_status] == kPmsWarming &&
         warming.data[gauge_status] == kGaugeReadError);
  fake_latest = pms_cases()[0].latest;
  board_modules::collect(kFakeModules, missing, pms_cases()[0].now);
  assert(missing.data[pms_status] == kPmsMissing && !missing.valid[pms_age_ms]);
  fake_latest = pms_cases()[8].latest;
  board_modules::collect(kFakeModules, mismatch, pms_cases()[8].now);
  assert(mismatch.data[pms_status] == kPmsModelMismatch);
  fake_gauge = gauge_cases()[0].health;
  board_modules::collect(kFakeModules, failed, pms_cases()[8].now);
  assert(failed.data[gauge_status] == kGaugeNotInstalled &&
         !failed.valid[battery_health_state]);
}
// Module inits (#17). init_all runs the four inits of the table, max17048,
// battery_health, sen63c and sps30. A gauge bus the board could not start
// skips the reset check and both probes, bad thresholds fail battery_health
// alone, and an absent sensor fails only itself.
std::string init_order{};
bool fake_thresholds_ok = true;
bool fake_sen63c_found = true;
bool fake_sps30_found = true;
void fake_check_gauge_reset() { init_order += 'g'; }
bool fake_check_thresholds() {
  init_order += 't';
  return fake_thresholds_ok;
}
bool fake_start_sen63c() {
  init_order += 'c';
  return fake_sen63c_found;
}
bool fake_start_sps30() {
  init_order += 's';
  return fake_sps30_found;
}
constinit board_modules::Sources init_sources{
    .check_gauge_reset = fake_check_gauge_reset,
    .check_thresholds = fake_check_thresholds,
    .start_sen63c = fake_start_sen63c,
    .start_sps30 = fake_start_sps30};
constexpr auto kInitModules = board_modules::table(init_sources);
void assert_module_inits() {
  using ossensor::init_error;
  using ossensor::init_module;
  init_sources.gauge_bus_ready = true;
  ossensor::init_all(kInitModules);
  assert(init_order == "gtcs");
  init_order.clear();
  assert(init_module(kInitModules[0]).has_value() &&
         init_module(kInitModules[1]).has_value() &&
         init_module(kInitModules[2]).has_value() && init_order == "g");
  assert(init_module(kInitModules[4]).has_value() &&
         init_module(kInitModules[5]).has_value() && init_order == "gcs");
  // One absent sensor fails its own init and the other still runs.
  init_order.clear();
  fake_sen63c_found = false;
  const auto no_sen63c = init_module(kInitModules[4]);
  assert(!no_sen63c &&
         no_sen63c.error() == init_error(ossensor::sen63c::InitError::absent));
  assert(init_module(kInitModules[5]).has_value());
  fake_sps30_found = false;
  const auto no_sps30 = init_module(kInitModules[5]);
  assert(!no_sps30 &&
         no_sps30.error() == init_error(ossensor::sps30::InitError::absent));
  ossensor::init_all(kInitModules);
  assert(init_order == "cssgtcs");
  init_order.clear();
  init_sources.gauge_bus_ready = false;
  fake_thresholds_ok = false;
  const auto gauge = init_module(kInitModules[2]);
  assert(!gauge &&
         gauge.error() ==
             init_error(ossensor::max17048::InitError::bus_unavailable));
  const auto health = init_module(kInitModules[3]);
  assert(
      !health &&
      health.error() ==
          init_error(ossensor::battery_health::InitError::invalid_thresholds));
  const auto sen63c = init_module(kInitModules[4]);
  assert(!sen63c &&
         sen63c.error() ==
             init_error(ossensor::sen63c::InitError::bus_unavailable));
  const auto sps30 = init_module(kInitModules[5]);
  assert(!sps30 && sps30.error() ==
                       init_error(ossensor::sps30::InitError::bus_unavailable));
  assert(init_order == "t");
}

// The SEN63C and SPS30 columns of a row (#292).
float float_cell(const Sample &row, Field field) {
  assert(row.valid[field]);
  float value = 0;
  std::memcpy(&value, &row.data[field], sizeof(value));
  return value;
}
bool near(const Sample &row, Field field, float expected) {
  return std::abs(float_cell(row, field) - expected) < 0.001F;
}
constexpr Field kSen63cGated[] = {pm1_mass_ug_m3,    pm25_mass_ug_m3,
                                  pm4_mass_ug_m3,    pm10_mass_ug_m3,
                                  co2_ppm,           sen6x_nc05_per_cm3,
                                  sen6x_nc1_per_cm3, sen6x_nc25_per_cm3,
                                  sen6x_nc4_per_cm3, sen6x_nc10_per_cm3};
constexpr Field kSps30Gated[] = {
    sps30_pm1_mass_ug_m3, sps30_pm25_mass_ug_m3,
    sps30_pm4_mass_ug_m3, sps30_pm10_mass_ug_m3,
    sps30_nc05_per_cm3,   sps30_nc1_per_cm3,
    sps30_nc25_per_cm3,   sps30_nc4_per_cm3,
    sps30_nc10_per_cm3,   sps30_typical_particle_size_um};
bool all_null(const Sample &row, std::span<const Field> fields) {
  return std::ranges::none_of(
      fields, [&](Field field) { return row.valid[field] != 0; });
}
bool all_set(const Sample &row, std::span<const Field> fields) {
  return std::ranges::all_of(
      fields, [&](Field field) { return row.valid[field] != 0; });
}
bool climate_null(const Sample &row) {
  return !row.valid[sen6x_temperature_c] && !row.valid[sen6x_humidity_percent];
}
std::size_t count_of(std::string_view text) {
  std::size_t count = 0;
  for (auto at = fakebus::logged.find(text); at != std::string::npos;
       at = fakebus::logged.find(text, at + 1))
    ++count;
  return count;
}

// Nothing wired. Both statuses read missing, everything else is null, one log
// line per sensor, and the retries back off to 60 s.
void assert_sensors_absent() {
  fakebus::reset();
  fakebus::sen63c.powered = fakebus::sps30.powered = false;
  fakebus::Rig rig;
  assert(!rig.sen63c.begin() && !rig.sps30.begin());
  rig.run(600);
  const auto row = rig.row();
  assert(row.valid[sen6x_status] && row.data[sen6x_status] == 0 &&
         row.valid[sps30_status] && row.data[sps30_status] == 0);
  assert(!row.valid[sen6x_device_status] && !row.valid[sps30_device_status] &&
         climate_null(row) && all_null(row, kSen63cGated) &&
         all_null(row, kSps30Gated));
  assert(count_of("OS SEN6X absent") == 1 && count_of("OS SPS30 absent") == 1);
  // An absent SPS30 gets one command per probe. The waits have grown to 60 s
  // by now, so an hour takes about 60 probes, not one per second.
  fakebus::sps30.unanswered = 0;
  rig.run(3600);
  assert(fakebus::sps30.unanswered >= 55 && fakebus::sps30.unanswered <= 61);
  // Plugged in later, both are found within the longest back-off.
  fakebus::sen63c.power_on();
  fakebus::sps30.power_on();
  rig.run(100);
  const auto found = rig.row();
  assert(found.data[sen6x_status] == 4 && found.data[sps30_status] == 4);
}
// A cold start with both sensors. Values, renamed columns and the statuses of
// the warm-up.
void assert_sensors_valid() {
  fakebus::reset();
  // Datasheets do not say what a stop does to an idle sensor, so it may NACK.
  fakebus::sen63c.stop_nack_idle = fakebus::sps30.stop_nack_idle = true;
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  // The SPS30 starts at once. The last SEN63C start is unknown after a
  // reset, so its first start waits out the 24 s CO2 window.
  assert(fakebus::sps30.starts == 1 && fakebus::sen63c.starts == 0);
  rig.run(10);
  const auto warming = rig.row();
  assert(warming.data[sps30_status] == 1 && all_null(warming, kSps30Gated));
  assert(warming.data[sen6x_status] == 0 && climate_null(warming) &&
         all_null(warming, kSen63cGated));
  rig.run(20);
  assert(fakebus::sen63c.starts == 1);
  const auto climate = rig.row();
  assert(climate.data[sen6x_status] == 1 && all_null(climate, kSen63cGated) &&
         near(climate, sen6x_temperature_c, 23.5F) &&
         near(climate, sen6x_humidity_percent, 45.67F));
  rig.run(40);
  const auto row = rig.row();
  assert(row.data[sen6x_status] == 4 && row.data[sps30_status] == 4);
  assert(row.valid[sen6x_device_status] && row.data[sen6x_device_status] == 0 &&
         row.valid[sps30_device_status] && row.data[sps30_device_status] == 0);
  assert(near(row, pm1_mass_ug_m3, 1.1F) && near(row, pm25_mass_ug_m3, 2.2F) &&
         near(row, pm4_mass_ug_m3, 3.3F) && near(row, pm10_mass_ug_m3, 4.4F));
  assert(row.valid[co2_ppm] && row.data[co2_ppm] == 612);
  assert(near(row, sen6x_nc05_per_cm3, 10.1F) &&
         near(row, sen6x_nc1_per_cm3, 10.2F) &&
         near(row, sen6x_nc25_per_cm3, 10.3F) &&
         near(row, sen6x_nc4_per_cm3, 10.4F) &&
         near(row, sen6x_nc10_per_cm3, 10.5F));
  assert(near(row, sps30_pm1_mass_ug_m3, 1.5F) &&
         near(row, sps30_pm25_mass_ug_m3, 2.5F) &&
         near(row, sps30_pm4_mass_ug_m3, 3.5F) &&
         near(row, sps30_pm10_mass_ug_m3, 4.5F) &&
         near(row, sps30_nc05_per_cm3, 10.5F) &&
         near(row, sps30_nc1_per_cm3, 11.5F) &&
         near(row, sps30_nc25_per_cm3, 12.5F) &&
         near(row, sps30_nc4_per_cm3, 13.5F) &&
         near(row, sps30_nc10_per_cm3, 14.5F) &&
         near(row, sps30_typical_particle_size_um, 0.55F));
  // The PMS5003T climate columns are not written by the SEN63C.
  assert(!row.valid[ambient_temperature_c] &&
         !row.valid[relative_humidity_percent]);
  // Get Product Type is never sent to the SEN63C, the fake asserts it.
  assert(fakebus::sen63c.starts == 1 && fakebus::sps30.starts == 1);
}
// Unknown words, a wild float and an out of range climate stay null alone.
void assert_sensor_value_gates() {
  fakebus::reset();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  rig.run(70);
  fakebus::sen_mass = {11, 0xFFFF, 33, 44, 10100, 16200, 0x7FFF};
  fakebus::sen_number[0] = 0xFFFF;
  fakebus::sps_values[1] = std::numeric_limits<float>::quiet_NaN();
  fakebus::sps_values[2] = -1.0F;
  fakebus::sps_values[3] = 1.0e30F;
  fakebus::sps_values[4] = std::numeric_limits<float>::infinity();
  fakebus::sps_values[5] = 65535.0F;
  rig.run(3);
  const auto row = rig.row();
  assert(row.data[sen6x_status] == 4 && row.data[sps30_status] == 4);
  assert(near(row, pm1_mass_ug_m3, 1.1F) && !row.valid[pm25_mass_ug_m3] &&
         !row.valid[co2_ppm] && !row.valid[sen6x_nc05_per_cm3] &&
         climate_null(row)); // 81.0 C and 101 %
  assert(near(row, sps30_pm1_mass_ug_m3, 1.5F) &&
         !row.valid[sps30_pm25_mass_ug_m3] &&
         !row.valid[sps30_pm4_mass_ug_m3] &&
         !row.valid[sps30_pm10_mass_ug_m3] && !row.valid[sps30_nc05_per_cm3] &&
         near(row, sps30_nc1_per_cm3, 65535.0F));
}
// Error bits latch into one row, then clear. The SEN63C climate survives a PM
// error and not its own.
void assert_sensor_errors() {
  using embedded_sensor_codecs::Sen6xStatus;
  using embedded_sensor_codecs::Sps30Status;
  fakebus::reset();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  rig.run(70);
  fakebus::sen63c.status = Sen6xStatus::kPmError;
  fakebus::sps30.status = Sps30Status::kFanError;
  rig.run(8);
  assert(fakebus::sen63c.clears == 1 && fakebus::sps30.clears == 1);
  const auto error = rig.row();
  assert(error.data[sen6x_status] == 3 && error.data[sps30_status] == 3 &&
         error.data[sen6x_device_status] == Sen6xStatus::kPmError &&
         error.data[sps30_device_status] == Sps30Status::kFanError);
  assert(all_null(error, kSen63cGated) && all_null(error, kSps30Gated) &&
         near(error, sen6x_temperature_c, 23.5F));
  rig.run(8);
  const auto after = rig.row();
  assert(after.data[sen6x_status] == 4 && after.data[sps30_status] == 4 &&
         after.data[sen6x_device_status] == 0 &&
         after.data[sps30_device_status] == 0);
  fakebus::sen63c.status = Sen6xStatus::kRhtError;
  rig.run(8);
  assert(climate_null(rig.row()));
  // A fan speed warning is no error. It is stored and the values stay.
  fakebus::sps30.status = Sps30Status::kFanSpeedWarning;
  rig.run(8);
  const auto warning = rig.row();
  assert(warning.data[sps30_status] == 4 && all_set(warning, kSps30Gated) &&
         warning.data[sps30_device_status] == Sps30Status::kFanSpeedWarning);
}
// Only the status read fails, for 10 minutes. The readings go on, the column
// keeps no old value, the change is logged once and a good read ends it.
void assert_sensor_status_read_failure() {
  using embedded_sensor_codecs::Sen6xStatus;
  using embedded_sensor_codecs::Sps30Status;
  fakebus::reset();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  rig.run(70);
  fakebus::sen63c.status = Sen6xStatus::kFanSpeedWarning;
  fakebus::sps30.status = Sps30Status::kFanSpeedWarning;
  rig.run(6);
  const auto good = rig.row();
  assert(good.data[sen6x_device_status] == Sen6xStatus::kFanSpeedWarning &&
         good.data[sps30_device_status] == Sps30Status::kFanSpeedWarning);
  fakebus::sen63c.failing = fakebus::sps30.failing = 0xD206;
  rig.run(2);
  const auto recent = rig.row(); // the last good read is not stale yet
  assert(recent.valid[sen6x_device_status] &&
         recent.valid[sps30_device_status]);
  rig.run(10);
  for (int row = 0; row < 60; ++row) {
    const auto stale = rig.row();
    assert(!stale.valid[sen6x_device_status] &&
           !stale.valid[sps30_device_status]);
    assert(stale.data[sen6x_status] == 4 && stale.data[sps30_status] == 4 &&
           all_set(stale, kSen63cGated) && all_set(stale, kSps30Gated));
    rig.run(10);
  }
  assert(count_of("OS SEN6X status_read=stale") == 1 &&
         count_of("OS SPS30 status_read=stale") == 1 &&
         count_of("status_read=ok") == 0 && count_of(" lost ") == 0);
  fakebus::sen63c.failing = fakebus::sps30.failing = 0;
  fakebus::sen63c.status = fakebus::sps30.status = 0;
  rig.run(1); // tried again at every poll, so no 5 s wait
  assert(rig.row().valid[sen6x_device_status] &&
         rig.row().valid[sps30_device_status]);
  rig.run(6); // a row keeps the bits seen since the row before it
  const auto back = rig.row();
  assert(back.valid[sen6x_device_status] && back.valid[sps30_device_status] &&
         back.data[sen6x_device_status] == 0 &&
         back.data[sps30_device_status] == 0);
  assert(count_of("status_read=ok") == 2);
  // An error seen before the reads fail still nulls the next row.
  fakebus::sen63c.status = Sen6xStatus::kFanError;
  fakebus::sps30.status = Sps30Status::kFanError;
  rig.run(6);
  fakebus::sen63c.failing = fakebus::sps30.failing = 0xD206;
  rig.run(30);
  const auto blind = rig.row();
  assert(blind.data[sen6x_status] == 3 && blind.data[sps30_status] == 3 &&
         !blind.valid[sen6x_device_status] &&
         !blind.valid[sps30_device_status]);
  assert(!blind.valid[pm25_mass_ug_m3] && !blind.valid[sps30_pm25_mass_ug_m3]);
}
// Shortly before a sample no probe or start begins, but reads go on.
void assert_sensors_quiet_before_sample() {
  using board_modules::may_block;
  static_assert(may_block(5000000, 0) && may_block(5000000, 4999999));
  static_assert(may_block(5000000, 7000001) && !may_block(5000000, 7000000) &&
                !may_block(5000000, 5000000));
  fakebus::reset();
  fakebus::sen63c.powered = fakebus::sps30.powered = false;
  fakebus::Rig rig;
  assert(!rig.sen63c.begin() && !rig.sps30.begin());
  fakebus::sen63c.power_on();
  fakebus::sps30.power_on();
  fakebus::seen.clear();
  rig.run(100, false);
  assert(fakebus::seen.empty());
  rig.run(100);
  assert(rig.row().data[sen6x_status] == 4 &&
         rig.row().data[sps30_status] == 4);
  // A running sensor is still read, and no poll takes the task for long.
  fakebus::longest_poll_us = 0;
  rig.run(60, false);
  assert(rig.row().data[sen6x_status] == 4 &&
         rig.row().data[sps30_status] == 4);
  assert(fakebus::longest_poll_us < 200000);
  // The longest step of a silent SEN63C fits the quiet window.
  fakebus::sen63c.silent = true;
  rig.run(120);
  assert(fakebus::longest_poll_us > 1000000 &&
         fakebus::longest_poll_us < board_modules::kQuietBeforeSampleUs);
}
// A running sensor without a result yet is stale, never valid with zeros.
static_assert(!board_modules::fresh(
    board_modules::Sps30Snapshot{
        .present = true, .measuring = true, .received_mono_us = 1000000},
    1000000, kSps30StaleAfterUs));
// Each sensor is lost and found on its own, and rows go null meanwhile.
void assert_sensor_loss() {
  fakebus::reset();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  rig.run(70);
  fakebus::sps30.power_off();
  rig.run(5);
  const auto lost = rig.row();
  assert(lost.data[sps30_status] == 0 && !lost.valid[sps30_device_status] &&
         all_null(lost, kSps30Gated));
  assert(lost.data[sen6x_status] == 4 && all_set(lost, kSen63cGated));
  assert(count_of("OS SPS30 lost") == 1 && count_of("OS SEN6X lost") == 0);
  fakebus::sps30.power_on();
  rig.run(10);
  assert(rig.row().data[sps30_status] == 1); // warms up again
  rig.run(35);
  assert(rig.row().data[sps30_status] == 4);
  // A failed number read nulls the numbers and keeps mass and climate.
  fakebus::sen63c.failing = 0x0316;
  rig.run(1);
  const auto partial = rig.row();
  assert(near(partial, pm25_mass_ug_m3, 2.2F) &&
         !partial.valid[sen6x_nc05_per_cm3] &&
         !partial.valid[sen6x_nc10_per_cm3]);
}
// The SPS30 gives nothing new for 10 s during its fan cleaning. That is stale,
// not a restart. A longer silence restarts it, and the SEN63C restarts after
// 10 s but never inside its 24 s CO2 window.
void assert_sensor_silence() {
  fakebus::reset();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  rig.run(70);
  fakebus::sps30.silent = true;
  rig.run(10);
  const auto cleaning = rig.row();
  assert(cleaning.data[sps30_status] == 2 && all_null(cleaning, kSps30Gated));
  fakebus::sps30.silent = false;
  rig.run(2);
  assert(rig.row().data[sps30_status] == 4 && fakebus::sps30.starts == 1);
  fakebus::sps30.silent = fakebus::sen63c.silent = true;
  rig.run(17);
  assert(fakebus::sps30.starts == 2 && fakebus::sen63c.starts == 2);
  assert(rig.row().data[sps30_status] == 1);
  const auto second_start = fakebus::sen63c.started_us;
  rig.run(20);
  assert(fakebus::sen63c.starts >= 3 &&
         fakebus::sen63c.started_us - second_start >= 24000000);
}
// A reset of the ESP32 while both sensors kept measuring. They are stopped
// before the new start, the fake asserts it.
void assert_sensors_warm_reboot() {
  fakebus::reset();
  fakebus::sen63c.start();
  fakebus::sps30.start();
  fakebus::Rig rig;
  assert(rig.sen63c.begin() && rig.sps30.begin());
  assert(fakebus::sen63c.stops == 1 && fakebus::sps30.stops == 1);
  rig.run(70);
  const auto row = rig.row();
  assert(row.data[sen6x_status] == 4 && row.data[sps30_status] == 4);
}
// Another SEN6x or a SEN5x at the address is refused, never stored under a
// wrong name. SPS30 firmware 2.1 has no status register, so its column is
// null and the values stand.
void assert_sensor_identity() {
  fakebus::reset();
  fakebus::sen63c.name = "SEN66";
  fakebus::sps30.name = "SEN54";
  fakebus::Rig wrong;
  assert(!wrong.sen63c.begin() && !wrong.sps30.begin());
  wrong.run(70);
  const auto row = wrong.row();
  assert(row.data[sen6x_status] == 0 && row.data[sps30_status] == 0 &&
         fakebus::sen63c.starts == 0 && fakebus::sps30.starts == 0);
  assert(count_of("reason=wrong-model") == 2);

  fakebus::reset();
  fakebus::sps30.version = 0x0201;
  fakebus::sps30.failing = 0xD002; // an unreadable product type is accepted
  fakebus::Rig old;
  assert(old.sps30.begin());
  old.run(40);
  const auto early = old.row();
  assert(early.data[sps30_status] == 4 && !early.valid[sps30_device_status] &&
         all_set(early, kSps30Gated));
  assert(std::ranges::find(fakebus::seen, 0xD206) != fakebus::seen.end());
}
void assert_i2c_sensors() {
  assert_sensors_absent();
  assert_sensors_valid();
  assert_sensor_value_gates();
  assert_sensor_errors();
  assert_sensor_status_read_failure();
  assert_sensors_quiet_before_sample();
  assert_sensor_loss();
  assert_sensor_silence();
  assert_sensors_warm_reboot();
  assert_sensor_identity();
}

// A PMSA003 style frame, 32 bytes like a PMS5003T, with the counts above 5
// and 10 um where the PMS5003T keeps temperature and RH. The six counts are
// cumulative, so none rises as the size threshold rises.
std::array<std::uint8_t, 32> pmsa003_bytes(std::uint16_t gt50,
                                           std::uint16_t gt100) {
  assert(gt50 >= gt100 && gt50 <= 0xffff - 3000);
  auto bytes = sensor_bytes();
  const std::uint16_t below[] = {
      static_cast<std::uint16_t>(gt50 + 3000),
      static_cast<std::uint16_t>(gt50 + 2000),
      static_cast<std::uint16_t>(gt50 + 1000),
      static_cast<std::uint16_t>(gt50 + 500)}; // above 0.3, 0.5, 1.0, 2.5 um
  for (std::size_t i = 0; i < 4; ++i) {
    bytes[16 + 2 * i] = static_cast<std::uint8_t>(below[i] >> 8);
    bytes[17 + 2 * i] = static_cast<std::uint8_t>(below[i]);
  }
  bytes[24] = static_cast<std::uint8_t>(gt50 >> 8);
  bytes[25] = static_cast<std::uint8_t>(gt50);
  bytes[26] = static_cast<std::uint8_t>(gt100 >> 8);
  bytes[27] = static_cast<std::uint8_t>(gt100);
  std::uint16_t sum = 0;
  for (std::size_t i = 0; i < 30; ++i)
    sum += bytes[i];
  bytes[30] = static_cast<std::uint8_t>(sum >> 8);
  bytes[31] = static_cast<std::uint8_t>(sum);
  return bytes;
}
// #169. The age saturates and stays stale, and the PMS5003T tail words are
// written only inside the declared ranges.
// The shared rule in pms_status.h, which both boards call (#169, #165).
void assert_shared_pms_rule() {
  using embedded_sensor_codecs::plantower::classify;
  using embedded_sensor_codecs::plantower::Reading;
  constexpr auto most = std::numeric_limits<std::uint32_t>::max();
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(1000, 2000) ==
                0);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(2000, 2000) ==
                0);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(2999, 2000) ==
                0);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(3000, 2000) ==
                1);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(
                    std::int64_t{most} * 1000, 0) == most);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(kSilentUs, 0) ==
                most);
  static_assert(embedded_sensor_codecs::plantower::frame_age_ms(
                    std::numeric_limits<std::int64_t>::max(),
                    std::numeric_limits<std::int64_t>::min()) == most);
  // Warm-up runs from the wake. A clock before the wake is still warming.
  static_assert(
      embedded_sensor_codecs::plantower::warming(29999999, 0, 30000000));
  static_assert(
      !embedded_sensor_codecs::plantower::warming(30000000, 0, 30000000));
  static_assert(embedded_sensor_codecs::plantower::warming(5, 10, 30000000));
  static_assert(!embedded_sensor_codecs::plantower::warming(40000010, 10000010,
                                                            30000000));
  // Missing, warming, stale, then the error byte, in that order.
  static_assert(classify({.present = false,
                          .warming = true,
                          .age_ms = most,
                          .sensor_error = 1},
                         5000) == Reading::Missing);
  static_assert(
      classify(
          {.present = true, .warming = true, .age_ms = most, .sensor_error = 1},
          5000) == Reading::Warming);
  static_assert(classify({.present = true, .age_ms = 5001, .sensor_error = 1},
                         5000) == Reading::Stale);
  static_assert(classify({.present = true, .age_ms = 5000, .sensor_error = 1},
                         5000) == Reading::SensorError);
  static_assert(classify({.present = true, .age_ms = 5000}, 5000) ==
                Reading::Valid);
  static_assert(classify({.present = true, .age_ms = most}, 5000) ==
                Reading::Stale);
}

void assert_silent_and_tail_gates() {
  assert_shared_pms_rule();
  auto pms = parsed_snapshot();
  pms.received_mono_us = 5000000;
  const std::int64_t now = pms.received_mono_us + kSilentUs;
  const auto silent = board_modules::aged(pms, now);
  assert(silent.age_ms == std::numeric_limits<std::uint32_t>::max());
  assert(board_modules::status_of(silent, now) == kPmsStale);
  Sample row{};
  pms_modules(row, silent, now);
  assert(row.data[pms_status] == kPmsStale && !row.valid[pm1_cf1_ug_m3] &&
         row.valid[pms_age_ms] &&
         row.data[pms_age_ms] == std::numeric_limits<std::uint32_t>::max());
  // The old cast wrapped this age to 1000 ms.
  assert(static_cast<std::uint32_t>(kSilentUs / 1000) == 1000);
  // A frame stamped after the row time is fresh, not 49.7 days old.
  assert(board_modules::aged(pms, pms.received_mono_us - 1500).age_ms == 0);

  // A PMSA003 on the PMS5003T parser. Smoke counts above 5 and 10 um would
  // read as 140.0 Cel and 120.0 % RH. Both stay null, PM stays.
  PmsSnapshot wired = parsed_snapshot();
  embedded_sensor_codecs::plantower::Parser parser{
      embedded_sensor_codecs::plantower::Model::Pms5003t};
  bool parsed = false;
  for (const auto byte : pmsa003_bytes(1400, 1200))
    parsed = push_frame(parser, byte, wired.frame);
  assert(parsed && wired.frame.temperature_deci_c == 1400 &&
         wired.frame.humidity_deci_percent == 1200);
  Sample pmsa{};
  pms_modules(pmsa, wired, kPmsWarmupUs);
  assert(pmsa.data[pms_status] == kPmsValid && pmsa.valid[pm25_cf1_ug_m3] &&
         !pmsa.valid[ambient_temperature_c] &&
         !pmsa.valid[relative_humidity_percent]);
  // A negative word is a count above 32767 there, also out of range.
  for (const auto byte : pmsa003_bytes(40000, 1001))
    parsed = push_frame(parser, byte, wired.frame);
  Sample big{};
  pms_modules(big, wired, kPmsWarmupUs);
  assert(parsed && !big.valid[ambient_temperature_c] &&
         !big.valid[relative_humidity_percent]);
  // Small counts fit both ranges and cannot be told from a climate reading.
  // pms5003t.md records this limit.
  for (const auto byte : pmsa003_bytes(23, 4))
    parsed = push_frame(parser, byte, wired.frame);
  Sample small{};
  pms_modules(small, wired, kPmsWarmupUs);
  assert(parsed && small.valid[ambient_temperature_c] &&
         small.valid[relative_humidity_percent]);

  for (const auto [deci, written] :
       {std::pair{-101, false}, std::pair{-100, true}, std::pair{600, true},
        std::pair{601, false}}) {
    auto edge = parsed_snapshot();
    edge.frame.temperature_deci_c = static_cast<std::int16_t>(deci);
    Sample out{};
    pms_modules(out, edge, kPmsWarmupUs);
    assert(out.data[pms_status] == kPmsValid &&
           out.valid[ambient_temperature_c] == written);
  }
}
void assert_gates() {
  assert_identity_rules();
  assert_warmup_from_wake();
  assert_frame_gap_rewarms();
  auto pms = parsed_snapshot();
  Sample warm{}, ready{}, stale{}, bad_model{}, bad_gauge{}, installed{};
  pms_modules(warm, pms, kPmsWarmupUs - 1);
  assert(warm.data[pms_status] == kPmsWarming &&
         !warm.valid[ambient_temperature_c]);
  pms.age_ms = kPmsStaleAfterMs;
  pms_modules(ready, pms, kPmsWarmupUs);
  assert(ready.data[pms_status] == kPmsValid && ready.valid[pm1_cf1_ug_m3]);
  const SensorProfile exact{"Plantower", "PMS5003T", "PMS5003T-202604081332",
                            true};
  Sample candidate{};
  pms_modules(candidate, pms, kPmsWarmupUs, exact);
  assert(candidate.data[pm25_batch_candidate_status] == kBatchCandidate &&
         candidate.valid[pm25_batch_candidate_ug_m3] &&
         candidate.data[sensor_serial_code] == 202604081332LL &&
         candidate.data[pm25_atmospheric_ug_m3] ==
             ready.data[pm25_atmospheric_ug_m3]);
  Sample longer_serial{};
  pms_modules(longer_serial, pms, kPmsWarmupUs,
              {"Plantower", "PMS5003T", "PMS5003T-2026040813327", true});
  assert(longer_serial.data[pm25_batch_candidate_status] == kBatchCandidate &&
         longer_serial.data[sensor_serial_code] == 2026040813327LL);
  Sample other_batch{};
  pms_modules(other_batch, pms, kPmsWarmupUs,
              {"Plantower", "PMS5003T", "PMS5003T-202605011332", true});
  assert(other_batch.data[pm25_batch_candidate_status] ==
             kBatchIdentityMismatch &&
         !other_batch.valid[pm25_batch_candidate_ug_m3]);
  Sample wrong_vendor{};
  pms_modules(wrong_vendor, pms, kPmsWarmupUs,
              {"Other", "PMS5003T", "PMS5003T-202604081332", true});
  assert(wrong_vendor.data[pm25_batch_candidate_status] ==
             kBatchIdentityMismatch &&
         !wrong_vendor.valid[sensor_serial_code]);
  Sample unavailable{};
  pms_modules(unavailable, pms, kPmsWarmupUs - 1, exact);
  assert(unavailable.data[pm25_batch_candidate_status] ==
             kBatchSourceUnavailable &&
         !unavailable.valid[pm25_batch_candidate_ug_m3]);
  ++pms.age_ms;
  pms_modules(stale, pms, kPmsWarmupUs);
  assert(stale.data[pms_status] == kPmsStale && !stale.valid[pm1_cf1_ug_m3]);
  pms.age_ms = 250;
  embedded_sensor_codecs::plantower::Parser wrong{
      embedded_sensor_codecs::plantower::Model::Pmsa003};
  for (const auto byte : sensor_bytes())
    static_cast<void>(push_frame(wrong, byte, pms.frame));
  pms_modules(bad_model, pms, kPmsWarmupUs);
  assert(bad_model.data[pms_status] == kPmsModelMismatch);
  assert(!bad_model.valid[ambient_temperature_c]);
  assert_silent_and_tail_gates();
  // Neither word read. The values stay out of the row.
  board_modules::write_gauge(bad_gauge,
                             {.battery_installed = true,
                              .reading = {.millivolts = 4200, .percent = 100}});
  assert(bad_gauge.data[gauge_status] == 1 && !bad_gauge.valid[battery_mv] &&
         !bad_gauge.valid[battery_percent]);
  const auto decoded = embedded_sensor_codecs::Max17048::decode(0xd200, 0x6400);
  assert(decoded.vcell_valid() && decoded.soc_valid() &&
         decoded.millivolts == 4200 && decoded.percent == 100);
  board_modules::write_gauge(installed,
                             {.battery_installed = true, .reading = decoded});
  assert(installed.data[gauge_status] == 2 && installed.valid[battery_mv] &&
         installed.valid[battery_percent]);
  const auto no_volts = embedded_sensor_codecs::Max17048::decode(0, 0x5000);
  assert(!no_volts.vcell_valid() && no_volts.soc_valid());
  const auto over_full =
      embedded_sensor_codecs::Max17048::decode(0xd5c0, 0x6bc9);
  assert(over_full.vcell_valid() && over_full.soc_valid() &&
         over_full.millivolts == 4275 && over_full.percent == 100);
  const auto wild = embedded_sensor_codecs::Max17048::decode(0xd200, 0xffff);
  assert(wild.vcell_valid() && !wild.soc_valid());
  Sample volts_only{};
  board_modules::write_gauge(volts_only,
                             {.battery_installed = true, .reading = wild});
  assert(volts_only.data[gauge_status] == 1 && volts_only.valid[battery_mv] &&
         volts_only.data[battery_mv] == 4200 &&
         !volts_only.valid[battery_percent]);
  Sample earlier{}, corrected{};
  apply_clock(earlier, 30000000, 15000000, 1788890000000000000LL, 1);
  const auto utc = earlier.data[event_time_utc_us];
  apply_clock(corrected, 40000000, 35000000, 1788889000000000000LL, 2);
  assert(corrected.data[clock_epoch] == 2);
  assert(corrected.data[event_time_utc_us] == 1788889005000000LL);
  assert(earlier.data[event_time_utc_us] == utc);
  Sample network{};
  apply_clock(network, 40000000, 35000000, 1788889000123456000LL, 3,
              kClockNetwork);
  assert(network.data[clock_status] == kClockNetwork);
  assert(network.valid[event_time_utc_us] &&
         network.data[event_time_utc_us] == 1788889005123456LL);
  assert(network.valid[clock_anchor_mono_us] &&
         network.valid[clock_anchor_utc_us]);
  Sample unsynced{};
  apply_clock(unsynced, 30000000, 0, 0, 0, kClockNetwork);
  assert(unsynced.data[clock_status] == kClockNone);
  assert(!unsynced.valid[event_time_utc_us]);
  assert_battery_gates();
  assert_row_equality();
  assert_module_inits();
  assert_i2c_sensors();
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
  assert_live_keys(kFields, field_count);
  if (argc == 2 && template_mode(argv[1]))
    return 0;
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
      const auto &field = kFields[i];
      std::printf(
          "%s{\"name\":\"%s\",\"type\":%u,\"procedure\":\"%s\","
          "\"unit\":\"%s\",\"validity\":\"%s\",\"property\":\"%s\","
          "\"field_id\":%zu,\"live\":\"%s\",\"decimals\":%u}",
          i ? "," : "", field.name, unsigned(field.type), field.procedure,
          field.unit, field.validity, field.property_uri, i + 1,
          field.live_key ? field.live_key : "", unsigned(field.decimals));
    }
    std::puts("]}");
    return 0;
  }
  if (argc != 4 && argc != 5)
    return 2;
  assert_gates();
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
  opensensor::battery::Monitor monitor{kBatteryThresholds};
  for (std::size_t i = 0; i < 90; ++i) {
    auto &row = rows[i];
    row.location = location;
    // The production path of collect(), with no receiver fix.
    const auto chosen =
        opensensor::gnss::select_location(row.location, std::nullopt, 0);
    oslogger::apply_cell(
        row, chosen.cell, chosen.source,
        {h3_cell_id, h3_resolution, location_source, geometry});
    const auto now = std::int64_t(10000000 + i * 10000000);
    row.integer(schema_version, kSchemaVersion);
    row.counter(device_id, 123);
    row.counter(boot_id_hi, 456);
    row.counter(boot_id_lo, 789);
    row.counter(sequence, i);
    row.counter(monotonic_us, now);
    row.counter(scheduled_us, now - 123);
    row.counter(sample_jitter_us, 123);
    apply_clock(row, now, 15000000, 1788890000000000000LL, anchored ? 1 : 0);
    row.counter(collection_completed_mono_us, now + 1234);
    auto pms = parsed_snapshot();
    pms.received_mono_us = now - 250000;
    pms.present = i != 0;
    if (i == 2)
      pms.age_ms = 5001;
    if (i == 3)
      pms.frame.sensor_error = 9;
    if (i == 4)
      pms.frame.particle_count_fields = 6;
    if (i == 6)
      pms.frame.humidity_deci_percent = 1001;
    pms_modules(row, pms, now,
                {"Plantower", "PMS5003T", "PMS5003T-202604081332", i != 5});
    BatteryHealth health{}; // i == 0, explicit no-battery configuration
    if (i != 0) {
      health.battery_installed = true;
      if (i == 1) {
        // Both basic reads failed, a default reading has no ok flag.
      } else if (i == 2) {
        // VCELL read, SOC NACKed. Voltage is published without SOC.
        health.reading =
            embedded_sensor_codecs::Max17048::decode(0xc800, 0x4b80);
        health.reading.soc_ok = false;
        health.extended = extended_ok();
      } else {
        health.reading =
            embedded_sensor_codecs::Max17048::decode(0xc800, 0x4b80);
        health.extended = extended_ok();
      }
      health.assessment = monitor.update(
          battery_sample(now / 1000, health.reading, health.extended));
    }
    gauge_modules(row, health);
    // Rows 0 to 3 hold the statuses 0 to 3 of both sensors, the rest are
    // valid. Row 5 has no number concentrations and no SPS30 status register.
    board_modules::Sen63cSnapshot sen63c{
        .present = i != 0,
        .measuring = true,
        .start_mono_us = i == 1 ? now - 1 : now - kSen6xPmWarmupUs,
        .has_values = true,
        .received_mono_us = i == 2 ? now - kSen6xStaleAfterUs - 1 : now,
        .values = {.mass = Sen6xDriver::decode_sen63c(
                       {11, 22, 33, 44, 4567, 0xFF38, 612})},
        .has_device_status = true,
        .device_status = i == 3 ? 1U << 11 : 0U,
        .status_mono_us = now};
    if (i != 5)
      sen63c.values.number =
          Sen6xDriver::decode_number_concentrations({101, 102, 103, 104, 105});
    board_modules::write_sen63c(row,
                                board_modules::sen63c_reading(sen63c, now));
    const board_modules::Sps30Snapshot sps30{
        .present = i != 0,
        .measuring = true,
        .start_mono_us = i == 1 ? now - 1 : now - kSps30WarmupUs,
        .has_values = true,
        .received_mono_us = i == 2 ? now - kSps30StaleAfterUs - 1 : now,
        .values = {.pm1_ug_m3 = 1.5F,
                   .pm25_ug_m3 = 2.5F,
                   .pm4_ug_m3 = 3.5F,
                   .pm10_ug_m3 = 4.5F,
                   .pm0p5_per_cm3 = 10.5F,
                   .pm1_per_cm3 = 11.5F,
                   .pm2p5_per_cm3 = 12.5F,
                   .pm4_per_cm3 = 13.5F,
                   .pm10_per_cm3 = 14.5F,
                   .typical_particle_size_um = 0.5F},
        .has_device_status = i != 5,
        .device_status = i == 3 ? 1U << 4 : 0U,
        .status_mono_us = now};
    board_modules::write_sps30(row, board_modules::sps30_reading(sps30, now));
  }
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
      footerfixture::build(json, 900, 1, compressed),
      footerfixture::geo(geo, writer, geometry), true);
  if (result.ok)
    result = writer.finish(metadata.entries.data(), metadata.count, kFirmware,
                           kCreatedBy);
  const bool closed = std::fclose(file) == 0;
  return result.ok && closed ? 0 : 4;
}
