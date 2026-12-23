#pragma once
// One storage worker thread that takes turns with the test. Only one of the
// two runs at a time, so a run has no race and gives the same result each
// time. The worker gives the turn back where it would sleep.
#include "../sdkconfig.h"
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

using TickType_t = std::uint32_t;
using BaseType_t = int;
using UBaseType_t = unsigned;
constexpr int pdTRUE = 1, pdFALSE = 0, pdPASS = 1;
constexpr TickType_t portMAX_DELAY = 0xffffffffU;
#define pdMS_TO_TICKS(value) (static_cast<TickType_t>(value))
struct portMUX_TYPE {};
#define portMUX_INITIALIZER_UNLOCKED                                           \
  {                                                                            \
  }
inline void portENTER_CRITICAL(portMUX_TYPE *) {}
inline void portEXIT_CRITICAL(portMUX_TYPE *) {}

namespace fake_rtos {
struct Stop {};
struct Worker {
  std::mutex mutex;
  std::condition_variable turn;
  std::thread thread;
  bool running = false; // the worker has the turn
  bool stopping = false;
  bool ended = false;
  bool notified = false;

  bool here() const { return std::this_thread::get_id() == thread.get_id(); }
  // Worker side. Gives the turn back and waits for the next one.
  void sleep() {
    std::unique_lock lock(mutex);
    running = false;
    turn.notify_all();
    turn.wait(lock, [this] { return running; });
    if (stopping)
      throw Stop{};
  }
  // Test side. The worker runs until it would sleep.
  void run() {
    std::unique_lock lock(mutex);
    if (ended)
      return;
    running = true;
    turn.notify_all();
    turn.wait(lock, [this] { return !running; });
  }
  void start(void (*body)(void *), void *context) {
    std::unique_lock lock(mutex);
    thread = std::thread([this, body, context] {
      {
        std::unique_lock inner(mutex);
        turn.wait(inner, [this] { return running; });
      }
      try {
        if (!stopping)
          body(context);
      } catch (const Stop &) {
      }
      std::unique_lock inner(mutex);
      ended = true;
      running = false;
      turn.notify_all();
    });
  }
  void stop() {
    stopping = true;
    run();
    if (thread.joinable())
      thread.join();
  }
};
inline Worker worker;
} // namespace fake_rtos
