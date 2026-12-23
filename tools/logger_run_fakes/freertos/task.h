#pragma once
#include "FreeRTOS.h"
struct FakeTask {};
using TaskHandle_t = FakeTask *;
enum eTaskState { eRunning, eReady, eBlocked, eSuspended, eDeleted };
inline FakeTask fake_worker_task;
inline int xTaskCreate(void (*body)(void *), const char *, std::uint32_t,
                       void *context, unsigned, TaskHandle_t *out) {
  fake_rtos::worker.start(body, context);
  if (out)
    *out = &fake_worker_task;
  return pdPASS;
}
// The UI task of a board. The test does not run it.
inline int xTaskCreatePinnedToCore(void (*)(void *), const char *,
                                   std::uint32_t, void *, unsigned,
                                   TaskHandle_t *, int) {
  return pdPASS;
}
inline void vTaskDelete(TaskHandle_t) {}
inline void vTaskDelay(TickType_t) {}
inline TickType_t xTaskGetTickCount() { return 0; }
inline void xTaskNotifyGive(TaskHandle_t) { fake_rtos::worker.notified = true; }
inline std::uint32_t ulTaskNotifyTake(int, TickType_t) {
  while (!fake_rtos::worker.notified)
    fake_rtos::worker.sleep();
  fake_rtos::worker.notified = false;
  return 1;
}
inline TaskHandle_t xTaskGetHandle(const char *) { return nullptr; }
inline unsigned uxTaskGetStackHighWaterMark(TaskHandle_t) { return 4096; }
inline const char *pcTaskGetName(TaskHandle_t) { return "test"; }
inline eTaskState eTaskGetState(TaskHandle_t) { return eBlocked; }
