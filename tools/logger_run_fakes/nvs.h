#pragma once
// NVS in memory. A value has a type, a set waits for nvs_commit and a close
// drops what was not committed.
#include "esp_err.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>
using nvs_handle_t = unsigned;
constexpr esp_err_t ESP_ERR_NVS_NOT_FOUND = 0x1102,
                    ESP_ERR_NVS_TYPE_MISMATCH = 0x1103,
                    ESP_ERR_NVS_INVALID_LENGTH = 0x110c;
constexpr unsigned NVS_READONLY = 0, NVS_READWRITE = 1;
namespace fake_nvs {
struct Value {
  char type;
  std::vector<std::uint8_t> bytes;
};
using Space = std::map<std::string, Value>;
inline std::map<std::string, Space> stored;
struct Handle {
  std::string name;
  Space pending;
};
inline std::map<nvs_handle_t, Handle> open;
inline nvs_handle_t last = 0;
inline esp_err_t set(nvs_handle_t handle, const char *key, char type,
                     const void *data, std::size_t size) {
  const auto *bytes = static_cast<const std::uint8_t *>(data);
  open.at(handle).pending[key] = {type, {bytes, bytes + size}};
  return ESP_OK;
}
inline esp_err_t get(nvs_handle_t handle, const char *key, char type, void *out,
                     std::size_t *size) {
  const auto &state = open.at(handle);
  const Value *value = nullptr;
  if (const auto found = state.pending.find(key); found != state.pending.end())
    value = &found->second;
  else if (const auto kept = stored[state.name].find(key);
           kept != stored[state.name].end())
    value = &kept->second;
  if (!value)
    return ESP_ERR_NVS_NOT_FOUND;
  if (value->type != type)
    return ESP_ERR_NVS_TYPE_MISMATCH;
  const std::size_t room = *size;
  *size = value->bytes.size();
  if (!out)
    return ESP_OK;
  if (room < value->bytes.size())
    return ESP_ERR_NVS_INVALID_LENGTH;
  std::memcpy(out, value->bytes.data(), value->bytes.size());
  return ESP_OK;
}
} // namespace fake_nvs
inline esp_err_t nvs_open(const char *name, unsigned mode, nvs_handle_t *out) {
  if (mode == NVS_READONLY && !fake_nvs::stored.contains(name))
    return ESP_ERR_NVS_NOT_FOUND;
  *out = ++fake_nvs::last;
  fake_nvs::open[*out] = {.name = name, .pending = {}};
  return ESP_OK;
}
inline void nvs_close(nvs_handle_t handle) { fake_nvs::open.erase(handle); }
inline esp_err_t nvs_commit(nvs_handle_t handle) {
  auto &state = fake_nvs::open.at(handle);
  for (auto &[key, value] : state.pending)
    fake_nvs::stored[state.name][key] = value;
  state.pending.clear();
  return ESP_OK;
}
inline esp_err_t nvs_erase_all(nvs_handle_t handle) {
  auto &state = fake_nvs::open.at(handle);
  state.pending.clear();
  fake_nvs::stored[state.name].clear();
  return ESP_OK;
}
inline esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key) {
  return fake_nvs::stored[fake_nvs::open.at(handle).name].erase(key)
             ? ESP_OK
             : ESP_ERR_NVS_NOT_FOUND;
}
inline esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, std::uint8_t v) {
  return fake_nvs::set(h, key, 'b', &v, sizeof(v));
}
inline esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, std::uint8_t *v) {
  std::size_t size = sizeof(*v);
  return fake_nvs::get(h, key, 'b', v, &size);
}
inline esp_err_t nvs_set_u32(nvs_handle_t h, const char *key, std::uint32_t v) {
  return fake_nvs::set(h, key, 'u', &v, sizeof(v));
}
inline esp_err_t nvs_get_u32(nvs_handle_t h, const char *key,
                             std::uint32_t *v) {
  std::size_t size = sizeof(*v);
  return fake_nvs::get(h, key, 'u', v, &size);
}
inline esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *v) {
  return fake_nvs::set(h, key, 's', v, std::strlen(v) + 1);
}
inline esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out,
                             std::size_t *size) {
  return fake_nvs::get(h, key, 's', out, size);
}
inline esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v,
                              std::size_t size) {
  return fake_nvs::set(h, key, 'o', v, size);
}
inline esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out,
                              std::size_t *size) {
  return fake_nvs::get(h, key, 'o', out, size);
}
