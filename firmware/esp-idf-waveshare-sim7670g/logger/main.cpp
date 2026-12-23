#include "../board_io.h"
#include "pms5003t_identity.h"
#include "sensor_bringup.h"
#include "sensor_modules.h"
#include "telemetry_contract.h"
#include <debug_log.h>
#include <device_config.h>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <embedded_sensor_codecs/max17048.h>
#include <embedded_sensor_codecs/pms_frame.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_psram.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <flash_volume.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <log_persist.h>
#include <nvs_flash.h>
#include <os_console.h>
#include <os_gnss_reader.h>
#include <os_logger.h>
#include <os_stac_item.h>
#include <power.h>
#include <sdkconfig.h>

#include <array>
#include <optional>
#include <utility>

#ifndef CONFIG_SPIRAM
#error The Waveshare logger requires the qualified 8 MB OPI PSRAM target.
#endif

namespace {
using namespace telemetry::contract;
using board::kGaugeScl;
using board::kGaugeSda;
using board::kSdClk;
using board::kSdCmd;
using board::kSdData0;
using board::kSensorRx;
using board::kSensorTx;
// SIM7670G GNSS on UART2, ESP32-S3-A-SIM7670X-4G-HAT V2.0 schematic. ESP TX
// GPIO18 to modem RXD, ESP RX GPIO17 from modem TXD. GPIO21 enables the modem
// supply, wired OR with the 4G DIP switch, so it is driven high and never low.
// GPIO45 (DTR, a strapping pin) and GPIO40 (RI) stay unconfigured.
constexpr int kGnssTx = 18;
constexpr int kGnssRx = 17;
constexpr gpio_num_t kModemPower = GPIO_NUM_21;
// The owner installed an 18650 and verified battery-only operation. A gauge
// ACK alone cannot prove presence; set false if this image is used without it.
constexpr bool kBatteryInstalled = true;
// The wired PMS5003T decides which provisioned identities the runtime keeps.
constexpr config::SensorPolicy kSensorPolicy{
    pms5003t::kVendor, pms5003t::kModel, pms5003t::valid_serial};

embedded_sensor_codecs::plantower::Parser parser{
    embedded_sensor_codecs::plantower::Model::Pms5003t};
PmsSnapshot latest;
bool logging = false;
bool storage_mounted = false;
bool gauge_bus_ready = false;
const embedded_sensor_codecs::Max17048 gauge{
    {nullptr, board::gauge_read, board::gauge_write}};
opensensor::battery::Monitor battery_monitor{kBatteryThresholds};

// Main loop only. Reads VCELL/SOC, then the diagnostic registers, feeds the
// shared classifier and reports the state to the logger runtime.
BatteryHealth read_gauge(std::int64_t now) {
  BatteryHealth health;
  if (!kBatteryInstalled)
    return health;
  health.battery_installed = true;
  if (gauge_bus_ready) {
    health.reading = gauge.read();
    // Skip the diagnostic registers when both basic reads failed, so a hung
    // bus costs two timeouts per sample instead of nine.
    if (health.reading.vcell_ok || health.reading.soc_ok)
      health.extended = gauge.read_extended();
  }
  health.assessment = battery_monitor.update(
      battery_sample(now / 1000, health.reading, health.extended));
  static unsigned diagnostics = 0;
  if (gauge_bus_ready && diagnostics++ < 6)
    oslog.printf(
        "OS GAUGE read vcell_ok=%u soc_ok=%u error=%d vcell_raw=%u "
        "soc_raw=%u vcell_plausible=%u soc_plausible=%u crate_raw=%d "
        "status=0x%04x mode=0x%04x\n",
        health.reading.vcell_ok, health.reading.soc_ok,
        board::gauge_last_error(), health.reading.raw_vcell,
        health.reading.raw_soc, health.reading.vcell_plausible,
        health.reading.soc_plausible,
        static_cast<int>(static_cast<std::int16_t>(health.extended.crate.raw)),
        health.extended.status.raw, health.extended.mode.raw);
  oslogger::report_battery(
      health.assessment.state,
      health.reading.vcell_valid() ? health.reading.millivolts : -1,
      gauge_mode_name(health.extended));
  return health;
}

// The max17048 module init, boot only, before logging starts and after
// init_board started the gauge bus. A set reset indicator means the gauge
// lost power or reset, so its SOC needs the settling window. Clear it once
// so a later reset is visible again.
void check_gauge_reset() {
  if (!kBatteryInstalled)
    return;
  const auto ext = gauge.read_extended();
  const bool ri =
      ext.status_bit(embedded_sensor_codecs::Max17048Extended::kStatusRi);
  oslog.printf("OS GAUGE status=0x%04x status_ok=%u ri=%u version=0x%04x "
               "hibrt=0x%04x config=0x%04x\n",
               ext.status.raw, ext.status.ok, ri, ext.version.raw,
               ext.hibrt.raw, ext.config.raw);
  if (!ri)
    return;
  battery_monitor.note_gauge_reset(esp_timer_get_time() / 1000);
  const auto result = gauge.clear_reset_indicator();
  oslog.printf("OS GAUGE ri_clear=%s error=%d\n",
               embedded_sensor_codecs::clear_result_name(result),
               board::gauge_last_error());
}

// The battery_health module init, boot only. The thresholds are compile time
// values, so this only logs a bad build.
bool check_thresholds() {
  if (!kBatteryInstalled || battery_monitor.configured())
    return true;
  oslog.println("OS ERROR operation=battery-thresholds reason=invalid");
  return false;
}

// The SEN63C and the SPS30 on the gauge bus (#292), see sensor_bringup.h.
// Board task only.
constexpr board_modules::Host kSensorHost{
    .now_us = esp_timer_get_time,
    .print = [](const char *line) { oslog.printf("%s", line); },
    .bus_error = board::sensor_last_error,
};
constinit board_modules::Sen63cSnapshot sen63c_snapshot{};
constinit board_modules::Sps30Snapshot sps30_snapshot{};
constinit board_modules::Sen63cSensor sen63c_sensor{
    {.write = board::sensor_write,
     .read = board::sensor_read,
     .delay_ms = board::sensor_delay_ms},
    kSensorHost,
    sen63c_snapshot};
constinit board_modules::Sps30Sensor sps30_sensor{
    {.write = board::sensor_write,
     .read = board::sensor_read,
     .delay_ms = board::sensor_delay_ms},
    kSensorHost,
    sps30_snapshot};
bool start_sen63c() { return sen63c_sensor.begin(); }
bool start_sps30() { return sps30_sensor.begin(); }

// The sensor modules of board.json (#17 step 5). read_gauge runs once per
// row, in table order. The four init entries run once from init_board.
constinit board_modules::Sources sources{
    .latest = &latest,
    .read_gauge = read_gauge,
    .sen63c = &sen63c_snapshot,
    .sps30 = &sps30_snapshot,
    .check_gauge_reset = check_gauge_reset,
    .check_thresholds = check_thresholds,
    .start_sen63c = start_sen63c,
    .start_sps30 = start_sps30,
};
static constexpr auto kModules = board_modules::table(sources);

// The sensors that answer, for the footer `sensors` and `health` (decision
// 0008). The logger keeps each one until the next boot.
void report_sensors() {
  oslogger::report_sensor_errors({.checksum = latest.checksum_errors,
                                  .length = latest.length_errors,
                                  .last_error = latest.frame.sensor_error});
  // A lambda, so this is a direct call that the stack check can follow.
  board_modules::each_sensor(latest, sen63c_snapshot, sps30_snapshot,
                             [](const oslogger::SensorReport &sensor) {
                               oslogger::report_sensor(sensor);
                             });
}

// The deadline of the last sample, for the sensor polls. Board task only.
std::int64_t last_deadline_us = 0;
void collect(oslogger::Row &row, std::int64_t now, std::int64_t deadline_us,
             void *) {
  last_deadline_us = deadline_us;
  board_modules::collect(kModules, row, now);
  report_sensors();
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
const oslogger::Config kLoggerConfig{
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
    .ble_name_prefix = kBleNamePrefix,
    .descriptor = kTemplateJson,
    .descriptor_bytes = sizeof(kTemplateJson) - 1,
    .descriptor_sha256 = kDescriptorSha256,
    .template_href = kTemplateHref,
    .self_test_field = kSelfTestField,
    .stac_columns = kStatColumns.data(),
    .stac_column_count = kStatColumns.size(),
};
bool modem_power_on(void *) {
  // Latch the output high before the pin becomes an output, so it never
  // drives low, not even for one instruction.
  gpio_set_level(kModemPower, 1);
  const gpio_config_t pin{.pin_bit_mask = 1ULL << kModemPower,
                          .mode = GPIO_MODE_OUTPUT,
                          .pull_up_en = GPIO_PULLUP_DISABLE,
                          .pull_down_en = GPIO_PULLDOWN_DISABLE,
                          .intr_type = GPIO_INTR_DISABLE};
  return gpio_config(&pin) == ESP_OK &&
         gpio_set_level(kModemPower, 1) == ESP_OK;
}
const opensensor::gnss::ReaderConfig kGnss{
    .uart_port = UART_NUM_2,
    .tx_pin = kGnssTx,
    .rx_pin = kGnssRx,
    .baud = 115200,
    .dialect = &opensensor::gnss::simcom_dialect(),
    .power_on = modem_power_on,
};
// Set by the thing_id_fault hook when the Thing id cannot load (#225).
std::optional<oslogger::thing_id::Error> thing_fault;
const oslogger::Hooks kHooks{
    .collect = collect,
    .storage_total_bytes = [](void *) { return board::storage_total_bytes(); },
    .storage_used_bytes = [](void *) { return board::storage_used_bytes(); },
    .storage_free_bytes =
        [](std::uint64_t &free_bytes, void *) {
          return board::storage_free_bytes(free_bytes);
        },
    .storage_cluster_bytes = [](void *) { return board::cluster_bytes(); },
    .storage_volume_serial = [](void *) { return board::volume_serial(); },
    .storage_remount =
        [](void *) {
          const bool ok = board::remount_card();
          if (!ok && board::sd_buffer_unavailable_once())
            oslog.println("OS TF remount=false reason=dma_buffer_unavailable");
          return ok;
        },
    .storage_present = [](void *) { return board::card_present(); },
    .gnss_fix = [](opensensor::gnss::Fix &fix,
                   void *) { return opensensor::gnss::latest(fix); },
    .thing_id_fault = [](const oslogger::thing_id::Error &error,
                         void *) { thing_fault = error; },
};
} // namespace

namespace {
// NVS that cannot start leaves the board with no settings and no logging
// (#177). The LED blinks red once a second, unlike the steady red of a PSRAM
// fault or a missing card, and the serial line repeats every 30 s for a USB
// reader that attaches late. NVS is never erased, see the board README.
[[noreturn]] void nvs_fault(esp_err_t error) {
  constexpr const char *kLine =
      "OS ERROR operation=nvs-init error=%d logging=false\n";
  oslog.printf(kLine, error);
  if (!board::start_indicator())
    oslog.println("OS ERROR operation=indicator-start");
  for (unsigned tick = 1;; ++tick) {
    board::indicator(tick % 2 ? 8 : 0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(500));
    // The physical console only, so the repeats never push the first line
    // out of the persistent log ring.
    if (tick % 60 == 0)
      opensensor::console::printf(kLine, error);
  }
}
// A Thing id that cannot load leaves logging off for the boot (#225). The
// LED alternates red and blue every 500 ms, unlike the red blink of an NVS
// fault, and the serial line repeats every 30 s for a USB reader that
// attaches late. The stored value is never rewritten, see the board README.
void show_thing_id_fault(const oslogger::thing_id::Error &error,
                         std::int64_t now) {
  static unsigned previous_phase = 2;
  static std::int64_t last_line = now;
  const unsigned phase = static_cast<unsigned>(now / 500000) % 2;
  if (phase != previous_phase) {
    board::indicator(phase ? 0 : 8, 0, phase ? 8 : 0);
    previous_phase = phase;
  }
  // The physical console only, so the repeats never push the first line out
  // of the persistent log ring.
  if (now - last_line >= 30000000LL) {
    last_line = now;
    opensensor::console::printf(oslogger::thing_id::kFaultLine,
                                oslogger::thing_id::stage_name(error.stage),
                                error.code);
  }
}
} // namespace

bool init_board() {
  const auto nvs_result = nvs_flash_init();
  if (nvs_result != ESP_OK)
    nvs_fault(nvs_result);
  opensensor::log::report_coredump();
  board::start_indicator();
  vTaskDelay(pdMS_TO_TICKS(500));
  board::indicator(0, 0, 8);
  oslog.printf("OS BOARD waveshare-sim7670g-v2 firmware=%s "
               "sensor=PMS5003T optional=SEN63C,SPS30 "
               "battery=%s display=absent rtc=absent\n",
               kFirmware, kBatteryInstalled ? "installed" : "absent");
  const bool psram_ok =
      esp_psram_is_initialized() && esp_psram_get_size() == 8 * 1024 * 1024;
  std::uint32_t flash_bytes = 0;
  const esp_err_t flash_result = esp_flash_get_size(nullptr, &flash_bytes);
  oslog.printf(
      "OS MEMORY flash_bytes=%lu flash_error=%d psram_physical_bytes=%lu "
      "psram_heap_bytes=%lu psram_ok=%u\n",
      static_cast<unsigned long>(flash_bytes), flash_result,
      static_cast<unsigned long>(esp_psram_get_size()),
      static_cast<unsigned long>(heap_caps_get_total_size(MALLOC_CAP_SPIRAM)),
      psram_ok);
  if (!psram_ok) {
    oslog.println("OS ERROR operation=psram logging=false");
    board::indicator(8, 0, 0);
    return false;
  }
  // The board starts the gauge bus, the modules bring up their sensors on
  // it in table order (the max17048 reset check, the battery_health
  // thresholds, then the SEN63C and SPS30 probes), then the board starts the
  // PMS UART. The bus also starts without a battery, for the two sensors.
  gauge_bus_ready = board::start_gauge();
  oslog.printf("OS GAUGE bus_ready=%u sda=%d scl=%d addr=0x%02x "
               "sen63c=0x%02x sps30=0x%02x hz=%lu\n",
               gauge_bus_ready, kGaugeSda, kGaugeScl,
               embedded_sensor_codecs::Max17048::kAddress,
               embedded_sensor_codecs::Sen6x::kAddress,
               embedded_sensor_codecs::Sps30::kAddress,
               static_cast<unsigned long>(board::kGaugeI2cHz));
  sources.gauge_bus_ready = gauge_bus_ready;
  ossensor::init_all(kModules);
  const bool sensor_ready = board::start_sensor();
  const bool mounted = board::mount_card();
  storage_mounted = mounted;
  oslog.printf("OS TF mounted=%u size_bytes=%llu dma_buffer=%u sensor_ready=%u "
               "clk=%d cmd=%d d0=%d width=1 format_attempted=false\n",
               mounted, static_cast<unsigned long long>(board::card_bytes()),
               board::sd_buffer_reserved(), sensor_ready, kSdClk, kSdCmd,
               kSdData0);
  oslogger::Config logger_config = kLoggerConfig;
  logger_config.fallback_directory = opensensor::storage::mount_flash_fallback(
      [](const char *text) { oslog.printf("%s", text); });
  if (const auto gnss = opensensor::gnss::start(kGnss); !gnss)
    oslog.printf("OS ERROR operation=gnss-start reason=%u\n",
                 static_cast<unsigned>(std::to_underlying(gnss.error())));
  logging = oslogger::begin(logger_config, kHooks, mounted);
  config::set_sensor_policy(kSensorPolicy);
  if (logging && !oslogger::start_links(false))
    oslog.println("OS ERROR operation=sync-start");
  oslog.printf("OS READY logging=%u mounted=%u sample_ms=10000 "
               "pms_rx=%d pms_tx=%d\n",
               logging, mounted, kSensorRx, kSensorTx);
  return true;
}

void poll_board() {
  // UART is owned by this board adapter. Worker callbacks never access it.
  for (unsigned limit = 0; limit < 256; ++limit) {
    const int byte = board::read_sensor();
    if (byte < 0)
      break;
    if (const auto frame = parser.push(static_cast<std::uint8_t>(byte)))
      take_frame(latest, *frame, esp_timer_get_time());
  }
  latest.checksum_errors = parser.checksum_failures();
  latest.length_errors = parser.length_failures();
  if (logging)
    oslogger::poll();
  // After the logger poll, so a sample that is due now goes first. A sensor
  // read takes well under 0.1 s and may delay a sample that falls due inside
  // it. A probe, stop or start takes up to about 1.5 s, so none begins in the
  // 2 s before a sample.
  const auto next_sample_us =
      last_deadline_us +
      oslogger::cadence::period_us(oslogger::cadence::kDefaultSampleIntervalMs);
  sen63c_sensor.poll(
      board_modules::may_block(esp_timer_get_time(), next_sample_us));
  sps30_sensor.poll(
      board_modules::may_block(esp_timer_get_time(), next_sample_us));
  // Board-local indicator only: startup/card state and latest sensor validity.
  // It does not promise that a file was finalized or copied to another device.
  const auto now = esp_timer_get_time();
  if (thing_fault) {
    show_thing_id_fault(*thing_fault, now);
    const auto ticks = pdMS_TO_TICKS(2);
    vTaskDelay(ticks ? ticks : 1);
    return;
  }
  const unsigned state = indicator_state(logging, storage_mounted, latest, now);
  static unsigned previous_state = 3;
  if (state != previous_state) {
    board::indicator(state == 2 ? 0 : 8, state == 0 ? 0 : 8, 0);
    previous_state = state;
  }
  const auto ticks = pdMS_TO_TICKS(2);
  vTaskDelay(ticks ? ticks : 1);
}

namespace {
void board_task(void *) {
  if (!init_board()) {
    vTaskDelete(nullptr);
    return;
  }
  for (;;)
    poll_board();
}
} // namespace

extern "C" void app_main() {
  if (!opensensor::console::begin())
    return;
  opensensor::log::attach_persistent(); // PSRAM log; the internal ring
                                        // otherwise
  opensensor::power::configure_dfs();
  if (xTaskCreate(board_task, "os-board", 12288, nullptr,
                  oslogger::kBoardTaskPriority, nullptr) != pdPASS)
    oslog.println("OS ERROR operation=board-task-create logging=false");
}
