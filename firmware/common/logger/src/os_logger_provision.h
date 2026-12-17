#pragma once

#include <cstddef>
#include <device_config.h>
#include <type_traits>

namespace oslogger {
// Zeroes an object that held a credential. The stores go through a volatile
// pointer, so the compiler cannot drop them as dead stores to a local.
template <typename T> void wipe_bytes(T &object) {
  static_assert(std::is_trivially_copyable_v<T>);
  volatile auto *bytes = reinterpret_cast<volatile unsigned char *>(&object);
  for (std::size_t i = 0; i < sizeof(T); ++i)
    bytes[i] = 0;
}
// Sensitive output: callers must write this directly to the physical UART,
// never DebugLog, network transports or retained captures.
std::size_t format_wifi_profile(const config::Settings &, char *, std::size_t);
struct ProvisionResult {
  bool ok = false;
  bool reboot_required = false;
  char bad_key[48]{}; // allowlisted identifiers only; never untrusted input
};
// Physical serial worker only. Reuses the real common SET_CONFIG handler and
// its validators/actions with replies captured locally instead of transported.
// The decoded request is wiped on every exit. The caller wipes `hex`.
ProvisionResult apply_config_hex(const char *hex);
} // namespace oslogger
