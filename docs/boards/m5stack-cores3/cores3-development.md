# CoreS3 C/C++ development

The current application is pure **ESP-IDF 6.1.1**, with native M5Unified
**0.3.1** and M5GFX **0.3.1** components. Native board and fixture builds plus
host gates pass. A [short native SD/USB/network-time run](bench-verified.md#board-1-first-native-esp-idf-flash-and-readback)
also passed; phone transfers and endurance remain pending. Use the
[current workflow](../../../firmware/esp-idf-cores3/README.md#current-build-and-flash-workflow)
and [shared development guide](../../shared/development.md).

## Current exact pins and documentation

| Layer | Pin observed 2026-12-17 | Integration |
| --- | --- | --- |
| ESP-IDF | [6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/index.html) | Native ESP32-S3 C/C++, Kconfig, FreeRTOS, drivers, NimBLE, Wi-Fi/netif/SNTP |
| M5Unified | [0.3.1](https://github.com/m5stack/M5Unified/releases/tag/0.3.1) | Native component owns board services and power; [manifest](../../../firmware/esp-idf-cores3/components/os_cores3/idf_component.yml) |
| M5GFX | [0.3.1](https://github.com/m5stack/M5GFX/releases/tag/0.3.1) | Native display and SPI2 bus owner; SD borrows that controller |
| mDNS | [1.16.0](https://components.espressif.com/components/espressif/mdns/versions/1.16.0) | Managed component used by shared LAN transport |
| LZ4 | [1.11.0](https://github.com/lz4/lz4/releases/tag/v1.11.0) | Vendored bytes and license remain hash-checked |

Before adding/changing dependencies, check the latest stable upstream release
and current official documentation; pin exact source/version identities and
record compatibility exceptions with evidence. Do not add Arduino APIs or
components. Common driver, writer, logger and radio components remain reusable
across boards; pins, controller initialization and actual hardware capability
belong to each board adapter.

## Native build and operational notes

- Host tools come from pinned Pixi. `pixi run idf-setup` installs the exact SDK
  source and its SDK-selected Python/compiler tools. `pixi run cores3-build`
  compiles and verifies dictionary/vendor hashes, custom partitions, 16 MB QIO
  flash, Quad PSRAM and USB Serial/JTAG console.
- SDK source defaults to `$OS_TOOLCHAIN_ROOT`, otherwise
  `${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/toolchains`.
  Compiler tools default to official shared `~/.espressif`, and
  `$OS_IDF_TOOLS_PATH` overrides that directory. The ESP-IDF Python venv
  lives in the checkout under `.pixi/idf-python-env`. The wrapper keeps the SDK
  Python/compiler environment separate from Pixi host validators.
- C++ `app_main` has C linkage. Use native FreeRTOS tasks, `esp_timer`, UART,
  NVS and VFS APIs. Every repo component builds as C++23, see the
  [C++ dialect pin](../../shared/development.md#c-dialect). Exceptions and RTTI
  remain off.
  [C++ constraints](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-guides/cplusplus.html).
- Initialize M5 board services once. Disable unused services through `M5.config()`
  before `M5.begin(cfg)`. M5Unified owns internal I²C; never create another
  driver on the same controller. Shared register drivers borrow board callbacks.
  [M5 source](https://github.com/m5stack/M5Unified/blob/0.3.1/src/M5Unified.hpp).
- M5GFX owns SPI2. Native SDSPI attaches the card without independently
  initializing/freeing that controller. Finish display DMA/transactions and
  guard complete display/card operations with the application mutex.
  [Current SD ownership](cores3-storage.md).
- OSLogger owns the 10-second monotonic deadline, bounded queues and single
  archive worker. Board acquisition and RTC callbacks run on the main task;
  radio callbacks copy requests and never access sensors, display or SD.
- Native NimBLE GAP/GATT notifications, advertising updates and bond clearing
  run on the host task. Keep public addressing, secure characteristic flags,
  UUIDs, long reads, MTU bounds and ordered response semantics. Successful SNTP
  callbacks alone publish network time. Existing Arduino-era bonds need native
  reconnect/re-pairing qualification without erasing Thing/config NVS.
- Native DebugLog uses `LogOutput` and a function/context sink; radio hot-path
  `record_only()` writes stay in the ring without console IO. Pairing logs show
  mode only. Physical owner/provisioning replies use the console directly.
- Retain the exact BIN/ELF and hashes under ignored `artifacts/` before a
  physical run. `build/bringup/` is rebuildable. Decode native crash addresses
  using the pinned SDK's `xtensa-esp32s3-elf-addr2line -pfiaC -e <retained-native.elf>
  <addresses>`, or its IDF monitor with the matching build. Run them from the
  repo root, since ELF source paths are relative to it. Never decode a
  historical image with a newly compiled ELF.

## Debugging a wedged task (observed 2026-09-16)

- The storage worker stamps a heartbeat; when it stops moving for 5 s the main loop prints `PARQUET ERROR operation=worker-stall seconds=N state=… stack_free=… watchdog=…`. After `CONFIG_OS_LOGGER_WORKER_WDT_TIMEOUT_S` (60 s) the task watchdog resets the chip with a core dump, see `firmware/common/logger/README.md` (Worker watchdog). That line is the symptom to look for when a worker-side command goes unanswered while `PARQUET ROW … dropped=` climbs. `eTaskGetState` called from the other core reports a spinning task as `ready`, not `running`, so do not read `state=ready` as "idle".
- The task watchdog names the culprit per CPU (`Tasks currently running: CPU 0: parquet-sd`) and prints a `Backtrace:` line. The pinned SDK tools are on `PATH` only inside the processes that `tools/idf.sh` and `tools/coredump-read.sh` start, and no pixi task runs `addr2line`. Decode the line from the repo root in a subshell that runs the same activation steps as those scripts, after `pixi run idf-setup`. Replace `<addresses>` with the addresses from the `Backtrace:` line.

  ```sh
  pixi run bash -c 'repo_root=$PWD && source tools/idf-dependencies.lock &&
    source tools/idf-env.sh && export IDF_PATH="$idf_path" &&
    ensure_idf_python_env && source "$IDF_PATH/export.sh" >/dev/null &&
    xtensa-esp32s3-elf-addr2line -pfiaC -e firmware/esp-idf-cores3/build/bringup/opensensor_cores3.elf <addresses>'
  ```

  ELF source paths are relative to the repo root, see [development](../../shared/development.md#source-paths). The ELF must be the one that was flashed. `build/bringup/` is rebuildable, so keep the ELF with the retained binary in `artifacts/` when a session is worth debugging later. [Fatal errors / backtraces](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-guides/fatal-errors.html), [task watchdog](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/wdts.html)

## History

The Arduino era resource numbers and NimBLE-Arduino notes moved to
[CoreS3 Arduino development notes](../../history/cores3-arduino-development.md).
