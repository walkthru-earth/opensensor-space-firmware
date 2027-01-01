#include "os_upload_task.h"

#include "os_upload_device.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <new>
#include <optional>
#include <string_view>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_random.h>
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
  case TaskError::LowMemory:
    return "low-memory";
  case TaskError::NoRoom:
    return "no-room";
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

static_assert(kStartFreeBytes >= kTaskStackBytes + kStartBlockBytes);

// The lifecycle, its lock and the stack mark. The storage worker alone uses
// `context`, `handle` and `configured` once `ready` is set, and the task
// reads `context`, which never changes while one runs.
struct Shared {
  portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
  Lifecycle life{};
};
Shared shared;
std::atomic<long> stack_free{-1};
std::optional<TaskConfig> configured{};
// Set last by configure_task(), which runs on the main task.
std::atomic<bool> ready{false};
Context *context = nullptr;
TaskHandle_t handle = nullptr;

class Locked {
public:
  Locked() { portENTER_CRITICAL(&shared.lock); }
  ~Locked() { portEXIT_CRITICAL(&shared.lock); }
  Locked(const Locked &) = delete;
  Locked &operator=(const Locked &) = delete;
  Lifecycle *operator->() const { return &shared.life; }
};

std::uint64_t mono_ms() {
  return static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
}

Environment environment(Context &c) {
  const Probes &p = c.config.probes;
  Environment env{};
  env.network_up = p.network_up(p.context);
  env.clock = p.clock(env.utc_s, p.context);
  env.mono_ms = mono_ms();
  env.random = esp_random();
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
      "UPLOAD state=%.*s err=%.*s http=%d queued=%ld done=%lu taken=%ld "
      "refused=%ld",
      static_cast<int>(state.size()), state.data(),
      static_cast<int>(err.size()), err.data(), after.http,
      after.queued == kQueuedUnknown ? -1L : static_cast<long>(after.queued),
      static_cast<unsigned long>(after.done),
      after.taken == kQueuedUnknown ? -1L : static_cast<long>(after.taken),
      after.refused == kQueuedUnknown ? -1L : static_cast<long>(after.refused));
  p.log(line.data(), p.context);
}

// The store takes this file only later. `wait_s` has the random part in it.
void log_wait(Context &c, const StepResult &step) {
  const Probes &p = c.config.probes;
  if (!p.log || !step.attempted || step.verdict != Verdict::Early)
    return;
  std::array<char, 64> line{};
  std::snprintf(line.data(), line.size(), "UPLOAD reason=too-early wait_s=%lu",
                static_cast<unsigned long>(step.wait_s));
  p.log(line.data(), p.context);
}

// Ends only between two steps, when the lifecycle says so. The storage
// worker then deletes it, which frees the stack at once. A task that deletes
// itself leaves that to the idle task.
void upload_task(void *) {
  // create() reads the heap with this stack taken and then lets the task go
  // or deletes it here. Nothing else notifies it before that.
  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  Context &c = *context;
  Status last{};
  for (;;) {
    const auto turn = Locked()->turn();
    if (!turn.run)
      break;
    // Before the step too, so DIAG shows a task inside its first one.
    stack_free.store(static_cast<long>(uxTaskGetStackHighWaterMark(nullptr)));
    if (turn.retry)
      c.engine.request_retry();
    if (turn.test)
      (void)c.engine.request_test();
    const StepResult step = c.engine.step(environment(c));
    const Status &now = c.engine.status();
    Locked()->publish(now);
    stack_free.store(static_cast<long>(uxTaskGetStackHighWaterMark(nullptr)));
    log_change(c, last, now);
    log_wait(c, step);
    last = now;
    // Without a reason to stay the next turn ends the task, so no sleep.
    const bool stay = Locked()->wanted();
    if (stay)
      (void)ulTaskNotifyTake(pdTRUE, pause_for(step, now));
  }
  c.config.probes.ended(c.config.probes.context);
  for (;;)
    vTaskSuspend(nullptr);
}

void log_line(const char *line) {
  const Probes &p = configured->probes;
  if (p.log)
    p.log(line, p.context);
}

// Waits the few ticks until the task rests in `rest`, so vTaskDelete frees the
// stack now. Deleting it earlier is safe too, FreeRTOS then frees it in the
// idle task.
void delete_task(eTaskState rest) {
  for (int i = 0; i < 5 && eTaskGetState(handle) != rest; ++i)
    vTaskDelay(1);
  vTaskDelete(handle);
  handle = nullptr;
}

// Free internal DMA memory, for the floor and its log line.
struct Dma {
  std::uint32_t free = 0;
  std::uint32_t largest = 0;
};

Dma dma_now() {
  constexpr auto kDma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
  return {.free = static_cast<std::uint32_t>(heap_caps_get_free_size(kDma)),
          .largest = static_cast<std::uint32_t>(
              heap_caps_get_largest_free_block(kDma))};
}

// `dma` is the reading the result rests on. For NoRoom that is with the stack
// taken.
std::expected<void, TaskError> create(Dma &dma) {
  dma = dma_now();
  if (!start_has_free(dma.free))
    return std::unexpected(TaskError::LowMemory);
  if (!context) {
    void *memory =
        heap_caps_malloc(sizeof(Context), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory)
      return std::unexpected(TaskError::NoMemory);
    context = new (memory) Context(*configured);
  }
  const int core = configured->core < 0 ? tskNO_AFFINITY : configured->core;
  if (xTaskCreatePinnedToCore(upload_task, "os-upload", kTaskStackBytes,
                              nullptr, configured->priority, &handle,
                              core) != pdPASS) {
    handle = nullptr;
    return std::unexpected(TaskError::NoTask);
  }
  // The heap cannot say beforehand which block the stack will take, so look
  // once it is taken and give it back when too little is left.
  dma = dma_now();
  if (!start_leaves_room(dma.largest)) {
    delete_task(eBlocked);
    return std::unexpected(TaskError::NoRoom);
  }
  xTaskNotifyGive(handle);
  return {};
}

void start() {
  Dma dma{};
  const auto created = create(dma);
  std::array<char, 144> line{};
  if (created) {
    std::snprintf(line.data(), line.size(), "UPLOAD task=started stack=%lu",
                  static_cast<unsigned long>(kTaskStackBytes));
    log_line(line.data());
    return;
  }
  const Probes &p = configured->probes;
  std::int64_t utc_s = 0;
  if (!utc_trusted(p.clock(utc_s, p.context)))
    utc_s = 0;
  const std::uint64_t now = mono_ms();
  // Read apart from the snprintf below, a Locked lives to the end of its
  // whole statement.
  Locked()->start_failed(now, utc_s);
  const Status status = Locked()->snapshot(now);
  std::snprintf(line.data(), line.size(),
                "UPLOAD ERROR operation=start reason=%s stack=%lu dma_free=%lu "
                "dma_largest=%lu retry_s=%lu",
                task_error_name(created.error()),
                static_cast<unsigned long>(kTaskStackBytes),
                static_cast<unsigned long>(dma.free),
                static_cast<unsigned long>(dma.largest),
                static_cast<unsigned long>(status.retry_s));
  log_line(line.data());
}

void reap() {
  // The task only suspends itself from here on.
  delete_task(eSuspended);
  const long unused = stack_free.exchange(-1);
  // Only after the delete, the task used these. No buffer of ours holds a
  // secret while no task runs.
  context->engine.park();
  Locked()->reaped();
  std::array<char, 64> line{};
  std::snprintf(line.data(), line.size(), "UPLOAD task=stopped stack_free=%ld",
                unused);
  log_line(line.data());
}

} // namespace

std::expected<void, TaskError> configure_task(const TaskConfig &config) {
  if (!enabled())
    return std::unexpected(TaskError::Disabled);
  if (!config.storage || !config.target || !config.probes.network_up ||
      !config.probes.clock || !config.probes.storage_ready ||
      !config.probes.ended)
    return std::unexpected(TaskError::BadConfig);
  if (configured)
    return std::unexpected(TaskError::Started);
  configured = config;
  ready.store(true, std::memory_order_release);
  return {};
}

void service_task() {
  if (!ready.load(std::memory_order_acquire))
    return;
  switch (Locked()->next(mono_ms())) {
  case Lifecycle::Action::None:
    return;
  case Lifecycle::Action::Start:
    start();
    return;
  case Lifecycle::Action::Reap:
    reap();
    return;
  }
}

void task_settings(const Settings &settings) {
  if (Locked()->update(settings))
    task_wake();
}

Status task_status() { return Locked()->snapshot(mono_ms()); }

bool task_running() { return Locked()->running(); }

long task_stack_free() { return stack_free.load(); }

void task_retry() {
  Locked()->request_retry();
  task_wake();
}

bool task_test() {
  if (!ready.load(std::memory_order_acquire))
    return false;
  const bool accepted = Locked()->request_test();
  if (accepted)
    task_wake();
  return accepted;
}

void task_wake() {
  if (handle)
    xTaskNotifyGive(handle);
}

#else

std::expected<void, TaskError> configure_task(const TaskConfig &) {
  return std::unexpected(TaskError::Disabled);
}
void service_task() {}
void task_settings(const Settings &) {}
Status task_status() { return {}; }
bool task_running() { return false; }
long task_stack_free() { return -1; }
void task_retry() {}
bool task_test() { return false; }
void task_wake() {}

#endif

} // namespace opensensor::upload
