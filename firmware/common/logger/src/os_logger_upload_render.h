#pragma once

// The Thing Collection, its README.md and AGENTS.md for the uploader (#144,
// #145), rendered on the storage worker into one PSRAM buffer. The extent
// comes from the NVS summary `osup/ext`, the union of every uploaded File
// Item, so the Collection extent never shrinks and a reset loses none of it.

#include "os_upload_engine.h"

#include <cstddef>
#include <expected>
#include <span>

namespace oslogger::upload_port::render {

struct Inputs {
  const char *thing = nullptr;
  const char *template_json = nullptr;
  std::size_t template_bytes = 0;
  const char *template_sha256 = nullptr;
  const char *template_href = nullptr;
};

// From upload_port::start. Loads the stored extent.
void begin(const Inputs &inputs);
// Storage worker only. Widens the stored extent with one uploaded Item. NVS
// is written only when the union changed. Io when the stored record could not
// be read or the union not saved, so the caller leaves the Item unrecorded.
[[nodiscard]] std::expected<void, opensensor::upload::StorageError>
add_extent(const opensensor::upload::ItemExtent &extent);
// Storage worker only. The bytes stay valid until the next render.
[[nodiscard]] std::expected<std::span<const char>,
                            opensensor::upload::RenderError>
render(opensensor::upload::ObjectKind kind,
       const opensensor::upload::CollectionContext &context);

} // namespace oslogger::upload_port::render
