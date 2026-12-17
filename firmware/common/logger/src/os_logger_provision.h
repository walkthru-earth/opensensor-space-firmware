#pragma once

#include <control_sync.h>
#include <cstddef>
#include <device_config.h>
#include <os_wipe.h>

namespace oslogger {
// Zeroes an object that held a credential, the shared helper of os_wipe.h.
using opensensor::wipe_bytes;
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
// `upload` takes the up. keys (#144) as a console caller, which may never
// set a secret. nullptr answers them unknown-key.
ProvisionResult apply_config_hex(const char *hex,
                                 const ossync::UploadConfig *upload = nullptr);
} // namespace oslogger
