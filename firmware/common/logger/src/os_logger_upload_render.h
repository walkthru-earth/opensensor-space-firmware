#pragma once

// The Thing Collection, its README.md and AGENTS.md for the uploader (#144,
// #145), rendered on the storage worker into one PSRAM buffer. The extent
// comes from the NVS summary `osup/ext`, the union of every File Item in the
// destination's ledger, so the Collection extent never shrinks and a reset
// loses none of it. A new destination starts its own. An Item that was only
// read, because the store had its Parquet before, is in that ledger too.

#include "os_upload_engine.h"
#include "os_upload_planner.h"

#include <cstddef>
#include <expected>
#include <optional>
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
// Storage worker only. Widens the stored extent with one recorded Item. NVS
// is written only when the union changed. Io when the stored record could not
// be read or the union not saved, so the caller leaves the Item unrecorded.
[[nodiscard]] std::expected<void, opensensor::upload::StorageError>
add_extent(const opensensor::upload::ItemExtent &extent, std::uint32_t ledger);
// Storage worker only. The planner's census sink for `ledger`. It folds every
// extent of that ledger's lines and, at the end of the census, makes the
// stored union the union of that ledger, saved to NVS when it changed.
[[nodiscard]] opensensor::upload::CensusSink *census(std::uint32_t ledger);
// Storage worker only. `mobility` is that of the latest uploaded file. Without
// it the Collection names the present setting, as v0.1.0 always did. The bytes
// stay valid until the next render.
[[nodiscard]] std::expected<std::span<const char>,
                            opensensor::upload::RenderError>
render(opensensor::upload::ObjectKind kind,
       const opensensor::upload::CollectionContext &context,
       std::optional<opensensor::upload::ItemMobility> mobility);

} // namespace oslogger::upload_port::render
