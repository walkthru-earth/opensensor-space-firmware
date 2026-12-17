# LAN performance history, October 2026

Moved on 2026-12-17 (#111) from
[LAN transfer scheduling and qualification](../shared/lan-performance.md).
These are the dated 2026-10-08 host checks and the CoreS3 v6.7 follow-up on
the Arduino images. Their commands and identities are kept for
interpretation only. Number range dashes were rewritten when the text moved.
No measured value, command, file name or log line changed.

## Historical Arduino validation on 2026-10-08

The pinned [Pixi tasks](../../pixi.toml) passed: `wifi-link-test`,
`logger-work-queue-test`, `archive-sync-test`, `control-sync-test`, `common-test`,
`logger-status-test`, `logger-provision-test`, `fmt-check` and `lint`. The host
regressions cover incoming data interrupting an idle socket wait, bounded idle
waiting, authentication and session isolation, plus deterministic worker
queue-check/wait races, pre-start signals, coalescing and saturation.

Both `arduino-build` (CoreS3) and `waveshare-build`, and the generic
`logger-build-test`, compile successfully. Those historical builds used the working
copy, which also contains unrelated Waveshare configuration/schema work; their
binary hashes must not be described as isolated scheduling-only images.
`waveshare-contract-test --sanitize` failed at that historical checkout at
[its firmware identity assertion](../../tools/test_waveshare_contract.py): it
expects `arduino-waveshare-parquet-v2`, while the pre-existing working-copy
identity differs. The scheduling change does not alter that identity.

At completion of the initial host gates, no board had been flashed. Host socket timing and compilation are
not measured Wi-Fi throughput, coexistence, sampling or SD results on a board.
Keep Android, iPhone and host-collector results separate.

## Historical Arduino backpressure follow-up

The historical CoreS3 build identity for that follow-up was `arduino-cores3-parquet-v6.7`;
its measurement schema and dictionary remain unchanged, and older finalized
files retain their original provenance. The Waveshare working-copy identity
belongs to unrelated configuration/schema work and is unchanged by this fix.

The cached Arduino-ESP32 3.3.11 `HWCDC::write` uses a default 100 ms timeout
and up to 20 consecutive TX-ring retries when the USB host stops draining.
Two synchronous log writes previously gated each READ window. Availability
clipping alone would leave a check/write race, so these diagnostic sites use
no console IO at all. `debug-log-test` compiles the real implementation and
checks blocked-sink isolation, complete newest-ring retention, successful
serial forwarding and ring-only behavior even with a writable sink. Normal
console diagnostics can still encounter SDK backpressure; this change is
limited to the radio/archive request hot paths.

The follow-up passes `debug-log-test`, `wifi-link-test`, `config-test`,
`control-sync-test`, `logger-provision-test`, `telemetry-contract-test --sanitize`,
`fmt-check` and `lint`, and both board builds. The Waveshare identity assertion was a separate historical working-copy
limitation; the native migration now passes the updated contract gate. Build/test
results alone do not establish a post-deployment throughput gain. Record actual
old/new-image measurements separately in the selected board's bench record.


## Historical subsequent real-board result

The owner subsequently authorized the CoreS3 v6.7 deployment. The same 87,654-byte
file transferred without a USB reader in 0.925 to 1.045 seconds across three short
host runs; two simultaneous collectors each reached about 57 KB/s. The old-image
console-drained/undrained comparison supported USB log backpressure. Full image,
backup, transfer identities, different client counts and qualification limits are
recorded in the [dated CoreS3 bench result](../boards/m5stack-cores3/bench-verified.md#2026-10-08--cores3-v67-lan-latency-and-usb-backpressure).
