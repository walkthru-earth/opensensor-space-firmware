# CoreS3 M5Unified host fake

`pixi run telemetry-contract-test` compiles the CoreS3 module collect
(`firmware/esp-idf-cores3/bringup/sensor_modules.h` and `m5_sources.h`) and
the collect from before modules (`tools/cores3_collect_reference.h`) against
this `M5Unified.h`, then runs `tools/cores3_collect_equality.cpp` (#17 step 6).

The header keeps only the M5Unified calls that collect makes, with the type
names, enum values and member types of the pinned library. The IMU, AXP2101
registers and AW9523 port return what the test scripted. Every call that reaches a bus appends its name to `m5_fake::trace`,
so the fixture checks that both collects read the buses in the same order.
The cached accessor `isEnabled` leaves no trace.

`pixi run logger-run-test` compiles the whole CoreS3 `telemetry_logger.cpp`
against it, so the header also has the register writes and the RTC calls of that
file.

It proves that rows and read order are byte equal on the host. It does not
model bus timing, I2C errors inside M5Unified or the real sensors, which need
board evidence.
