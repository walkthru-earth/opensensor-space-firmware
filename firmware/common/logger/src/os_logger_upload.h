#pragma once

// The storage worker side of the uploader (#144, decision record 0006
// "Storage worker handoff"). The upload task never opens a file. It posts one
// job at a time (plan, read, record, render) into a single slot and waits on
// the reply. The worker runs the job on an idle pass, so samples and control
// requests stay first, and never while a LIST walk or a copy back holds card
// handles. The ledger and the Collection extent live here too.
//
// Off unless CONFIG_OS_UPLOAD_ENABLE. The target comes from the up. keys in
// NVS `osup` through os_logger_upload_config.h.

#include "control_sync.h"
#include "os_upload_engine.h"

#include <cstdint>

namespace oslogger::upload_port {

struct StartConfig {
  // The logger's own Thing id, board name, boot id and firmware identity.
  // Static text that outlives the task.
  const char *thing = nullptr;
  const char *board = nullptr;
  const char *boot = nullptr;
  const char *firmware = nullptr;
  // The board template, its SHA-256 and the footer template.href, for the
  // Collection.
  const char *template_json = nullptr;
  std::size_t template_bytes = 0;
  const char *template_sha256 = nullptr;
  const char *template_href = nullptr;
  // Wakes the storage worker after a job is posted.
  void (*wake_worker)() = nullptr;
  // True while the card is mounted and takes files. Any task.
  bool (*card_ready)() = nullptr;
};

// From start_links(), after the worker runs. Sets the uploader up when the
// image has CONFIG_OS_UPLOAD_ENABLE and starts no task. Logs one UPLOAD line
// either way.
void start(const StartConfig &config);

// Storage worker only, on every pass. Starts the upload task when up.on or
// up.test asks for it and deletes one that ended (#297). Touches no file.
void service_task();

// Storage worker only, on an idle pass that may touch files: no LIST walk
// and no copy back in progress. Runs the pending job, if any. True when one
// ran, so the loop yields a tick.
[[nodiscard]] bool service(bool storage_ready);

// Storage worker only. A dated Parquet file was finalized, with its File
// Item when `sidecar`, or copied back from flash to the card. The planner
// looks at its day again.
void finalized(const char *relative, bool sidecar);
void copied_back(const char *relative);
// Storage worker only. A card mounted again, so a new census starts.
void mounted();

// The up. key hooks for ossync::ControlReplies, nullptr on an image without
// the uploader or when its config memory could not be had.
[[nodiscard]] const ossync::UploadConfig *config_hooks();

// True while the uploader is in state stopped, for notices(). Any task.
[[nodiscard]] bool stopped();

// The stack bytes a running upload task never used, -1 while none runs, for
// DIAG tasks. Any task.
[[nodiscard]] long stack_free();

} // namespace oslogger::upload_port
