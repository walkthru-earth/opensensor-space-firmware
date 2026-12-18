// CoreS3 row equality fixture (#17 step 6). The module table in
// sensor_modules.h, fed by the real m5_sources.h reads, and the pre-module
// collect in cores3_collect_reference.h run against the same fake M5Unified
// (tools/host_fakes/cores3_m5) and the same PMS snapshot. Their rows must be
// byte identical and their bus reads must come in the same order. Linked into
// the telemetry contract fixture, run by `telemetry_contract_fixture collect`.

#include "../firmware/esp-idf-cores3/bringup/m5_sources.h"
#include "../firmware/esp-idf-cores3/bringup/sensor_modules.h"
#include "cores3_collect_reference.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace telemetry;
using namespace telemetry::contract;
using telemetry::PmsSnapshot;

struct FakeLight {
  embedded_sensor_codecs::Ltr553Reading read() const {
    m5_fake::call("light.read");
    return reading;
  }
  bool available() const { return found; }
  bool found = false;
  embedded_sensor_codecs::Ltr553Reading reading{};
};

PmsSnapshot fake_latest{};
FakeLight fake_light{};

constinit board_modules::Sources fake_sources{
    .latest = &fake_latest,
    .read_imu = telemetry::m5_sources::read_imu,
    .read_light = [] { return telemetry::m5_sources::read_light(fake_light); },
    .read_power = telemetry::m5_sources::read_supply,
    .read_rtc = telemetry::m5_sources::read_rtc,
    .read_touch = telemetry::m5_sources::read_touch,
};
constexpr auto kFakeModules = board_modules::table(fake_sources);
// board.json segment order.
static_assert(kFakeModules.size() == 6 &&
              kFakeModules[0].procedure == "pmsa003" &&
              kFakeModules[1].procedure == "m5_imu" &&
              kFakeModules[2].procedure == "ltr553" &&
              kFakeModules[3].procedure == "m5_power" &&
              kFakeModules[4].procedure == "m5_rtc" &&
              kFakeModules[5].procedure == "m5_touch");

[[noreturn]] void fail(const std::string &what) {
  std::fprintf(stderr, "cores3 row equality: %s\n", what.c_str());
  std::abort();
}

// --- PMS cases --------------------------------------------------------------

struct PmsCase {
  const char *name;
  PmsSnapshot latest;
  std::int64_t now;
};

PmsSnapshot frame(std::int64_t received, std::int64_t wake) {
  PmsSnapshot pms{};
  for (std::size_t i = 0; i < 12; ++i)
    pms.values[i] = static_cast<std::uint16_t>(11 * i + 3);
  pms.values[11] = 0xFFFF;
  pms.received_mono_us = received;
  pms.last_wake_mono_us = wake;
  pms.frames = 812;
  pms.checksum_errors = 3;
  pms.length_errors = 1;
  pms.firmware = 0x91;
  pms.error = 0;
  pms.present = true;
  return pms;
}

std::vector<PmsCase> pms_cases() {
  constexpr std::int64_t now = 3 * kPmsWarmupUs;
  constexpr std::int64_t stale_us = std::int64_t{kPmsStaleAfterMs} * 1000;
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  std::vector<PmsCase> cases;
  PmsSnapshot counters{};
  counters.frames = 0xFFFFFFFF;
  counters.checksum_errors = 7;
  counters.length_errors = 0xFFFFFFFF;
  cases.push_back({"missing", PmsSnapshot{}, now});
  cases.push_back({"missing with counters", counters, now});
  cases.push_back({"boot warming", frame(1000, 0), 2000});
  cases.push_back({"warm-up edge less one", frame(kPmsWarmupUs - 2000, 0),
                   kPmsWarmupUs - 1});
  cases.push_back(
      {"warm-up edge", frame(kPmsWarmupUs - 2000, 0), kPmsWarmupUs});
  cases.push_back({"valid", frame(now - 250000, 0), now});
  cases.push_back({"stale edge", frame(now - stale_us, 0), now});
  cases.push_back(
      {"stale edge plus one", frame(now - stale_us - 1000, 0), now});
  cases.push_back({"stale", frame(now - 60 * stale_us, 0), now});
  // 2^32 ms plus 1 s, so the saturated age stays stale (#169).
  cases.push_back({"silent 49.7 days", frame(0, 0),
                   ((std::int64_t{1} << 32) + 1000) * 1000});
  auto error = frame(now - 250000, 0);
  error.error = 3;
  cases.push_back({"sensor error", error, now});
  auto warm_error = frame(1000, 0);
  warm_error.error = 0x80;
  cases.push_back({"warming sensor error", warm_error, 2000});
  // The re-wake after a silence (#39, #252). The sensor was seen long ago,
  // then a frame arrives after a gap over the stale limit, so main.cpp moves
  // the wake to that frame and the row warms up again.
  constexpr std::int64_t previous = now - 10 * stale_us;
  constexpr std::int64_t back = now;
  const auto rewake = pms_wake_after_frame(0, true, previous, back);
  if (rewake != back)
    fail("the silence did not move the wake");
  cases.push_back({"re-wake warming", frame(back, rewake), back + 1000000});
  cases.push_back({"re-wake warm-up edge less one",
                   frame(back + kPmsWarmupUs - 1000000, rewake),
                   back + kPmsWarmupUs - 1});
  cases.push_back({"re-wake valid",
                   frame(back + kPmsWarmupUs - 1000000, rewake),
                   back + kPmsWarmupUs});
  // A frame inside the stale limit keeps the old wake.
  const auto kept = pms_wake_after_frame(0, true, now - 1000000, now);
  if (kept != 0)
    fail("a frame inside the stale limit moved the wake");
  cases.push_back({"kept wake", frame(now, kept), now + 1000});
  // A wake stamped after the row time, and a frame after the row time.
  cases.push_back({"wake after row", frame(now - 1000, now + 1), now});
  cases.push_back({"frame after row", frame(now + 5000, 0), now});
  cases.push_back({"int64 extremes", frame(0, 0), kMax});
  cases.push_back({"negative received", frame(-1, 0), now});
  return cases;
}

// --- IMU cases --------------------------------------------------------------

struct ImuCase {
  const char *name;
  bool enabled;
  m5::IMU_Class::sensor_mask_t fresh;
  bool temperature_ok;
  float accel_x;
};

std::vector<ImuCase> imu_cases() {
  std::vector<ImuCase> cases;
  for (int mask = 0; mask < 8; ++mask)
    for (bool temperature : {false, true}) {
      const auto fresh = static_cast<m5::IMU_Class::sensor_mask_t>(mask);
      cases.push_back({"enabled", true, fresh, temperature, 0.0123F});
      cases.push_back({"disabled", false, fresh, temperature, -1.5F});
    }
  cases.push_back({"accel nan", true, m5::IMU_Class::sensor_mask_accel, true,
                   std::numeric_limits<float>::quiet_NaN()});
  cases.push_back({"accel inf", true, m5::IMU_Class::sensor_mask_accel, false,
                   std::numeric_limits<float>::infinity()});
  return cases;
}

void apply(const ImuCase &imu) {
  auto &fake = M5.Imu;
  fake.enabled = imu.enabled;
  fake.fresh = imu.fresh;
  fake.data = {.usec = 77,
               .accel = {imu.accel_x, -0.98F, 0.004F},
               .gyro = {1.25F, -250.5F, 0.0F},
               .mag = {9.0F, 8.0F, 7.0F}};
  fake.raw = {1, 2, 3, 4, 5, 6, -4096, 0, 32767};
  fake.temperature_ok = imu.temperature_ok;
  fake.temperature = 31.37F;
}

// --- Light cases ------------------------------------------------------------

struct LightCase {
  bool found;
  embedded_sensor_codecs::Ltr553Reading reading;
};

std::vector<LightCase> light_cases() {
  std::vector<LightCase> cases;
  for (unsigned bits = 0; bits < 128; ++bits)
    cases.push_back({.found = (bits & 1) != 0,
                     .reading = {.als_ch0 = 1234,
                                 .als_ch1 = 65535,
                                 .proximity = 2047,
                                 .als_valid = (bits & 2) != 0,
                                 .proximity_valid = (bits & 4) != 0,
                                 .io_error = (bits & 8) != 0,
                                 .als_fresh = (bits & 16) != 0,
                                 .proximity_fresh = (bits & 32) != 0,
                                 .proximity_saturated = (bits & 64) != 0}});
  return cases;
}

// --- Power cases ------------------------------------------------------------

struct PowerCase {
  const char *name;
  bool status_ok;
  std::uint8_t status;
  bool vbus_ok;
  std::int32_t vbus_mv;
  bool battery_ok;
  std::int32_t battery_mv;
  bool level_ok;
  std::uint8_t level;
  bool port_ok;
  std::uint8_t port;
};

constexpr std::array kPowerCases{
    PowerCase{"all failed", false, 0, false, 0, false, 0, false, 0, false, 0},
    PowerCase{"usb charged", true, 0x20, true, 5012, true, 4105, true, 87, true,
              0x22},
    PowerCase{"no usb", true, 0x00, true, 5012, true, 3700, true, 40, true,
              0x00},
    PowerCase{"vbus read failed", true, 0x20, false, 0, true, 3900, true, 55,
              true, 0x02},
    PowerCase{"vbus full scale", true, 0x20, true, 0x3FFF, true, 3900, false, 0,
              true, 0x20},
    PowerCase{"no battery", true, 0x20, true, 4980, true, 0x3FFF, true, 0,
              false, 0},
    PowerCase{"level over 100", true, 0x20, true, 5000, true, 4200, true, 101,
              true, 0xFF},
    PowerCase{"battery low edge", true, 0x00, false, 0, true, 2500, true, 0,
              true, 0x00},
};

constexpr std::array kChargeStates{
    m5::charge_state_t::not_initialized,
    m5::charge_state_t::io_error,
    m5::charge_state_t::undetermined,
    m5::charge_state_t::unsupported,
    m5::charge_state_t::charging,
    m5::charge_state_t::not_charging,
    m5::charge_state_t::full,
    m5::charge_state_t::disabled,
    m5::charge_state_t::discharging,
    m5::charge_state_t::idle,
};

void put14(std::uint8_t reg, std::int32_t mv) {
  M5.Power.Axp2101.registers[reg] = static_cast<std::uint8_t>(mv >> 8);
  M5.Power.Axp2101.registers[reg + 1] = static_cast<std::uint8_t>(mv & 0xFF);
}

void apply(const PowerCase &power, m5::charge_state_t charge) {
  using namespace telemetry::power;
  auto &axp = M5.Power.Axp2101;
  axp.ok = {};
  axp.registers = {};
  axp.ok[kAxpStatus] = power.status_ok;
  axp.registers[kAxpStatus] = power.status;
  axp.ok[kAxpVbus] = power.vbus_ok;
  put14(kAxpVbus, power.vbus_mv);
  axp.ok[kAxpBattery] = power.battery_ok;
  put14(kAxpBattery, power.battery_mv);
  axp.ok[kAxpLevel] = power.level_ok;
  axp.registers[kAxpLevel] = power.level;
  M5.In_I2C.ok = power.port_ok;
  M5.In_I2C.value = power.port;
  M5.Power.charge = charge;
}

// --- RTC and touch cases ----------------------------------------------------

struct RtcCase {
  bool enabled;
  bool read_ok;
  m5::rtc_datetime_t value;
};

std::vector<RtcCase> rtc_cases() {
  m5::rtc_datetime_t now{};
  now.date.year = 2026;
  now.date.month = 12;
  now.date.date = 1;
  now.time.hours = 23;
  now.time.minutes = 5;
  now.time.seconds = 9;
  m5::rtc_datetime_t odd{};
  odd.date.year = -1;
  odd.date.month = -128;
  odd.date.date = 127;
  odd.time.hours = -1;
  odd.time.minutes = 127;
  odd.time.seconds = -128;
  return {{false, true, now},
          {true, false, now},
          {true, true, now},
          {true, true, odd},
          {true, true, m5::rtc_datetime_t{}}};
}

struct TouchCase {
  std::uint8_t count;
  m5::touch_detail_t detail;
};

constexpr std::array kTouchCases{
    TouchCase{0, {.x = 12, .y = 34}},
    TouchCase{1, {.x = 10, .y = 200}},
    TouchCase{2, {.x = 319, .y = 239}},
    TouchCase{255, {.x = -1, .y = -32768}},
};

void apply(const RtcCase &rtc) {
  M5.Rtc.enabled = rtc.enabled;
  M5.Rtc.read_ok = rtc.read_ok;
  M5.Rtc.value = rtc.value;
}

void apply(const TouchCase &touch) {
  M5.Touch.count = touch.count;
  M5.Touch.detail = touch.detail;
}

// --- The comparison ---------------------------------------------------------

std::array<bool, kMaxColumns> seen{};

void compare(const std::string &name, std::int64_t now) {
  oslogger::Row expected{}, actual{};
  m5_fake::trace.clear();
  reference::collect(expected, now, fake_latest, fake_light);
  const std::string expected_trace = m5_fake::trace;
  m5_fake::trace.clear();
  board_modules::collect(kFakeModules, actual, now);
  if (std::memcmp(expected.data.data(), actual.data.data(),
                  sizeof(expected.data)) != 0 ||
      std::memcmp(expected.valid.data(), actual.valid.data(),
                  sizeof(expected.valid)) != 0)
    fail("row differs, " + name);
  if (m5_fake::trace != expected_trace)
    fail("bus reads differ, " + name + "\n  reference " + expected_trace +
         "\n  modules   " + m5_fake::trace);
  for (std::size_t i = 0; i < seen.size(); ++i)
    seen[i] = seen[i] || actual.valid[i] != 0;
}

// --- Golden rows ------------------------------------------------------------

// Rows written out by hand from the column rules, so an edit made the same
// way in the reference and in a module still fails here. Both collects must
// give these exact bytes. Each expected value names its own column, and
// every other column must stay null and zero.
struct Golden {
  const char *name;
  std::int64_t now;
  oslogger::Row row;
};

void expect_golden(const Golden &golden) {
  oslogger::Row module{}, old{};
  board_modules::collect(kFakeModules, module, golden.now);
  reference::collect(old, golden.now, fake_latest, fake_light);
  for (const auto *row : {&module, &old}) {
    const char *who = row == &module ? "modules" : "reference";
    for (std::size_t i = 0; i < kMaxColumns; ++i)
      if (row->valid[i] != golden.row.valid[i] ||
          row->data[i] != golden.row.data[i])
        fail(std::string("golden row ") + golden.name + ", " + who +
             " column " +
             (i < field_count ? std::string(kFields[i].name)
                              : std::to_string(i)));
  }
}

// A stale PMS frame, IMU off, no light sensor, every power read failed, RTC
// off and one finger down.
Golden golden_stale_touch() {
  constexpr std::int64_t now = 90000000;
  fake_latest = frame(84000000, 0); // 6000 ms old, over the 5000 ms limit
  apply(ImuCase{"golden off", false, m5::IMU_Class::sensor_mask_none, false,
                0.5F});
  fake_light = FakeLight{};
  apply(kPowerCases[0], m5::charge_state_t::not_initialized);
  apply(RtcCase{false, true, m5::rtc_datetime_t{}});
  apply(TouchCase{1, {.x = 10, .y = 200}});
  Golden golden{"stale pms and touch", now, {}};
  auto &row = golden.row;
  row.integer(pms_status, 2); // stale, so no PM values
  row.counter(pms_frames, 812);
  row.counter(pms_checksum_errors, 3);
  row.counter(pms_length_errors, 1);
  row.counter(pms_age_ms, 6000);
  row.counter(pms_received_mono_us, 84000000);
  row.integer(pms_firmware, 0x91);
  row.integer(pms_error, 0);
  row.integer(imu_fresh_mask, 0);
  row.integer(light_status, 0);     // unavailable
  row.integer(proximity_status, 0); // unavailable
  row.integer(charging_status, 2);  // unknown
  row.integer(rtc_read_ok, 0);
  row.integer(touch_points, 1);
  row.integer(touch_x_px, 10);
  row.integer(touch_y_px, 200);
  return golden;
}

// A valid PMS frame, every IMU vector fresh, a valid light read, USB power
// while charging, a good RTC read and two fingers down.
Golden golden_valid() {
  constexpr std::int64_t now = 90000000;
  fake_latest = frame(89750000, 0); // 250 ms old
  apply(ImuCase{"golden on", true, static_cast<m5::IMU_Class::sensor_mask_t>(7),
                true, 0.0123F});
  fake_light.found = true;
  fake_light.reading = {.als_ch0 = 1234,
                        .als_ch1 = 65535,
                        .proximity = 2047,
                        .als_valid = true,
                        .proximity_valid = true,
                        .io_error = false,
                        .als_fresh = true,
                        .proximity_fresh = true,
                        .proximity_saturated = false};
  apply(kPowerCases[1], m5::charge_state_t::charging);
  m5::rtc_datetime_t clock{};
  clock.date.year = 2026;
  clock.date.month = 12;
  clock.date.date = 1;
  clock.time.hours = 23;
  clock.time.minutes = 5;
  clock.time.seconds = 9;
  apply(RtcCase{true, true, clock});
  apply(TouchCase{2, {.x = 319, .y = 239}});
  Golden golden{"valid", now, {}};
  auto &row = golden.row;
  row.integer(pms_status, 4);
  row.counter(pms_frames, 812);
  row.counter(pms_checksum_errors, 3);
  row.counter(pms_length_errors, 1);
  row.counter(pms_age_ms, 250);
  row.counter(pms_received_mono_us, 89750000);
  row.integer(pms_firmware, 0x91);
  row.integer(pms_error, 0);
  row.integer(pm1_cf1_ug_m3, 3);
  row.integer(pm25_cf1_ug_m3, 14);
  row.integer(pm10_cf1_ug_m3, 25);
  row.integer(pm1_atmospheric_ug_m3, 36);
  row.integer(pm25_atmospheric_ug_m3, 47);
  row.integer(pm10_atmospheric_ug_m3, 58);
  row.integer(particles_gt03_per_01l, 69);
  row.integer(particles_gt05_per_01l, 80);
  row.integer(particles_gt10_per_01l, 91);
  row.integer(particles_gt25_per_01l, 102);
  row.integer(particles_gt50_per_01l, 113);
  row.integer(particles_gt100_per_01l, 65535);
  row.integer(imu_fresh_mask, 7);
  row.number(accel_x_g, 0.0123F);
  row.number(accel_y_g, -0.98F);
  row.number(accel_z_g, 0.004F);
  row.number(gyro_x_dps, 1.25F);
  row.number(gyro_y_dps, -250.5F);
  row.number(gyro_z_dps, 0.0F);
  row.integer(mag_x_raw, -4096);
  row.integer(mag_y_raw, 0);
  row.integer(mag_z_raw, 32767);
  row.number(imu_temperature_c, 31.37F);
  row.integer(light_status, 3);     // valid
  row.integer(proximity_status, 3); // valid
  row.integer(light_ch0_raw, 1234);
  row.integer(light_ch1_raw, 65535);
  row.integer(proximity_raw, 2047);
  row.integer(vbus_mv, 5012);
  row.integer(battery_mv, 4105);
  row.integer(battery_percent, 87);
  row.integer(charging_status, 1);     // charging
  row.integer(external_5v_enabled, 1); // port 0x22, bit 0x02
  row.integer(usb_output_enabled, 1);  // port 0x22, bit 0x20
  row.integer(rtc_read_ok, 1);
  row.integer(rtc_date_yyyymmdd, 20261201);
  row.integer(rtc_time_hhmmss, 230509);
  row.integer(touch_points, 2);
  row.integer(touch_x_px, 319);
  row.integer(touch_y_px, 239);
  return golden;
}

// The module inits (#17). init_all runs the PMSA003 frame wait and then the
// LTR-553 start, the bring-up order of board_begin before modules. A PMS
// UART the board could not install skips the wait. The probe result passes
// through, so no frame and a frame with a sensor error stay apart.
std::string init_calls;
std::expected<void, board_modules::pmsa003::InitError> init_pms_result{};
bool init_light_ok = true;
std::expected<void, board_modules::pmsa003::InitError> fake_probe_pms() {
  init_calls += 'p';
  return init_pms_result;
}
bool fake_start_light() {
  init_calls += 'l';
  return init_light_ok;
}
constinit board_modules::Sources init_sources{.probe_pms = fake_probe_pms,
                                              .start_light = fake_start_light};
constexpr auto kInitModules = board_modules::table(init_sources);

void expect_module_inits() {
  init_sources.pms_uart_ready = true;
  ossensor::init_all(kInitModules);
  if (init_calls != "pl")
    fail("init order " + init_calls);
  init_calls.clear();
  init_sources.pms_uart_ready = false;
  init_light_ok = false;
  const auto pms = ossensor::init_module(kInitModules[0]);
  if (pms ||
      pms.error() != ossensor::init_error(
                         board_modules::pmsa003::InitError::bus_unavailable))
    fail("init pmsa003 without a UART");
  init_sources.pms_uart_ready = true;
  init_pms_result =
      std::unexpected(board_modules::pmsa003::InitError::no_valid_frame);
  const auto frame = ossensor::init_module(kInitModules[0]);
  if (frame ||
      frame.error() != ossensor::init_error(
                           board_modules::pmsa003::InitError::no_valid_frame))
    fail("init pmsa003 without a frame");
  init_pms_result =
      std::unexpected(board_modules::pmsa003::InitError::sensor_error);
  const auto faulted = ossensor::init_module(kInitModules[0]);
  if (faulted ||
      faulted.error() !=
          ossensor::init_error(board_modules::pmsa003::InitError::sensor_error))
    fail("init pmsa003 with a sensor error frame");
  if (ossensor::init_error(board_modules::pmsa003::InitError::sensor_error) ==
      ossensor::init_error(board_modules::pmsa003::InitError::no_valid_frame))
    fail("init pmsa003 sensor error shares the no frame code");
  init_pms_result = {};
  if (!ossensor::init_module(kInitModules[0]))
    fail("init pmsa003 with a clean frame");
  const auto light = ossensor::init_module(kInitModules[2]);
  if (light ||
      light.error() !=
          ossensor::init_error(board_modules::ltr553::InitError::unavailable))
    fail("init ltr553 not found");
  for (const std::size_t index : {1U, 3U, 4U, 5U})
    if (!ossensor::init_module(kInitModules[index]))
      fail("a module without init failed");
  if (init_calls != "pppl")
    fail("init calls " + init_calls);
}
} // namespace

// Each dimension runs every case while the others rotate through theirs, so
// every case of every module meets several cases of the rest.
int cores3_collect_equality() {
  expect_module_inits();
  expect_golden(golden_stale_touch());
  expect_golden(golden_valid());
  const auto pms = pms_cases();
  const auto imu = imu_cases();
  const auto light = light_cases();
  const auto rtc = rtc_cases();
  const std::size_t power = kPowerCases.size() * kChargeStates.size();
  const std::size_t total = pms.size() + imu.size() + light.size() + power +
                            rtc.size() + kTouchCases.size();
  std::size_t compared = 0;
  for (std::size_t round = 0; round < 3; ++round)
    for (std::size_t i = 0; i < total; ++i) {
      const std::size_t k = i * (round + 1) + round;
      const auto &p = pms[(k + 0) % pms.size()];
      const auto &m = imu[(k + 1) % imu.size()];
      const auto &l = light[(k + 2) % light.size()];
      const std::size_t w = (k + 3) % power;
      const auto &r = rtc[(k + 4) % rtc.size()];
      const auto &t = kTouchCases[(k + 5) % kTouchCases.size()];
      fake_latest = p.latest;
      apply(m);
      fake_light.found = l.found;
      fake_light.reading = l.reading;
      apply(kPowerCases[w / kChargeStates.size()],
            kChargeStates[w % kChargeStates.size()]);
      apply(r);
      apply(t);
      compare(std::string(p.name) + ", imu " + m.name + ", power " +
                  kPowerCases[w / kChargeStates.size()].name,
              p.now);
      ++compared;
    }
  // Every dimension in full against one base of the others.
  for (const auto &p : pms) {
    fake_latest = p.latest;
    compare(p.name, p.now);
    ++compared;
  }
  for (const auto &l : light) {
    fake_light.found = l.found;
    fake_light.reading = l.reading;
    compare("light", 1);
    ++compared;
  }
  for (const auto &w : kPowerCases)
    for (const auto charge : kChargeStates) {
      apply(w, charge);
      compare(std::string("power ") + w.name, 1);
      ++compared;
    }
  // Every module column is written in some row, except the ones no driver
  // fills (battery_current_ma). No row writes a column outside the modules.
  for (std::size_t i = 0; i < field_count; ++i) {
    const std::string_view procedure = kFields[i].procedure;
    const bool module = procedure == "pmsa003" || procedure == "m5_imu" ||
                        procedure == "m5_imu_aux" || procedure == "ltr553" ||
                        procedure == "m5_power" || procedure == "m5_rtc" ||
                        procedure == "m5_touch";
    const bool never = i == battery_current_ma;
    if (seen[i] != (module && !never))
      fail(std::string("column coverage, ") + kFields[i].name);
  }
  std::printf("%zu\n", compared);
  return 0;
}
