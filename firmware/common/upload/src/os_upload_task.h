#pragma once

// The upload task (#144, decision record 0006). One FreeRTOS task owns the
// Engine, the TLS socket and esp_http_client. It never opens a file. Every
// archive byte, the ledger and the rendered Collection come through the
// StoragePort, which the storage worker answers. Off unless the image is
// built with CONFIG_OS_UPLOAD_ENABLE.

#include "os_upload_engine.h"
#include "os_upload_status.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace opensensor::upload {

// The task stack, in internal RAM. A constant and not a Kconfig value, so
// tools/stack_budget.py reads it at the xTaskCreatePinnedToCore call and
// checks it against the os-upload entry of tools/stack_budget.json. The
// mbedTLS handshake runs on it. 12 KiB since #144, the static worst path
// with upload on is about 10 KB plus the 512 B reserve.
inline constexpr std::uint32_t kTaskStackBytes = 12288;

// The owner producer name and url the Collection state needs, copied by the
// owner probe into the task's own buffers.
inline constexpr std::size_t kOwnerProviderMax = 64;
inline constexpr std::size_t kOwnerUrlMax = 96;

// Probes the task calls before each step, on the upload task. None may block
// or touch a file, so each must be safe from any task.
struct Probes {
  void *context = nullptr;
  // True while Wi-Fi station has an IP.
  bool (*network_up)(void *context) = nullptr;
  // The UTC source of this boot and the UTC seconds now, None before the
  // first anchor.
  ClockSource (*clock)(std::int64_t &utc_s, void *context) = nullptr;
  // True while the card is mounted and takes files.
  bool (*storage_ready)(void *context) = nullptr;
  // Optional. Copies the owner producer name and url, returns their sizes.
  void (*owner)(std::span<char> provider, std::size_t &provider_size,
                std::span<char> url, std::size_t &url_size,
                void *context) = nullptr;
  // Optional. One UPLOAD line without a newline. Never a secret, a SAS or a
  // signed URL, the task only formats states, classes and counts.
  void (*log)(const char *line, void *context) = nullptr;
};

// Every view and pointer must outlive the task, which never ends.
struct TaskConfig {
  EngineConfig engine{};
  StoragePort *storage = nullptr;
  TargetSource *target = nullptr;
  Probes probes{};
  // From CONFIG_OS_UPLOAD_TASK_PRIO and CONFIG_OS_UPLOAD_TASK_CORE.
  unsigned priority = 2;
  int core = 0;
};

enum class [[nodiscard]] TaskError : std::uint8_t {
  Disabled,  // the image was built without CONFIG_OS_UPLOAD_ENABLE
  Started,   // start_task already ran
  BadConfig, // a required pointer or probe is missing
  NoMemory,  // the engine did not fit in PSRAM
  NoTask,    // xTaskCreatePinnedToCore failed
};

[[nodiscard]] const char *task_error_name(TaskError error);

// Allocates the engine once in PSRAM and starts the task. Call once.
[[nodiscard]] std::expected<void, TaskError> start_task(const TaskConfig &);

// A copy of the page 11 status, any task. State Off before the task starts.
[[nodiscard]] Status task_status();
// up.retry. The next step clears a stop or a backoff.
void task_retry();
// up.test. False while a test is pending or the task is not running.
[[nodiscard]] bool task_test();
// Wakes the task early, after a new finalized file or a committed target.
void task_wake();

} // namespace opensensor::upload
