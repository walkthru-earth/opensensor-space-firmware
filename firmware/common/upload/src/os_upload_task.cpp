#include "os_upload_task.h"

#include "os_upload_device.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <new>
#include <string_view>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace opensensor::upload {

const char *task_error_name(TaskError error) {
  switch (error) {
  case TaskError::Disabled:
    return "disabled";
  case TaskError::Started:
    return "started";
  case TaskError::BadConfig:
    return "bad-config";
  case TaskError::NoMemory:
    return "no-memory";
  case TaskError::NoTask:
    return "no-task";
  }
  return "unknown";
}

#if defined(ESP_PLATFORM)

namespace {

// Everything the task owns, one PSRAM block. The Engine keeps a reference to
// `config.engine`, so the block never moves.
struct Context {
  explicit Context(const TaskConfig &c)
      : config(c), engine(config.engine, *config.target, hash, transport,
                          *config.storage) {}
  TaskConfig config;
  PsaSha256 hash;
  HttpsTransport transport;
  Engine engine;
  std::array<char, kOwnerProviderMax> provider{};
  std::array<char, kOwnerUrlMax> url{};
};

// The status copy and the requests other tasks leave for the task.
struct Shared {
  portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
  Status status{};
  bool retry = false;
  bool test = false;
  bool started = false;
};
Shared shared;
Context *context = nullptr;
TaskHandle_t handle = nullptr;

Environment environment(Context &c) {
  const Probes &p = c.config.probes;
  Environment env{};
  env.network_up = p.network_up(p.context);
  env.clock = p.clock(env.utc_s, p.context);
  env.mono_ms = static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
  env.storage_ready = p.storage_ready(p.context);
  if (p.owner) {
    std::size_t provider = 0, url = 0;
    p.owner(c.provider, provider, c.url, url, p.context);
    env.owner_provider = std::string_view(
        c.provider.data(), std::min(provider, kOwnerProviderMax));
    env.owner_url = std::string_view(c.url.data(), std::min(url, kOwnerUrlMax));
  }
  return env;
}

// How long the task sleeps after a step. A wake cuts it short.
TickType_t pause_for(const StepResult &step, const Status &status) {
  constexpr std::uint32_t kSecond = 1000;
  switch (step.state) {
  case State::Uploading:
    // The next object at once, one tick so lower tasks run.
    return 1;
  case State::Backoff:
    return pdMS_TO_TICKS(std::clamp<std::uint32_t>(status.retry_s, 1, 60) *
                         kSecond);
  case State::WaitNetwork:
  case State::WaitClock:
  case State::WaitStorage:
    return pdMS_TO_TICKS(5 * kSecond);
  case State::Idle:
  case State::Off:
  case State::NoTarget:
  case State::Stopped:
    break;
  }
  return pdMS_TO_TICKS(60 * kSecond);
}

void log_change(Context &c, const Status &before, const Status &after) {
  const Probes &p = c.config.probes;
  if (!p.log || (before.state == after.state && before.err == after.err))
    return;
  const auto state = state_name(after.state);
  const auto err = err_name(after.err);
  std::array<char, 128> line{};
  std::snprintf(
      line.data(), line.size(),
      "UPLOAD state=%.*s err=%.*s http=%d queued=%ld done=%lu",
      static_cast<int>(state.size()), state.data(),
      static_cast<int>(err.size()), err.data(), after.http,
      after.queued == kQueuedUnknown ? -1L : static_cast<long>(after.queued),
      static_cast<unsigned long>(after.done));
  p.log(line.data(), p.context);
}

void upload_task(void *) {
  Context &c = *context;
  Status last{};
  for (;;) {
    bool retry, test;
    portENTER_CRITICAL(&shared.lock);
    retry = shared.retry;
    test = shared.test;
    shared.retry = shared.test = false;
    portEXIT_CRITICAL(&shared.lock);
    if (retry)
      c.engine.request_retry();
    if (test)
      (void)c.engine.request_test();
    const StepResult step = c.engine.step(environment(c));
    const Status &now = c.engine.status();
    portENTER_CRITICAL(&shared.lock);
    shared.status = now;
    portEXIT_CRITICAL(&shared.lock);
    log_change(c, last, now);
    last = now;
    (void)ulTaskNotifyTake(pdTRUE, pause_for(step, now));
  }
}

} // namespace

std::expected<void, TaskError> start_task(const TaskConfig &config) {
  if (!enabled())
    return std::unexpected(TaskError::Disabled);
  if (!config.storage || !config.target || !config.probes.network_up ||
      !config.probes.clock || !config.probes.storage_ready)
    return std::unexpected(TaskError::BadConfig);
  portENTER_CRITICAL(&shared.lock);
  const bool started = shared.started;
  shared.started = true;
  portEXIT_CRITICAL(&shared.lock);
  if (started)
    return std::unexpected(TaskError::Started);
  void *memory =
      heap_caps_malloc(sizeof(Context), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  // A failed start leaves the task unstarted, so a later call may try again
  // (#281 nit 6).
  const auto unstarted = [] {
    portENTER_CRITICAL(&shared.lock);
    shared.started = false;
    portEXIT_CRITICAL(&shared.lock);
  };
  if (!memory) {
    unstarted();
    return std::unexpected(TaskError::NoMemory);
  }
  context = new (memory) Context(config);
  const int core = config.core < 0 ? tskNO_AFFINITY : config.core;
  if (xTaskCreatePinnedToCore(upload_task, "os-upload", kTaskStackBytes,
                              nullptr, config.priority, &handle,
                              core) != pdPASS) {
    // The engine never ran, so it holds no secret yet.
    context->~Context();
    heap_caps_free(memory);
    context = nullptr;
    unstarted();
    return std::unexpected(TaskError::NoTask);
  }
  return {};
}

Status task_status() {
  portENTER_CRITICAL(&shared.lock);
  const Status copy = shared.status;
  portEXIT_CRITICAL(&shared.lock);
  return copy;
}

void task_retry() {
  portENTER_CRITICAL(&shared.lock);
  shared.retry = shared.started;
  portEXIT_CRITICAL(&shared.lock);
  task_wake();
}

bool task_test() {
  portENTER_CRITICAL(&shared.lock);
  const bool accepted =
      handle && !shared.test && shared.status.test.state != TestState::Running;
  if (accepted)
    shared.test = true;
  portEXIT_CRITICAL(&shared.lock);
  if (accepted)
    task_wake();
  return accepted;
}

void task_wake() {
  if (handle)
    xTaskNotifyGive(handle);
}

#else

std::expected<void, TaskError> start_task(const TaskConfig &) {
  return std::unexpected(TaskError::Disabled);
}
Status task_status() { return {}; }
void task_retry() {}
bool task_test() { return false; }
void task_wake() {}

#endif

} // namespace opensensor::upload
