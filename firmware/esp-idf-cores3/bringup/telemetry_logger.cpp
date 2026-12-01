#include "telemetry_logger.h"
#include "debug_log.h"
#include "ltr553.h"
#include "power_registers.h"
#include "telemetry_contract.h"
#include <M5Unified.h>
#include <ctime>
#include <fat_capacity.h>
#include <os_logger.h>
#include <os_stac_item.h>
#include <utc_clock.h>

namespace telemetry {
namespace {
using namespace contract;
Ltr553 light_sensor;
PmsSnapshot latest;

// Each power register through the status returning read, so a bus fault
// leaves its column null instead of M5Unified's folded 0 (#166).
power::Byte read_axp_byte(std::uint8_t reg) {
  power::Byte byte;
  byte.ok = M5.Power.Axp2101.readRegister(reg, &byte.value, 1);
  return byte;
}

power::Word14 read_axp_word(std::uint8_t reg) {
  std::uint8_t bytes[2] = {};
  const bool ok = M5.Power.Axp2101.readRegister(reg, bytes, sizeof bytes);
  return {.ok = ok, .high = bytes[0], .low = bytes[1]};
}

power::Reading read_power() {
  constexpr std::uint32_t kAw9523Frequency = 100000;
  power::Registers registers{
      .status = read_axp_byte(power::kAxpStatus),
      .vbus = {},
      .battery = {},
      .level = {},
      .port0 = {},
  };
  // The VBUS status and its ADC are read back to back, as M5Unified does.
  if (registers.status.ok && (registers.status.value & power::kVbusGood))
    registers.vbus = read_axp_word(power::kAxpVbus);
  registers.battery = read_axp_word(power::kAxpBattery);
  registers.level = read_axp_byte(power::kAxpLevel);
  registers.port0.ok =
      M5.In_I2C.readRegister(power::kAw9523Address, power::kAwPort0,
                             &registers.port0.value, 1, kAw9523Frequency);
  return power::decode(registers);
}

// charging_status maps M5Unified charge_state_t through the library's own
// state sets, so a model that learns a finer state keeps its code. States that
// were not read (not initialized, I2C error, undetermined, unsupported) are
// unknown. telemetry_classes.inc names the codes through ChargingStatus.
constexpr ChargingStatus charging_status_of(m5::charge_state_t state) {
  if (m5::charge_states_any_charging.contains(state))
    return kChargingCharging;
  if (m5::charge_states_any_not_charging.contains(state))
    return kChargingDischarging;
  return kChargingUnknown;
}
static_assert(
    charging_status_of(m5::charge_state_t::charging) == kChargingCharging &&
        charging_status_of(m5::charge_state_t::not_charging) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::full) == kChargingDischarging &&
        charging_status_of(m5::charge_state_t::disabled) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::discharging) ==
            kChargingDischarging &&
        charging_status_of(m5::charge_state_t::idle) == kChargingDischarging &&
        charging_status_of(m5::charge_state_t::not_initialized) ==
            kChargingUnknown &&
        charging_status_of(m5::charge_state_t::io_error) == kChargingUnknown &&
        charging_status_of(m5::charge_state_t::undetermined) ==
            kChargingUnknown &&
        charging_status_of(m5::charge_state_t::unsupported) == kChargingUnknown,
    "charging_status must follow the M5Unified charge state sets");

} // namespace

power::Reading read_power_now() { return read_power(); }

namespace {
void collect(oslogger::Row &row, std::int64_t now, std::int64_t, void *) {
  const auto &pms = latest;
  const PmsStatus status = contract::pms_status_of(
      pms.present, now, pms.received_mono_us, pms.last_wake_mono_us, pms.error);
  row.integer(pms_status, status);
  if (pms.present) {
    row.counter(pms_age_ms, plantower::frame_age_ms(now, pms.received_mono_us));
    row.counter(pms_received_mono_us, pms.received_mono_us);
    row.integer(pms_firmware, pms.firmware);
    row.integer(pms_error, pms.error);
  }
  if (status == kPmsValid)
    for (std::size_t i = 0; i < 12; ++i)
      row.integer(static_cast<Field>(pm1_cf1_ug_m3 + i), pms.values[i]);
  row.counter(pms_frames, pms.frames);
  row.counter(pms_checksum_errors, pms.checksum_errors);
  row.counter(pms_length_errors, pms.length_errors);
  const auto fresh =
      M5.Imu.isEnabled() ? M5.Imu.update() : m5::IMU_Class::sensor_mask_none;
  row.integer(imu_fresh_mask, fresh);
  m5::IMU_Class::imu_data_t imu{};
  M5.Imu.getImuData(&imu);
  if (fresh & m5::IMU_Class::sensor_mask_accel) {
    row.number(accel_x_g, imu.accel.x);
    row.number(accel_y_g, imu.accel.y);
    row.number(accel_z_g, imu.accel.z);
  }
  if (fresh & m5::IMU_Class::sensor_mask_gyro) {
    row.number(gyro_x_dps, imu.gyro.x);
    row.number(gyro_y_dps, imu.gyro.y);
    row.number(gyro_z_dps, imu.gyro.z);
  }
  if (fresh & m5::IMU_Class::sensor_mask_mag) {
    row.integer(mag_x_raw, M5.Imu.getRawData(6));
    row.integer(mag_y_raw, M5.Imu.getRawData(7));
    row.integer(mag_z_raw, M5.Imu.getRawData(8));
  }
  float temperature;
  if (M5.Imu.isEnabled() && M5.Imu.getTemp(&temperature))
    row.number(imu_temperature_c, temperature);
  const auto light = light_sensor.read();
  row.integer(light_status, !light_sensor.available() ? kLightUnavailable
                            : light.io_error          ? kLightIoError
                            : !light.als_fresh        ? kLightNotFresh
                            : light.als_valid         ? kLightValid
                                                      : kLightInvalid);
  row.integer(proximity_status, !light_sensor.available()
                                    ? kProximityUnavailable
                                : light.io_error         ? kProximityIoError
                                : !light.proximity_fresh ? kProximityNotFresh
                                : light.proximity_valid  ? kProximityValid
                                                         : kProximitySaturated);
  if (light.als_valid) {
    row.integer(light_ch0_raw, light.als_ch0);
    row.integer(light_ch1_raw, light.als_ch1);
  }
  if (light.proximity_valid)
    row.integer(proximity_raw, light.proximity);
  const auto supply = read_power();
  if (supply.vbus_mv)
    row.integer(vbus_mv, *supply.vbus_mv);
  if (supply.battery_mv)
    row.integer(battery_mv, *supply.battery_mv);
  if (supply.battery_percent)
    row.integer(battery_percent, *supply.battery_percent);
  row.integer(charging_status, charging_status_of(M5.Power.getChargeState()));
  // CoreS3 getBatteryCurrent() is an unsupported constant zero. Leave null.
  if (supply.external_5v)
    row.integer(external_5v_enabled, *supply.external_5v);
  if (supply.usb_output)
    row.integer(usb_output_enabled, *supply.usb_output);
  m5::rtc_datetime_t rtc{};
  const bool rtc_ok = M5.Rtc.isEnabled() && M5.Rtc.getDateTime(&rtc);
  row.integer(rtc_read_ok, rtc_ok);
  if (rtc_ok) {
    row.integer(rtc_date_yyyymmdd,
                rtc.date.year * 10000 + rtc.date.month * 100 + rtc.date.date);
    row.integer(rtc_time_hhmmss, rtc.time.hours * 10000 +
                                     rtc.time.minutes * 100 + rtc.time.seconds);
  }
  row.integer(touch_points, M5.Touch.getCount());
  if (M5.Touch.getCount()) {
    const auto &touch = M5.Touch.getDetail();
    row.integer(touch_x_px, touch.x);
    row.integer(touch_y_px, touch.y);
  }
}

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
      .self_test_field = "pm25_atmospheric_ug_m3",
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
  const bool light = light_sensor.begin();
  oslog.printf("PARQUET HARDWARE board=cores3 light_available=%s\n",
               light ? "true" : "false");
  return oslogger::begin(logger_config, hooks, sd_mounted);
}
PmsReading pms_reading(bool present, std::int64_t now_us,
                       std::int64_t received_mono_us, std::int64_t wake_mono_us,
                       std::uint8_t sensor_error) {
  const auto status = contract::pms_status_of(present, now_us, received_mono_us,
                                              wake_mono_us, sensor_error);
  // Class names are string literals, so data() is terminated.
  return {.status = status,
          .name = contract::pms_status_name(status).data(),
          .age_ms = plantower::frame_age_ms(now_us, received_mono_us)};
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
