# Fakes of the whole logger run

`pixi run logger-run-test` compiles the real `os_logger.cpp` and the real logger
config and hooks of each board against these headers, then reads the Parquet
files it writes (decision record 0008).

They hold only what those files use from ESP-IDF.

- `esp_timer.h` is a clock that only the test moves.
- `freertos/task.h` runs the storage worker on a thread that takes turns with the
  test. The worker goes on only in `fake_rtos::worker.run()`, until its next
  sleep, so each run is the same and nothing waits. A worker that is not run is a
  worker that is stuck.
- `freertos/queue.h` has the real queue length, so a full queue drops a row.
- `nvs.h` keeps typed values in memory.
- Heap, PSRAM and queue numbers are fixed, so the test knows the footer `health`.

The radios, OTA, the flash volume and the upload are doubles in
`tools/logger_run_radio.cpp`, and the card is a folder of the host.

This proves which value goes in which column and footer key. It does not model
timing, two cores, stack, a card error or a real sensor.
