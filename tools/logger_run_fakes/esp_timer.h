#pragma once
#include "esp_err.h"
#include <cstdint>
// The monotonic clock. Only the test moves it.
inline std::int64_t fake_now_us = 1000000;
inline std::int64_t esp_timer_get_time() { return fake_now_us; }

// The key scan of the e-paper boards names these. The test starts no timer.
struct esp_timer;
using esp_timer_handle_t = esp_timer *;
enum esp_timer_dispatch_t { ESP_TIMER_TASK };
struct esp_timer_create_args_t {
  void (*callback)(void *);
  void *arg;
  esp_timer_dispatch_t dispatch_method;
  const char *name;
  bool skip_unhandled_events;
};
esp_err_t esp_timer_create(const esp_timer_create_args_t *args,
                           esp_timer_handle_t *out);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer,
                                   std::uint64_t period_us);
esp_err_t esp_timer_delete(esp_timer_handle_t timer);
