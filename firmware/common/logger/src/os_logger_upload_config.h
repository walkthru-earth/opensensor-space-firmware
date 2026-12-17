#pragma once

// The device side of the up. config keys (#144). NVS namespace `osup`, the
// CA slot files in /flash/osup/, the link and owner checks, and the
// TargetSource the upload task reads. opensensor::upload::conf::Config holds
// every rule.
//
// The storage worker runs set, page and service, so it alone touches the CA
// files. The upload task calls only the TargetSource. One mutex guards the
// Config between the two.

#include "control_sync.h"
#include "os_upload_engine.h"

namespace oslogger::upload_port::config_port {

// From upload_port::start, before the upload task starts. Allocates the
// Config in PSRAM. The first worker call reads NVS and the CA files. False
// when the memory or the mutex could not be had, and the uploader then runs
// with no target.
[[nodiscard]] bool begin();

// The committed target for the upload task.
[[nodiscard]] opensensor::upload::TargetSource &target();

// Storage worker only. Reads the stored target the first time and drops a
// draft whose link closed or that waited 300 s.
void service();

// The control_sync hooks, nullptr before begin() succeeded.
[[nodiscard]] const ossync::UploadConfig *hooks();

} // namespace oslogger::upload_port::config_port
