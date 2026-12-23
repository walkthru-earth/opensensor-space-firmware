#pragma once
#include "FreeRTOS.h"
struct FakeSemaphore {
  bool mutex = false;
  bool pending = false;
};
using SemaphoreHandle_t = FakeSemaphore *;
inline SemaphoreHandle_t xSemaphoreCreateMutex() {
  static FakeSemaphore all[8];
  static int used = 0;
  all[used].mutex = true;
  return &all[used++];
}
inline SemaphoreHandle_t xSemaphoreCreateBinary() {
  static FakeSemaphore wakeup;
  return &wakeup;
}
inline int xSemaphoreGive(SemaphoreHandle_t semaphore) {
  semaphore->pending = true;
  return pdTRUE;
}
// Nobody holds a mutex when the turn changes, so a take never waits. A take of
// the wakeup is where the worker sleeps.
inline int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t timeout) {
  if (semaphore->mutex)
    return pdTRUE;
  if (!semaphore->pending && timeout && fake_rtos::worker.here())
    fake_rtos::worker.sleep();
  const bool given = semaphore->pending;
  semaphore->pending = false;
  return given ? pdTRUE : pdFALSE;
}
