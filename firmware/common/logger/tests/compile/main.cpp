#include <column_ids.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <os_logger.h>
#include <os_logger_columns.h>

// The columns the logger writes itself (os_logger_columns.h), or begin()
// refuses the table.
#define FIELD(column, physical, ucum)                                          \
  {.name = #column,                                                            \
   .type = telemetry::PhysicalType::physical,                                  \
   .procedure = "runtime",                                                     \
   .unit = ucum,                                                               \
   .validity = "always",                                                       \
   .property_uri = "urn:test:" #column,                                        \
   .live_key = nullptr,                                                        \
   .decimals = 0,                                                              \
   .field_id = opensensor::columns::field_id(#column)}
static constexpr oslogger::Field fields[] = {
    FIELD(event_time_utc_us, Int64, "us_since_unix_epoch"),
    FIELD(boot_id, Int64, "1"),
    FIELD(sequence, Int32, "count"),
    FIELD(time_source, Int32, "uint8_code"),
    FIELD(h3_cell_id, Int64, "h3_cell"),
    FIELD(location_source, Int32, "uint8_code"),
    FIELD(geometry, ByteArray, "wkb_point_crs84")};
#undef FIELD
static_assert(oslogger::runtime_columns(fields).has_value());
extern "C" void app_main() {
  oslogger::Config config;
  config.fields = fields;
  config.column_count = sizeof(fields) / sizeof(fields[0]);
  config.schema_version = 1;
  config.schema_name = "compile-fixture-v1";
  config.firmware = "oslogger-compile-fixture";
  config.dictionary_version = "compile-fixture-v1";
  config.dictionary_uri = "urn:test:dictionary";
  config.dictionary_sha256 = "test";
  config.configuration_id = "test";
  config.configuration = "{}";
  config.time_semantics = "fixture";
  config.board = "generic-esp32-s3-compile-only";
  oslogger::Hooks hooks;
  oslogger::begin(config, hooks, false);
  // Headless startup compiles the real fixed-mode security callback path.
  // This fixture does not execute pairing or establish a bond.
  oslogger::start_links(false);
  for (;;) {
    oslogger::poll();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
