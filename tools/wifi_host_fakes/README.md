# Wi-Fi transport host fixture

`pixi run wifi-link-test` includes the real `wifi_link.cpp` and runs it over
localhost TCP sockets. These headers replace native ESP-IDF Wi-Fi, events,
netif/SNTP, managed mDNS, the monotonic clock and FreeRTOS task creation; the
mutexes use host timed mutexes. Test code steps the server explicitly and
provides in-memory settings and a silent console. The diagnostic ring is the
real shared implementation.

The firmware asks for its fixed port 47390. That is inside the range Linux gives
to outgoing connections, so any connection on the host may hold it. The fixture
checks the port the firmware asks for and then binds a free one that the system
picks. The runner holds 47390 meanwhile, so a test that needs it fails. When
something else holds the port already, the runner leaves it at that.

The fixture checks concurrent session isolation, bounded framed requests,
response routing, handshake/idle timing and LAN settings reconciliation.
Native lifecycle fixtures cover initialization rollback, driver RAM storage,
mDNS records, SNTP anchors, connect/retry timing, temporary scans, strongest-AP
deduplication, bounded result release and credential secrecy. They also cover the
asynchronous scan (`SCAN_DONE`, stop on timeout, failed status, serving a peer
while the scan runs), the `esp_pm` CPU lock and power-save switching, task
priority and stack, and keepalive socket options with the `KeepaliveFailed`
close path. It does not
measure ESP32 radio coexistence, phone background behavior, RAM, throughput or
SD storage. The generic connectivity build and board builds remain separate
gates. The test may require permission for localhost sockets in a restricted
execution sandbox.
