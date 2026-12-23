#pragma once

#include "os_logger_slot_names.h"

#include <cstddef>
#include <cstdint>
#include <nvs.h>
#include <span>

// The record of used file names in NVS (decision record 0007), the blob
// `slots` and the u8 `named` in the namespace `parquet`, next to `thing` and
// `codec`. Never erased. The host test runs it on a fake nvs.h.
namespace oslogger::slot_names {

namespace detail {
[[nodiscard]] inline Load load_of(esp_err_t error) {
  if (error == ESP_OK)
    return Load::Found;
  return error == ESP_ERR_NVS_NOT_FOUND ? Load::Missing : Load::Failed;
}

// Runs get(handle) on a read only handle.
template <class Get> [[nodiscard]] Load read(Get &&get) {
  nvs_handle_t settings;
  if (const auto opened =
          nvs_open(thing_id::kNamespace, NVS_READONLY, &settings);
      opened != ESP_OK)
    return load_of(opened);
  const auto found = load_of(get(settings));
  nvs_close(settings);
  return found;
}

// Runs set(handle) and commits. False when either failed.
template <class Set> [[nodiscard]] bool write(Set &&set) {
  nvs_handle_t settings;
  if (nvs_open(thing_id::kNamespace, NVS_READWRITE, &settings) != ESP_OK)
    return false;
  const bool ok = set(settings) == ESP_OK && nvs_commit(settings) == ESP_OK;
  nvs_close(settings);
  return ok;
}
} // namespace detail

inline constexpr Store kNvsStore{
    .load =
        [](void *, std::span<std::uint8_t, kBlobBytes> blob,
           std::size_t &length) {
          return detail::read([&](nvs_handle_t settings) {
            length = blob.size();
            return nvs_get_blob(settings, kKey, blob.data(), &length);
          });
        },
    .save =
        [](void *, std::span<const std::uint8_t, kBlobBytes> blob) {
          return detail::write([&](nvs_handle_t settings) {
            return nvs_set_blob(settings, kKey, blob.data(), blob.size());
          });
        },
    .marked =
        [](void *) {
          return detail::read([](nvs_handle_t settings) {
            std::uint8_t value = 0;
            return nvs_get_u8(settings, kMarkKey, &value);
          });
        },
    .mark =
        [](void *) {
          return detail::write([](nvs_handle_t settings) {
            return nvs_set_u8(settings, kMarkKey, 1);
          });
        }};

} // namespace oslogger::slot_names
