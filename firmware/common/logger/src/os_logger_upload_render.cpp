#include "os_logger_upload_render.h"

#include "debug_log.h"
#include "os_crc32.h"
#include "os_stac_collection.h"

#include <nvs.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace oslogger::upload_port::render {
namespace {

namespace up = opensensor::upload;

// NVS osup/ext. Version, start and end in microseconds, the box as four
// doubles, all little endian, then a CRC-32 of the bytes before it.
constexpr const char *kNamespace = "osup";
constexpr const char *kExtentKey = "ext";
constexpr std::uint8_t kExtentVersion = 1;
constexpr std::size_t kExtentBytes = 1 + 8 + 8 + 4 * 8 + 4;

Inputs inputs{};
bool have_extent = false;
up::ItemExtent stored{};

void put64(std::uint8_t *at, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    at[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint64_t get64(const std::uint8_t *at) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i)
    v |= static_cast<std::uint64_t>(at[i]) << (8 * i);
  return v;
}

std::array<std::uint8_t, kExtentBytes> encode(const up::ItemExtent &e) {
  std::array<std::uint8_t, kExtentBytes> out{};
  out[0] = kExtentVersion;
  put64(&out[1], static_cast<std::uint64_t>(e.start_us));
  put64(&out[9], static_cast<std::uint64_t>(e.end_us));
  for (std::size_t i = 0; i < 4; ++i)
    put64(&out[17 + 8 * i], std::bit_cast<std::uint64_t>(e.bbox[i]));
  const std::uint32_t crc = opensensor::crc::crc32(
      std::span<const std::uint8_t>(out.data(), kExtentBytes - 4));
  for (int i = 0; i < 4; ++i)
    out[kExtentBytes - 4 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
  return out;
}

bool decode(std::span<const std::uint8_t, kExtentBytes> in, up::ItemExtent &e) {
  std::uint32_t crc = 0;
  for (int i = 0; i < 4; ++i)
    crc |= static_cast<std::uint32_t>(in[kExtentBytes - 4 + i]) << (8 * i);
  if (in[0] != kExtentVersion ||
      crc != opensensor::crc::crc32(in.first(kExtentBytes - 4)))
    return false;
  e.start_us = static_cast<std::int64_t>(get64(&in[1]));
  e.end_us = static_cast<std::int64_t>(get64(&in[9]));
  for (std::size_t i = 0; i < 4; ++i)
    e.bbox[i] = std::bit_cast<double>(get64(&in[17 + 8 * i]));
  return true;
}

void load() {
  nvs_handle_t handle;
  if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK)
    return;
  std::array<std::uint8_t, kExtentBytes> blob{};
  std::size_t size = blob.size();
  const esp_err_t got = nvs_get_blob(handle, kExtentKey, blob.data(), &size);
  nvs_close(handle);
  if (got == ESP_ERR_NVS_NOT_FOUND)
    return;
  if (got != ESP_OK || size != kExtentBytes || !decode(blob, stored)) {
    // Left as it is, the next uploaded Item writes a fresh record.
    oslog.printf("UPLOAD ERROR operation=extent-load err=%d size=%u\n",
                 static_cast<int>(got), unsigned(size));
    return;
  }
  have_extent = true;
}

bool save(const up::ItemExtent &e) {
  nvs_handle_t handle;
  if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  const auto blob = encode(e);
  const bool ok =
      nvs_set_blob(handle, kExtentKey, blob.data(), blob.size()) == ESP_OK &&
      nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

} // namespace

void begin(const Inputs &in) {
  inputs = in;
  load();
}

void add_extent(const up::ItemExtent &extent) {
  up::ItemExtent next = extent;
  if (have_extent) {
    // canonical.mjs extent rules through the STAC builder, so the stored
    // union is the one the Collection writes.
    const std::array files{
        opensensor::stac::FileSummary{.name = "a",
                                      .start_us = stored.start_us,
                                      .end_us = stored.end_us,
                                      .bbox = stored.bbox},
        opensensor::stac::FileSummary{.name = "b",
                                      .start_us = extent.start_us,
                                      .end_us = extent.end_us,
                                      .bbox = extent.bbox}};
    const auto merged = opensensor::stac::extent_of(files);
    if (!merged)
      return;
    next.start_us = merged->start_us;
    next.end_us = std::max(stored.end_us, extent.end_us);
    next.bbox = merged->bbox;
    if (next.start_us == stored.start_us && next.end_us == stored.end_us &&
        next.bbox == stored.bbox)
      return;
  }
  if (!save(next)) {
    oslog.printf("UPLOAD ERROR operation=extent-save\n");
    return;
  }
  stored = next;
  have_extent = true;
}

std::expected<std::span<const char>, up::RenderError>
render(up::ObjectKind, const up::CollectionContext &) {
  if (!have_extent)
    return std::unexpected(up::RenderError::NoFile);
  return std::unexpected(up::RenderError::NoFile);
}

} // namespace oslogger::upload_port::render
