#pragma once

// The upload task (#144, decision record 0006). It exists only while upload
// is on with a complete target or for one up.test (#297), see
// os_upload_lifecycle.h. One FreeRTOS task owns the
// Engine, the TLS socket and esp_http_client. It never opens a file. Every
// archive byte, the ledger and the rendered Collection come through the
// StoragePort, which the storage worker answers. Off unless the image is
// built with CONFIG_OS_UPLOAD_ENABLE.

#include "os_upload_engine.h"
#include "os_upload_lifecycle.h"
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
  // signed URL, the task only formats states, classes and counts. The
  // storage worker calls it too, when it starts or deletes the task.
  void (*log)(const char *line, void *context) = nullptr;
  // Wakes the storage worker, so it deletes a task that ended.
  void (*ended)(void *context) = nullptr;
};

// Every view and pointer must live as long as the device runs.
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
  Started,   // configure_task already ran
  BadConfig, // a required pointer or probe is missing
  NoMemory,  // the engine did not fit in PSRAM
  NoTask,    // no internal block for the stack, xTaskCreatePinnedToCore failed
  LowMemory, // free DMA memory is below kStartFreeBytes
  NoRoom,    // the stack would leave no free block of kStartBlockBytes
};

[[nodiscard]] const char *task_error_name(TaskError error);

// Keeps the config. Takes no memory and starts nothing. Call once, before
// the storage worker calls anything below.
[[nodiscard]] std::expected<void, TaskError> configure_task(const TaskConfig &);

// Storage worker only, every pass. Starts the task when the settings or a
// test ask for it and deletes one that ended. The first start allocates the
// engine in PSRAM, with the transport buffers, and it stays. Only the stack
// and the task control block are internal RAM, and they go back when the
// task ends. A start without memory is tried again after 30 s, doubling to
// 1 h, and page 11 says backoff and io until then. Never blocks for more
// than a few ticks.
void service_task();
// Storage worker only. The settings the config side holds now.
void task_settings(const Settings &settings);
// Storage worker only. up.retry, clears a stop or a backoff.
void task_retry();
// Storage worker only. up.test. False while a test is pending or runs.
[[nodiscard]] bool task_test();
// Storage worker only. Wakes the task early, after a new finalized file or a
// committed target. No effect while no task runs.
void task_wake();

// Any task. A copy of the page 11 status.
[[nodiscard]] Status task_status();
// Any task. True while the task runs, so `collection` in the status is live.
[[nodiscard]] bool task_running();
// Any task. The bytes of the stack the running task never used, -1 while no
// task runs. The task measures itself after each step, so no caller holds a
// handle the worker may delete.
[[nodiscard]] long task_stack_free();

} // namespace opensensor::upload
