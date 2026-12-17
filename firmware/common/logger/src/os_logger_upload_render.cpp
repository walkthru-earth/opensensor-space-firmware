#include "os_logger_upload_render.h"

#include "debug_log.h"
#include "device_config.h"
#include "os_crc32.h"
#include "os_stac_collection.h"
#include "os_stac_markdown.h"

#include <esp_heap_caps.h>
#include <nvs.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <new>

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
// Unread until a read worked. None is a fresh store, no record yet. An
// unreadable record is read again before anything replaces it, so a failed
// read never shrinks the union to the next Item alone.
enum class Stored : std::uint8_t { Unread, None, Loaded };
Stored state = Stored::Unread;
up::ItemExtent stored{};

namespace stac = opensensor::stac;

// The largest Collection of the dbcc4a41 cases is 45,581 bytes and the
// largest README.md 10,389, so each limit keeps headroom.
constexpr std::size_t kCollectionLimit = 64 * 1024;
constexpr std::size_t kMarkdownLimit = 16 * 1024;
constexpr std::size_t kStagingBytes = 4096;

// One PSRAM block, allocated at the first render, never freed.
struct RenderMemory {
  std::array<char, kCollectionLimit> collection;
  std::array<char, kMarkdownLimit> markdown;
  std::array<char, kStagingBytes> staging;
  std::array<char, stac::kMarkdownLineBytes> line;
  std::array<char, up::kMaxGlobLocation> glob;
  std::array<char, up::kMaxGlobLocation> platform;
};
RenderMemory *memory = nullptr;

struct BufferSink {
  std::span<char> out;
  std::size_t used = 0;
};
bool to_buffer(void *context, std::span<const char> bytes) {
  auto &sink = *static_cast<BufferSink *>(context);
  if (bytes.size() > sink.out.size() - sink.used)
    return false;
  std::memcpy(sink.out.data() + sink.used, bytes.data(), bytes.size());
  sink.used += bytes.size();
  return true;
}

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

// Reads osup/ext once it is known. A missing namespace or key is a fresh
// store. A read error leaves it Unread for the next call. A record that
// reads but fails its CRC cannot be recovered, so it is logged and the next
// Item starts a fresh union.
void load() {
  if (state != Stored::Unread)
    return;
  nvs_handle_t handle;
  const esp_err_t opened = nvs_open(kNamespace, NVS_READONLY, &handle);
  if (opened == ESP_ERR_NVS_NOT_FOUND) {
    state = Stored::None;
    return;
  }
  if (opened != ESP_OK) {
    oslog.printf("UPLOAD ERROR operation=extent-load err=%d size=0\n",
                 static_cast<int>(opened));
    return;
  }
  std::array<std::uint8_t, kExtentBytes> blob{};
  std::size_t size = blob.size();
  const esp_err_t got = nvs_get_blob(handle, kExtentKey, blob.data(), &size);
  nvs_close(handle);
  if (got == ESP_ERR_NVS_NOT_FOUND) {
    state = Stored::None;
    return;
  }
  if (got != ESP_OK) {
    oslog.printf("UPLOAD ERROR operation=extent-load err=%d size=%u\n",
                 static_cast<int>(got), unsigned(size));
    return;
  }
  if (size != kExtentBytes || !decode(blob, stored)) {
    oslog.printf("UPLOAD ERROR operation=extent-load reason=corrupt size=%u\n",
                 unsigned(size));
    state = Stored::None;
    return;
  }
  state = Stored::Loaded;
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

std::expected<void, up::StorageError> add_extent(const up::ItemExtent &extent) {
  load();
  if (state == Stored::Unread)
    return std::unexpected(up::StorageError::Io);
  up::ItemExtent next = extent;
  if (state == Stored::Loaded) {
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
    // The ledger parser checked the extent, so this is not expected. The
    // union keeps what it had and the Item still records.
    if (!merged)
      return {};
    next.start_us = merged->start_us;
    next.end_us = std::max(stored.end_us, extent.end_us);
    next.bbox = merged->bbox;
    if (next.start_us == stored.start_us && next.end_us == stored.end_us &&
        next.bbox == stored.bbox)
      return {};
  }
  if (!save(next)) {
    oslog.printf("UPLOAD ERROR operation=extent-save\n");
    return std::unexpected(up::StorageError::Io);
  }
  stored = next;
  state = Stored::Loaded;
  return {};
}

std::expected<std::span<const char>, up::RenderError>
render(up::ObjectKind kind, const up::CollectionContext &context) {
  load();
  if (state == Stored::Unread)
    return std::unexpected(up::RenderError::Unavailable);
  if (state == Stored::None)
    return std::unexpected(up::RenderError::NoFile);
  if (!context.target)
    return std::unexpected(up::RenderError::Refused);
  if (!memory) {
    void *block = heap_caps_malloc(sizeof(RenderMemory),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!block) {
      oslog.printf("UPLOAD ERROR operation=allocate mem=psram bytes=%u "
                   "purpose=render\n",
                   unsigned(sizeof(RenderMemory)));
      return std::unexpected(up::RenderError::Unavailable);
    }
    memory = new (block) RenderMemory;
  }
  const auto refused = [](const char *stage, const char *reason) {
    oslog.printf("UPLOAD ERROR operation=render stage=%s reason=%s\n", stage,
                 reason);
    return std::unexpected(up::RenderError::Refused);
  };

  const auto glob =
      up::glob_location(*context.target, context.destination, memory->glob);
  if (!glob)
    return refused("glob", "target");
  const auto storage =
      up::storage_fields(*context.target, context.region, memory->platform);
  if (!storage)
    return refused("storage", "target");

  // Providers and mirrors (ble-sync-protocol.md). The owner is producer and
  // licensor, and the host too when no data host is set. A data host is a
  // second provider, listed last.
  const ::config::OwnerSettings owner = ::config::owner_settings();
  static constexpr std::array<std::string_view, 2> kOwnerRoles = {"producer",
                                                                  "licensor"};
  static constexpr std::array<std::string_view, 3> kOwnerHostRoles = {
      "producer", "licensor", "host"};
  static constexpr std::array<std::string_view, 1> kHostRoles = {"host"};
  const bool owner_hosts = context.host_name.empty();
  const std::array<stac::Provider, 2> providers = {
      {{.name = owner.provider.data(),
        .description = {},
        .roles = owner_hosts
                     ? std::span<const std::string_view>(kOwnerHostRoles)
                     : std::span<const std::string_view>(kOwnerRoles),
        .url = owner.url.data(),
        .email = {}},
       {.name = context.host_name,
        .description = {},
        .roles = kHostRoles,
        .url = context.host_url,
        .email = {}}}};

  // The stored union stands in for every uploaded File Item. The builder
  // takes its start, end and box, and writes one child link per year from
  // the start through the end.
  const std::array<stac::FileSummary, 1> files = {
      {{.name = "uploaded",
        .window_us = stored.start_us,
        .start_us = stored.start_us,
        .end_us = stored.end_us,
        .bbox = stored.bbox}}};
  const stac::CollectionInputs collection{
      .thing = inputs.thing ? inputs.thing : "",
      .mobility =
          ::config::location_settings().mobility == ::config::Mobility::Moving
              ? stac::Mobility::Moving
              : stac::Mobility::Fixed,
      .template_json = {inputs.template_json ? inputs.template_json : "",
                        inputs.template_json ? inputs.template_bytes : 0},
      .template_href = inputs.template_href ? inputs.template_href : "",
      .template_sha256 = inputs.template_sha256 ? inputs.template_sha256 : "",
      .files = files,
      .owner = {.title = owner.title.data(),
                .description = owner.description.data(),
                .providers = std::span<const stac::Provider>(
                    providers.data(), owner_hosts ? 1U : 2U),
                .contacts = {},
                .prefix = {memory->glob.data(), glob->size},
                .glob_scheme = glob->scheme,
                .storage = {.type = storage->type,
                            .platform = storage->platform,
                            .bucket = storage->bucket,
                            .region = storage->region,
                            .account = storage->account,
                            .container = storage->container,
                            .title = storage->title},
                .source_url = context.source_url,
                .primary = {},
                .columns = {},
                .scales = {}}};
  BufferSink out{.out = memory->collection};
  const auto written = stac::write_collection(
      collection, memory->staging, {.write = to_buffer, .context = &out},
      kCollectionLimit);
  if (!written)
    return refused("collection", stac::collection_error_name(written.error()));
  const std::span<const char> document(memory->collection.data(), *written);
  if (kind == up::ObjectKind::Collection)
    return document;

  // README.md and AGENTS.md come from the Collection text, as portolan.mjs
  // renders them.
  const auto markdown_kind = kind == up::ObjectKind::Readme
                                 ? stac::MarkdownKind::CollectionReadme
                                 : stac::MarkdownKind::CollectionAgents;
  if (kind != up::ObjectKind::Readme && kind != up::ObjectKind::Agents)
    return std::unexpected(up::RenderError::Refused);
  BufferSink md{.out = memory->markdown};
  const auto rendered = stac::render_markdown(
      markdown_kind, std::string_view(document.data(), document.size()),
      memory->line, memory->staging, {.write = to_buffer, .context = &md},
      kMarkdownLimit);
  if (!rendered)
    return refused("markdown", stac::markdown_error_name(rendered.error()));
  return std::span<const char>(memory->markdown.data(), *rendered);
}

} // namespace oslogger::upload_port::render
