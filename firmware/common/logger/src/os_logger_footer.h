#pragma once

#include "os_logger.h"
#include "os_logger_cadence.h"
#include "os_logger_sensors.h"

#include "json_writer.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

// The two Parquet key-value entries of every telemetry file.
//
// `opensensor` is compact UTF-8 JSON per stac-opensensor json-schema/
// footer.json v0.1.0 at commit 83787768cc8451109d48a03d4ef5493ffcd403dd,
// pinned in tools/stac_opensensor/v0.1.0/footer.json. Members follow the
// schema's property order, which matches its example
// footers/m5stack-cores3.json. It holds no location.
//
// `geo` is GeoParquet 2.0.0 file metadata for the native GEOMETRY column
// `geometry`, validated against the GeoParquet schema.json pinned in
// tools/geoparquet/v2.0.0. No crs member means OGC:CRS84, the same as the
// GEOMETRY logical type without crs. bbox is the file's point bounds and is
// left out when no row has a location.
//
// Numbers are JSON numbers. Pure and bounded, so a host test builds the exact
// bytes a board writes and validates them.
namespace oslogger::footer {
inline constexpr const char *kKey = "opensensor";
inline constexpr std::string_view kVersion = "0.1.0";
inline constexpr const char *kGeoKey = "geo";
inline constexpr std::string_view kGeoVersion = "2.0.0";
inline constexpr std::string_view kGeometryColumn = "geometry";
// A buffer for any `geo` value, four 12 byte bbox numbers and the NUL included.
inline constexpr std::size_t kMaxGeoJsonBytes = 192;
// Longest value telemetry::Writer::finish accepts, NUL not counted. A buffer
// of kMaxJsonBytes + 1 holds any footer the writer can store.
inline constexpr std::size_t kMaxJsonBytes = telemetry::kMaxMetadataValue;

struct Ids {
  const char *device = nullptr;
  const char *thing = nullptr;
  const char *boot = nullptr;
  // thing.mobility, "fixed" or "moving", from the oscfg key thing.mobility
  // snapshotted with the file's location.
  const char *mobility = nullptr;
  // thing.deployment_id from the file's snapshot of the oscfg owner record.
  // Null or empty writes Config::deployment_id, "unknown" by default.
  const char *deployment = nullptr;
};
// The clock anchor of the last row of the file. The time since boot of a row
// is event_time_utc_us - anchor_utc_us + anchor_mono_us.
struct Clock {
  std::int64_t anchor_utc_us = 0;
  std::int64_t anchor_mono_us = 0;
};
// Values at file close. Counters run since boot.
struct Health {
  std::uint64_t heap_min_free_bytes = 0;
  std::uint64_t psram_free_bytes = 0;
  std::uint64_t rows_dropped = 0;
  std::uint64_t sample_deadlines_missed = 0;
  std::uint64_t storage_errors = 0;
  std::uint64_t queue_high_water = 0;
  // Only a board whose main sensor is a Plantower reports these.
  std::optional<SensorErrors> sensor;
};
// What the file says about the board while it ran (decision record 0008).
struct Observed {
  Clock clock{};
  // SensorList::entries(), the main sensor first when it answered.
  std::span<const SensorEntry> sensors{};
  // The serial of the main sensor from the file's snapshot of
  // config::SensorSerial, only ever text the owner typed. Null or empty leaves
  // it out, and so does a file with no main sensor.
  const char *typed_serial = nullptr;
  Health health{};
};
struct File {
  // The number of the file within its boot, from 0. A number that is missing
  // is a file that never finished, a codec-test copy or a gap to look into.
  std::uint32_t counter = 0;
  std::size_t row_groups = 0;
  const char *compression = nullptr;
  bool benchmark = false;
};
enum class Error : std::uint8_t {
  // A required string is null or empty.
  Missing,
  // A number or an enumerated string is outside the footer schema range.
  Range,
  // The JSON and its NUL do not fit the buffer.
  Overflow,
  // dictionary.sha256 or template.sha256 is not 64 lowercase hex digits.
  Digest,
};
[[nodiscard]] constexpr const char *error_name(Error error) {
  switch (error) {
  case Error::Missing:
    return "footer-missing-field";
  case Error::Range:
    return "footer-out-of-range";
  case Error::Overflow:
    return "footer-overflow";
  case Error::Digest:
    return "footer-bad-sha256";
  }
  return "footer";
}

namespace detail {
// The shared bounded writer in buffer mode. It fails closed on overflow.
using Json = opensensor::json::Writer;
[[nodiscard]] inline std::expected<std::size_t, Error> finish(Json &json) {
  const auto length = json.finish();
  if (!length)
    return std::unexpected(Error::Overflow);
  return *length;
}

[[nodiscard]] constexpr bool present(const char *value) {
  return value != nullptr && value[0] != '\0';
}
// footer.json thing.mobility enum.
[[nodiscard]] constexpr bool mobility(const char *value) {
  if (value == nullptr)
    return false;
  const std::string_view text{value};
  return text == "fixed" || text == "moving";
}
// PROFILE thing.board, the board slug used in template paths
// (`templates/<board>/<dict>.json`), lowercase letters, digits and dashes.
[[nodiscard]] constexpr bool slug(const char *value) {
  std::size_t length = 0;
  for (; value[length] != '\0'; ++length) {
    const char c = value[length];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
      return false;
  }
  return length != 0;
}
// PROFILE firmware.boot_id, 32 lowercase hex digits, the token in the file
// name.
[[nodiscard]] constexpr bool boot_hex(const char *value) {
  std::size_t length = 0;
  for (; value[length] != '\0'; ++length) {
    const char c = value[length];
    if (length == 32 || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  }
  return length == 32;
}
// Degrees times 1e7 as an exact JSON decimal, 312345678 as 31.2345678 and
// -50000000 as -5. The text parses to the same double as e7 / 1e7, which is
// the WKB coordinate. Returns the length, at most 12.
[[nodiscard]] constexpr std::size_t e7_decimal(std::span<char, 12> out,
                                               std::int32_t e7) {
  std::size_t used = 0;
  // Widened first, so INT32_MIN negates safely.
  std::int64_t value = e7;
  if (value < 0) {
    out[used++] = '-';
    value = -value;
  }
  auto whole = static_cast<std::uint64_t>(value / 10000000);
  auto fraction = static_cast<std::uint64_t>(value % 10000000);
  char digits[3] = {};
  std::size_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + whole % 10);
    whole /= 10;
  } while (whole != 0 && count < sizeof(digits));
  while (count != 0)
    out[used++] = digits[--count];
  if (fraction != 0) {
    std::uint64_t scale = 1000000;
    while (fraction % 10 == 0) {
      fraction /= 10;
      scale /= 10;
    }
    out[used++] = '.';
    for (; scale != 0; scale /= 10)
      out[used++] = static_cast<char>('0' + (fraction / scale) % 10);
  }
  return used;
}
// The footer.json sha256 pattern, ^[0-9a-f]{64}$.
[[nodiscard]] constexpr bool sha256_hex(const char *value) {
  std::size_t length = 0;
  for (; value[length] != '\0'; ++length) {
    const char c = value[length];
    if (length == 64 || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  }
  return length == 64;
}
} // namespace detail

// The board constants the footer needs, checked once by oslogger::begin() so a
// bad constant stops logging at boot rather than quarantining every file.
// Every string the schema requires, and every optional one this firmware
// writes, must be non empty except dictionary.version, acquisition.config_id,
// config and calibration_id, which the schema allows empty but must not be
// null. dictionary.uri and template.href must be non empty because format uri
// rejects "", and both digests must be 64 lowercase hex digits. board is the
// board slug, never free text (stac-opensensor PROFILE).
[[nodiscard]] constexpr std::expected<void, Error>
check_config(const Config &config) {
  using detail::present;
  if (!present(config.board) || !present(config.deployment_id) ||
      !present(config.firmware) || !present(config.schema_name) ||
      !present(config.dictionary_sha256) || !config.dictionary_version ||
      !present(config.dictionary_uri) || !present(config.template_href) ||
      !present(config.descriptor_sha256) || !present(config.time_semantics) ||
      !config.configuration_id || !config.configuration ||
      !config.calibration_id)
    return std::unexpected(Error::Missing);
  if (!detail::sha256_hex(config.dictionary_sha256) ||
      !detail::sha256_hex(config.descriptor_sha256))
    return std::unexpected(Error::Digest);
  if (!detail::slug(config.board) || config.sample_interval_ms == 0)
    return std::unexpected(Error::Range);
  return {};
}

// The footer thing.deployment_id for an owner value: the owner's id when
// set, else Config::deployment_id. `parquet status` prints the same (#178).
[[nodiscard]] constexpr const char *deployment_id(const Config &config,
                                                  const char *owner) {
  return detail::present(owner) ? owner : config.deployment_id;
}

// The owner value the next footer starts from. An open file keeps its
// snapshot, else the first buffered row opens the next file, else a new row
// takes the live setting. Pass nullptr for a source that does not exist. An
// empty snapshot is still that file's value, so it is not skipped (#178).
[[nodiscard]] constexpr const char *next_deployment(const char *open_file,
                                                    const char *first_buffered,
                                                    const char *live) {
  if (open_file)
    return open_file;
  return first_buffered ? first_buffered : live;
}

// Writes the footer JSON and a NUL into `out` and returns its length without
// the NUL. Fails closed, never truncates. check_config() rules apply, and the
// ids and file.compression must be non empty.
[[nodiscard]] inline std::expected<std::size_t, Error>
build(std::span<char> out, const Config &config, const Ids &ids,
      const Observed &observed, const File &file) {
  using detail::present;
  if (const auto checked = check_config(config); !checked)
    return std::unexpected(checked.error());
  if (!present(ids.thing) || !present(ids.device) || !present(ids.boot) ||
      !present(ids.mobility) || !present(file.compression))
    return std::unexpected(Error::Missing);
  if (!detail::mobility(ids.mobility) || !detail::boot_hex(ids.boot))
    return std::unexpected(Error::Range);
  if (file.row_groups == 0)
    return std::unexpected(Error::Range);
  if (observed.clock.anchor_utc_us <= 0 || observed.clock.anchor_mono_us < 0)
    return std::unexpected(Error::Range);
  detail::Json json(out);
  json.begin();
  json.text("version", kVersion);
  json.open("thing");
  json.text("id", ids.thing);
  json.text("device_id", ids.device);
  json.text("board", config.board);
  json.text("deployment_id", deployment_id(config, ids.deployment));
  json.text("mobility", ids.mobility);
  json.close();
  json.open("firmware");
  json.text("version", config.firmware);
  json.text("schema", config.schema_name);
  json.text("boot_id", ids.boot);
  json.close();
  json.open("dictionary");
  json.text("sha256", config.dictionary_sha256);
  json.text("version", config.dictionary_version);
  json.text("uri", config.dictionary_uri);
  json.close();
  json.open("template");
  json.text("href", config.template_href);
  json.text("sha256", config.descriptor_sha256);
  json.close();
  json.open("acquisition");
  json.number("sample_interval_ms", config.sample_interval_ms);
  json.text("time_semantics", config.time_semantics);
  json.text("config_id", config.configuration_id);
  json.text("config", config.configuration);
  json.text("calibration_id", config.calibration_id);
  json.close();
  json.open("clock");
  json.integer("anchor_utc_us", observed.clock.anchor_utc_us);
  json.integer("anchor_mono_us", observed.clock.anchor_mono_us);
  json.close();
  json.open_array("sensors");
  for (const auto &sensor : observed.sensors) {
    json.begin_object();
    json.text("model", sensor.model.data());
    json.text("prefix", sensor.prefix.data());
    if (present(sensor.firmware.data()))
      json.text("firmware", sensor.firmware.data());
    if (sensor.prefix[0] == '\0' && present(observed.typed_serial))
      json.text("serial", observed.typed_serial);
    json.end_object();
  }
  json.close_array();
  const auto &health = observed.health;
  json.open("health");
  json.number("heap_min_free_bytes", health.heap_min_free_bytes);
  json.number("psram_free_bytes", health.psram_free_bytes);
  json.number("rows_dropped", health.rows_dropped);
  json.number("sample_deadlines_missed", health.sample_deadlines_missed);
  json.number("storage_errors", health.storage_errors);
  json.number("queue_high_water", health.queue_high_water);
  if (health.sensor) {
    json.number("sensor_checksum_errors", health.sensor->checksum);
    json.number("sensor_length_errors", health.sensor->length);
    json.number("sensor_error", health.sensor->last_error);
  }
  json.close();
  json.open("file");
  json.number("rotation_interval_s", cadence::kRotationSeconds);
  json.number("counter", file.counter);
  json.number("row_groups", file.row_groups);
  json.number("row_group_rows_max", cadence::kMaxBatchRows);
  json.text("compression", file.compression);
  json.text("purpose",
            file.benchmark ? "codec-comparison-duplicate-rows" : "telemetry");
  json.close();
  json.close();
  return detail::finish(json);
}

// Writes the `geo` JSON and a NUL into `out` and returns its length without
// the NUL. `bounds` is telemetry::Writer::point_bounds() of the geometry
// column, nullopt when no row has a location, and then bbox is left out.
// Fails closed with Range when a bound is outside longitude -180..180 or
// latitude -90..90 or a minimum exceeds its maximum, and with Overflow,
// never truncating.
[[nodiscard]] inline std::expected<std::size_t, Error>
build_geo(std::span<char> out,
          const std::optional<telemetry::PointBounds> &bounds) {
  // "[" + four numbers of at most 12 bytes + three commas + "]".
  std::array<char, 2 + 4 * 12 + 3> bbox{};
  std::size_t bbox_used = 0;
  if (bounds) {
    const auto &box = *bounds;
    if (box.xmin_e7 < -telemetry::kMaxLongitudeE7 ||
        box.xmax_e7 > telemetry::kMaxLongitudeE7 ||
        box.ymin_e7 < -telemetry::kMaxLatitudeE7 ||
        box.ymax_e7 > telemetry::kMaxLatitudeE7 || box.xmin_e7 > box.xmax_e7 ||
        box.ymin_e7 > box.ymax_e7)
      return std::unexpected(Error::Range);
    bbox[bbox_used++] = '[';
    const std::array<std::int32_t, 4> values{box.xmin_e7, box.ymin_e7,
                                             box.xmax_e7, box.ymax_e7};
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i != 0)
        bbox[bbox_used++] = ',';
      bbox_used += detail::e7_decimal(
          std::span<char, 12>(bbox.data() + bbox_used, 12), values[i]);
    }
    bbox[bbox_used++] = ']';
  }
  detail::Json json(out);
  json.begin();
  json.text("version", kGeoVersion);
  json.text("primary_column", kGeometryColumn);
  json.open("columns");
  json.open(kGeometryColumn);
  json.text("encoding", "WKB");
  json.raw("geometry_types", R"(["Point"])");
  if (bounds)
    json.raw("bbox", {bbox.data(), bbox_used});
  json.close();
  json.close();
  json.close();
  return detail::finish(json);
}

// The key-value list a file ends with, in footer order. `opensensor` comes
// first, then `geo` when the table has a GEOMETRY column. The logger and the
// host contract fixtures both finish files through this, so a host test sees
// the order a board writes.
struct Metadata {
  std::array<telemetry::KeyValue, 2> entries{};
  std::size_t count = 0;
};

[[nodiscard]] constexpr Metadata metadata(const char *opensensor_json,
                                          const char *geo_json, bool geometry) {
  return {.entries = {{{.key = kKey, .value = opensensor_json},
                       {.key = kGeoKey, .value = geo_json}}},
          .count = geometry ? std::size_t{2} : std::size_t{1}};
}
} // namespace oslogger::footer
