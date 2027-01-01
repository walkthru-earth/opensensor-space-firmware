# Shared development workflow

This repository targets ESP32-S3 with native **ESP-IDF 6.1.1**. Application source
uses no Arduino APIs or Arduino component. Board pins, PSRAM mode, power
sequencing, storage mounting and hardware evidence belong to the board adapter;
the eleven opt-in components (OSCommon, OSSensors, OSRuntime, OSConnectivity,
OSLogger, OSLocation, `stac`, `gnss`, `gnss_reader`, `power` and `upload`) belong to [`firmware/common`](../../firmware/common/README.md).

## Host and toolchain

Host dependencies are pinned in root `pixi.toml` and `pixi.lock`. The manifest
sets `requires-pixi = ">=0.87.0"` and CI runs pixi **0.87.0**, so an older pixi
stops with a clear error. Start with
`pixi install`; run host and firmware commands through `pixi run`. Add host
packages with `pixi add`. The SDK is installed separately by the pinned
`tools/setup-idf.sh`; `tools/idf.sh` enters its own Python/compiler environment
and invokes `idf.py`, while host validators continue to use Pixi.

```sh
pixi install
pixi run idf-setup
pixi run cores3-build
pixi run waveshare-build
pixi run waveshare-build diagnostic
pixi run crowpanel-build
pixi run epaper397-build
```

| Board adapter | Source | Configuration | Hardware scope |
| --- | --- | --- | --- |
| [CoreS3](../../firmware/esp-idf-cores3/README.md) | `bringup/main.cpp` and board telemetry adapter | 16 MB flash, Quad PSRAM, USB Serial/JTAG console, native M5 components and SDSPI on existing SPI2 | Short native USB Parquet/SD/network UTC check passed; phone transfers/endurance pending; [image evidence](../boards/m5stack-cores3/bench-verified.md#board-1-first-native-esp-idf-flash-and-readback) |
| [Waveshare V2](../../firmware/esp-idf-waveshare-sim7670g/README.md) | `logger/main.cpp` or `diagnostic/main.cpp`, board IO adapter | 16 MB flash, OPI PSRAM for logger, no PSRAM for diagnostic, UART0 console and one-bit SDMMC | Short native USB and SD readback of v2.15 on 2026-10-26, see the [bench record](../boards/waveshare-esp32-s3-sim7670g/bench-verified.md#main-689bb61-usb-reflash-thing-id-and-first-geo-footer-2026-10-26). Phone sync, GNSS fix, endurance and power-cut durability remain unqualified |
| [CrowPanel e-paper](../../firmware/esp-idf-crowpanel-epaper/README.md) | `logger/main.cpp`, board IO adapter, UC8276C driver and the shared `common/epaper_ui` UI | 8 MB flash, OPI PSRAM, UART0 console through the USB bridge, SDSPI on SPI3, SEN63C on I2C, UC8276C e-paper on SPI2 | Flashed and booted on 2026-11-17 with no SEN63C wired. Panel, keys, sensor readings, sync and durability remain unqualified, see the [bench record](../boards/elecrow-crowpanel-epaper-42/bench-verified.md) |
| [Waveshare ePaper-3.97](../boards/waveshare-esp32-s3-epaper-397/README.md) | `logger/main.cpp`, board IO adapter, SSD1677 driver and the shared `common/epaper_ui` UI | 16 MB flash, OPI PSRAM, USB Serial/JTAG console, 4-bit SDMMC, SEN63C on I2C, SSD1677 e-paper on SPI3, QMI8658A accelerometer | Flashed, booted and logged SEN63C rows on 2026-11-20. The shared UI is built and host tested only. Panel visuals, keys, orientation, sync and durability remain unqualified, see the [bench record](../boards/waveshare-esp32-s3-epaper-397/bench-verified.md) |

`tools/idf-dependencies.lock` pins ESP-IDF 6.1.1 and its exact source commit.
Component manifests pin M5Unified **0.3.2**, M5GFX **0.3.2**, mDNS **1.16.1**
and Waveshare led_strip **3.1.1**. `pixi run telemetry-contract-test` fails
when the CoreS3 M5 versions in `dependencies.env`, the `os_cores3` manifest,
the footer `kConfiguration` and `dependencies.lock` disagree.
`pixi run component-pins-test` fails when any exact manifest pin differs from
a board `dependencies.lock`, a `dependencies.env` version or its
`THIRD_PARTY_NOTICES.md` row, when a lock lacks mDNS or the H3 library, or
when the H3 or LZ4 notice row names another tag, commit or version. It also
fails on a `dependencies.env` line that is not blank, a `#` comment or a plain
`NAME=value`, and on a notices row for a component no lock holds.
`pixi run version-drift-test` fails when the root README status table or a
current doc names a firmware identity, schema, dictionary, column count,
ESP-IDF version or component pin that the code does not have. The location
component pins [embedded-h3-location](https://github.com/walkthru-earth/embedded-h3-location)
**v2.1.0** as a git dependency, and each board `dependencies.lock` records its
commit. The library vendors official H3 **4.6.0** with exact source and license
hashes in its own `vendor/h3/manifest.json`. Host tests build the same commit
through `tools/h3_library.py`, which clones it once per locked commit into
`${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/embedded-h3-location/<commit>/`
and fails when the board locks disagree. It reads the locks of every app in
the board registry. The sensors component pins
[embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs)
at tag **v1.3.0**, commit `851453e2dc6074d3967994ba7bf4d6acc7461839`, the
same way. Before a release the manifest may name a full commit in place of a
tag. It holds the SEN6x, SPS30, LTR-553 and MAX17048 drivers, the Plantower
parser and warm-up rule and the sensor module contract with board renames,
plus an I2C scan planner and drivers no board uses yet. `tools/sensor_codecs_library.py`
clones it once per locked commit into
`${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/embedded-sensor-codecs/<commit>/`
and fails when the board locks disagree. A clone is checked before it gets
its commit folder, and a cached folder whose checkout is not its commit is
cloned again. A warm cache does not notice a remote tag later moved to another
commit, and builds use the lock commit, so delete the cache folder to recheck a tag.
`tools/test_sensor_codecs.py` builds the firmware driver tests against it.
Policy is to pin the latest stable release of every dependency. Rechecking on
**2026-12-31** moved mDNS to **1.16.1** and M5Unified and M5GFX to **0.3.2**,
and confirmed led_strip **3.1.1** and embedded-h3-location **v2.1.0** as
latest. M5Unified and M5GFX 0.3.3 came out on 2026-12-30 and wait for the next
check, because a release less than 3 days old is not taken. ESP-IDF stays at
**6.1.1**, the latest stable release, because 6.2 is still a beta. H3
**4.6.0**, released 2026-11-18, came in through embedded-h3-location
**v2.1.0** (#224). Dated device evidence records which
component versions each qualified image used. LZ4 is vendored **1.12.0** with checked hashes.
[LZ4 1.12.0](https://github.com/lz4/lz4/releases/tag/v1.12.0) came out on
2026-12-25 and says that security advisories for 1.11.1 and older follow. A host
comparison on 2026-12-31, in 32 bit and 64 bit mode, gave the same compressed
bytes as 1.11.0 for the same input, and the same result when decoding good and
damaged blocks, with one exception. A block of one byte from `0x01` to `0x0F`
with an expected output of 0 bytes now decodes to 0 bytes, where 1.11.0 returned
an error. Nothing is read or written outside a buffer, and our writer never makes
such a page.
Commit each board’s generated `dependencies.lock` to pin transitive component
resolution. The Waveshare diagnostic variant keeps its own in
`diagnostic/dependencies.lock`, so building it leaves the logger lock alone. Downloaded
`managed_components/` and build outputs are ignored. Use the [ESP-IDF 6.1.1 programming guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/index.html),
[native NimBLE APIs](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/bluetooth/nimble/index.html)
and [netif/SNTP manual](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/network/esp_netif_programming.html)
when changing integrations.

`tools/idf-env.sh` derives every SDK path for `idf-setup` and the build
wrappers from values pixi sets (`PIXI_WORKSPACE_NAME`, `PIXI_WORKSPACE_ROOT`,
see the [pixi environment variables](https://pixi.sh/latest/reference/environment_variables/)).
Large downloads are shared by every checkout and worktree. State bound to one
checkout's Python stays in that checkout.

| State | Scope | Default | Override |
| --- | --- | --- | --- |
| ESP-IDF source clone | Shared | `${XDG_CACHE_HOME:-~/.cache}/opensensor-space-firmware/toolchains` | `OS_TOOLCHAIN_ROOT`, or `OS_IDF_PATH` for one checkout |
| SDK compilers and tools | Shared | `~/.espressif` | `OS_IDF_TOOLS_PATH` |
| Pixi host environment | Per checkout | `.pixi/envs/default` | pixi config |
| ESP-IDF Python venv | Per checkout | `.pixi/idf-python-env/idf<X.Y>_py<X.Y>_env` | `OS_IDF_PYTHON_ENV_PATH` |

The wrapper still enforces the exact source commit for any `OS_IDF_PATH`. A venv
links to the interpreter that created it, so each checkout owns one, and
`tools/idf.sh` rebuilds it from the [committed lock](#idf-python-lock) when it is missing, its
Python link is dangling, its `pyvenv.cfg` home is not the Pixi Python of the
current checkout, or its packages differ from the lock. A new worktree needs
no manual step. The venv path never reaches the image, `repro-paths` checks that.

Each board owns its sdkconfig defaults, partitions and manifest dependencies.
Sharing a download cache does not make a sibling board a dependency.

The `[cache]` table and `PIXI_CACHE_DIR` move only pixi's own package caches,
see [pixi configuration](https://pixi.sh/latest/reference/pixi_configuration/).
Users who need those elsewhere set either one in their own pixi config, never
in this repo. The ESP-IDF cache is not a pixi cache. It follows
`XDG_CACHE_HOME` or `OS_TOOLCHAIN_ROOT`. Defaults live in `tools/idf-env.sh`
rather than `[activation.env]`, because activation values outrank the outside
environment and would make these overrides impossible.

Board wrappers verify dictionary/vendor hashes and generated ESP32-S3 flash,
PSRAM and partition configuration. Build output is ephemeral under
`firmware/<board>/build/<variant>/`; retain reviewable binaries and image hashes
in `artifacts/` before a real hardware run. The backup-gated flash wrappers
require the checked character-device port and a matching backup of exactly the
board's registered `tooling.flash_bytes`,
and flash the verified image without an implicit rebuild or full-chip erase. They use
Pixi's pinned esptool with the validated generated `flash_args` response file;
ESP-IDF 6.1.1 has no `idf.py --no-deps` option. Only bootloader, partition table,
OTA metadata and app0 regions are written. NVS is outside this plan.

```sh
pixi run cores3-flash <checked-port> backup/m5stack-cores3-flash-<timestamp>.bin
pixi run waveshare-flash <checked-port> backup/waveshare-sim7670g-v2-flash-<timestamp>.bin
pixi run waveshare-flash <checked-port> backup/waveshare-sim7670g-v2-flash-<timestamp>.bin diagnostic
pixi run crowpanel-flash <checked-port> backup/crowpanel-epaper-42-flash-<timestamp>.bin
pixi run epaper397-flash <checked-port> backup/waveshare-epaper-397-flash-<timestamp>.bin
```

Follow [the full identification/backup sequence](../../AGENTS.md#before-any-physical-flash-write)
first. Never erase Thing/config NVS or format the card. The migration retains
NVS namespaces, keys and value types and existing flash partition offsets;
The logger configuration retains the earlier two-universal-MAC policy
(`CONFIG_ESP32S3_UNIVERSAL_MAC_ADDRESSES_TWO=y`), preserving Bluetooth base+1.
IDF's four-MAC default would shift Bluetooth to base+2 and fail to load the
existing singleton local IRK. Bonded client reconnect still needs qualification;
never erase keys to work around an identity mismatch.

If the checkout or managed environment moved and a tool reports an old
interpreter path, run `pixi install` to reconcile it. Use `python -m esptool` /
`python -m espefuse` through project tasks rather than stale entry-point shebangs.

### Serial ports on macOS and Linux

`pixi run ports` lists the serial ports on both systems. Linux also lists ports
that are built into the computer, `/dev/ttyS0` and up. They are not boards.
`pixi run ports VID:PID` lists only USB devices. Put the port of your board where
a command says `<port>`. The examples in the tools use a macOS name.

| Board USB connection | macOS | Linux |
| --- | --- | --- |
| USB port of the ESP32-S3, as on CoreS3 and ePaper-3.97 | `/dev/cu.usbmodem*` | `/dev/ttyACM*` |
| USB to serial chip on the board, as on Waveshare V2 and the CrowPanel | `/dev/cu.wchusbserial*` or `/dev/cu.usbserial*` | `/dev/ttyUSB*` or `/dev/ttyACM*` |

On Linux your user needs read and write access to the port. Most systems give
it to the group `dialout`, and Arch Linux to `uucp`. Add your user once with
the one line for your system, then log out and in again. This is the step from
the [ESP-IDF guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/establish-serial-connection.html).

```sh
sudo usermod -a -G dialout "$USER"   # Fedora, Debian, Ubuntu and most others
sudo usermod -a -G uucp "$USER"      # Arch Linux
```

If a board does not answer on Linux, check that ModemManager does not use the
port, see [esptool troubleshooting](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/troubleshooting.html).

Hash files with `pixi run sha256sum <file>`. It is the same tool on both
systems. Run it inside this checkout, because Pixi needs its `pixi.toml`. The
file can be anywhere. Fedora does not install `shasum` by default.

### IDF Python lock

The SDK's own `idf_tools.py install-python-env` resolves its Python packages
on each install against `espidf.constraints.v6.1.txt`, a file on the Espressif
host that moves and carries no checksum. This repo does not run that step
(#176). `tools/idf-python/idf<X.Y>_py<X.Y>.txt` pins every package of the venv,
one file per ESP-IDF and Python minor version, with the exact version and the
SHA-256 of each wheel for the two Pixi platforms. `tools/idf-env.sh` creates the
venv with `python -m venv` and installs the lock with
`pip install --require-hashes --no-deps`. pip resolves nothing and refuses any
file whose hash is not in the lock. `pip check` then proves the set is complete.
`IDF_PYTHON_CHECK_CONSTRAINTS=no` stops the SDK from asking for the constraints
file on each `idf.py` run. The SDK still checks that every package its
requirements name is installed.

A release with no wheel for one of the platforms on the Pixi Python is pinned by
the SHA-256 of its source archive and named in the lock's `from-source` header.
On Python 3.15 that is `esptool`, which ships no wheel. pip builds it without
build isolation, so the build uses only the locked `setuptools` and downloads
nothing unhashed.

`tools/idf-python/idf<X.Y>_overrides.txt` holds exact `name==version` pins that
replace what the SDK constraints allow, for a security fix the constraints cap
out. `idf-python-lock` installs them over the SDK installer's set in its
temporary venv, binary only, runs `pip check`, and hashes the result like any
other package. The lock's `overrides` header names each one, and
`idf-python-lock-test` fails when it differs from the file. An override departs
from the set Espressif tested. The ESP-IDF 6.1 constraints cap `cryptography`
below 49, so `idf6.1_overrides.txt` pins `cryptography==51.0.1`, the host pin,
for CVE-2026-69247, CVE-2026-69248 and CVE-2026-69249 (#258). Drop that file at
the ESP-IDF 6.2 bump and lock against the new constraints. Add an override for
the new SDK only when its constraints still hold a fix back.

`pixi run idf-python-check` fails when the venv holds any package, or version,
that the lock does not list. CI runs it after each board build and after the
`repro-paths` check, and the release workflow runs it after each build, so a
release installs the same set as CI. The CI SDK cache key hashes the lock, so a
changed lock starts from an empty venv.

The lock header records the SDK commit, the Python version, the SHA-256 of the
SDK's `requirements.core.txt`, the URL and SHA-256 of the constraints file it
was resolved against, and the overrides. Refresh it after a change of
`ESP_IDF_COMMIT` in `tools/idf-dependencies.lock` or of the Pixi Python, or to
take package updates.

```sh
pixi run idf-setup          # the pinned SDK clone must exist
pixi run idf-python-lock    # resolve with the SDK installer, look up PyPI hashes
pixi run idf-python-lock-test
pixi run idf-setup          # rebuilds this checkout's venv from the new lock
```

`idf-python-lock` runs the SDK installer in a temporary venv with a temporary
`IDF_TOOLS_PATH`, so `~/.espressif` and the shared SDK are not touched. It then
reads each package's files from PyPI and fails on a yanked release. Review the
lock diff like any dependency bump, then build every board. A lock or overrides
file for an old SDK or Python is deleted, since `idf-python-lock-test` refuses
stale files.

### Copy a board archive to the laptop

`ble-sync` lists and copies the finalized files over BLE, or over the LAN with
a token file.

```sh
pixi run ble-sync --lan <host> --token-file <token file> list
pixi run ble-sync --lan <host> --token-file <token file> fetch '<name>.parquet' --out artifacts/one
pixi run ble-sync --lan <host> --token-file <token file> fetch '<name>.json' --out artifacts/one
pixi run ble-sync --lan <host> --token-file <token file> sync --out artifacts/archive
```

A board with STAC columns also lists a `.json` sidecar right after each dated
Parquet that has one. `LIST END count=` counts both. `sync` copies each
Parquet first and then its sidecar. A single `fetch` of a sidecar needs its
Parquet already under the same `--out`. A sidecar is saved only when it
describes that Parquet by id, size, SHA-256 and row count. If the board
refuses a sidecar, or it arrives damaged or does not match, `sync` still copies
the other files, lists the bad one under `sidecar_failures` in `manifest.json`
and exits 1. Run `sync` again with the same `--out` to retry. It copies and
checks every file again and keeps the old report as `manifest-1.json`. A
failed sidecar that the new run does not reach, as with `--limit`, stays on
the list until a run stores it. A sidecar damaged on the card fails each time, and its Parquet is still good. A
lost connection or a bad Parquet stops `sync` with a message and no manifest,
and the same command can be run again. A folder whose `manifest.json` lists no
failure is complete and is never written again. The rule is in the
[sync protocol](ble-sync-protocol.md). USB serial `parquet list` shows Parquet
files only.

### Catalog documents of a store

A board uploads its files and its Collection and never reads the store. So a
computer writes the documents that link them, the root `catalog.json`,
`README.md` and `AGENTS.md` and the same three files for each year and month of
a Thing. The tool for that is in opensensor-registry, where the daily job of the
shared place uses it too. [Its guide](https://github.com/walkthru-earth/opensensor-registry/blob/main/docs/store-catalogs.md)
says how to run it for your own store, with the steps for a source.coop key. It
was `pixi run upload-catalog` here before.

These points are not in the guide.

- A new Thing with no valid `collection.json` gets no link and no Catalogs, and
  the root `README.md` names it. Set the owner fields in the app, and the first
  run after the board uploaded its Collection links it.
- A File Item is linked only when its name is `data_HHMM.json` or
  `data_HHMM_NN.json`. Files with other names are ignored, and the run prints a
  note about them.
- A document is written before the one that links it and the root last, so a run
  that stops in the middle leaves no dead link. Run it again to finish. A
  document with the same bytes is not written again.
- `store-catalog-plan.json` in the output folder lists each planned document.
  One folder serves one run at a time.
- With `s3://` and an address from `AWS_ENDPOINT_URL` or the profile, the SDK
  puts the bucket in front of a host name. For a store on this computer give
  `http://127.0.0.1:<port>` there.
- It makes no `thumbnail.png` and no `items.parquet`, and it does not run rashid.
- The number of requests of one run is in a table in the
  [older text of this section](https://github.com/walkthru-earth/opensensor-space-firmware/blob/490e214d7b92556aff9d00f33c600e9ec91d9af4/docs/shared/development.md#catalog-documents-of-a-store).
  Only its first row was measured, on 2026-12-23 on a copy of the live store.
  The other two rows are scaled from one Thing. The guide replaces the steps
  and the command in that text.

### LAN OTA and core dump readback

A logger on the LAN takes a new app image without USB (#40). Build the image,
then push it with the LAN token file.

```sh
pixi run ble-sync --lan <host> --token-file <token file> ota firmware/<board>/build/<variant>/<app>.bin --reboot
pixi run ble-sync --lan <host> --token-file <token file> ota-cancel
```

`ota` checks the chip and project name in the file first, then sends it in
order and waits for the SHA-256 check. Its JSON answer names the image's
`project` and `version`. The device refuses an image whose version is older
than the running app's, or does not parse, when the running version parses.
A build of a tag holds the tag, and a later commit holds
`<tag>-<N>-g<hash>`, which ranks above the tag by N. A build with no tag
behind it holds a bare commit hash, so a board running one takes any image,
with `OTA VERSION rule=off reason=running-untagged` in the log. Once a board
runs a tagged build or a build after a tag, it refuses an untagged image
(`ERROR` 18 `version`, for example a build from a shallow clone without
tags) and an older one (`downgrade`). Only a USB flash with the gated steps
in the root `AGENTS.md` takes it back. Fetch tags (`git fetch --tags`) before
a build you mean to push over LAN. See the version rule in
[LAN OTA](ble-sync-protocol.md#lan-ota). Without `--reboot` the image waits for
the next `REBOOT` or power cycle. `ota-cancel` drops an upload or a staged
image. After the reboot look for the `SELFTEST` line on serial. Rollback is
off, see [OTA](security-hardening.md#ota).

**A capture counts only after a crash search.** A board restarts by itself
after a panic and logs on, so a healthy end of a log proves nothing about its
start. On 2026-12-22 three crashes on the ePaper-3.97 stayed unseen in short
captures taken before a flash. Before any capture counts as a pass, search the
whole file, the short ones before a flash too.

- No `Guru Meditation`, `Backtrace:`, `abort()`, `assert failed` or `stack
  overflow`.
- One `App version` line for each restart you made, no more.
- The `reset=` value beside each `boot_seq=` is the one you caused. A reset
  over USB reads 11, `esp_restart` reads 3 and a panic reads 4.
- `boot_seq` has no gap between two captures. A gap is a start nobody saw, so
  say so in the record.
- No new `COREDUMP present=1 valid=1` line.

A crash saves a core dump to the `coredump` partition. Read it over USB only,
with the same build that crashed.

```sh
pixi run coredump-read cores3 <checked-port>
pixi run coredump-read waveshare <checked-port> [logger|diagnostic]
pixi run coredump-read cores3 <checked-port> --erase
```

It prints the crashed task and the backtraces and leaves the partition alone,
so the same crash can be read again. `--erase` clears that partition after a
good print. `--dry-run` prints the commands only. No raw dump stays on the
host, even when decoding fails. There is no LAN core dump on purpose.

#### Opening a native USB port

CoreS3 and ePaper-3.97 have their console on the USB port of the ESP32-S3. A program
that opens this port with DTR and RTS off restarts the board. The log then shows
`rst:0x15 (USB_UART_CHIP_RESET)` and `reset=11`. **Every row still in memory is
lost**, so flush them first, over BLE or with `pixi run parquet-device`.

`pixi run capture` without `--reset` and `pixi run parquet-device` keep both lines on.
`--reset` restarts the board on purpose, so flush before it too. On 2026-12-22 a capture
without `--reset` went on in the same boot on both boards, and the flush saved all 8 rows.
Closing the port did not restart them either, since the next start had the next boot
number. This was seen once per board, on macOS only. A new boot number in the next capture
is the sign of a restart.

### C++ dialect

Firmware and host tests are pinned to C++23. ESP-IDF 6.1.1 adds `-std=gnu++26`
for chip targets, so every repo-owned component calls
`os_pin_cxx_standard(${COMPONENT_LIB})` from
[`firmware/cmake/os_cxx_standard.cmake`](../../firmware/cmake/os_cxx_standard.cmake),
which appends `$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>`. Board and fixture
projects include that file before `project.cmake`. C sources such as vendored
H3 keep the SDK C dialect, and third-party components keep the SDK default.
The standard is named in three places. Change them together.

| Place | Spelling |
| --- | --- |
| `firmware/cmake/os_cxx_standard.cmake` | `-std=gnu++23` in the function body |
| `tools/host_cxx.py` | `CXX_STD = "-std=c++23"` for every `tools/test_*.py` |
| `tools/lint.sh` | cppcheck `--std=c++23` |

`python tools/check_idf_target.py --cxx-dialect` fails when the three disagree,
or when a `tools/test_*.py` hardcodes a C++ `-std` instead of importing
`CXX_STD`. C standards such as `-std=c99` for H3 stay allowed.
`tools/lint.sh` runs it first. Every board build runs `check_idf_target.py`,
which repeats that check and reads `build/<variant>/compile_commands.json`. It
fails when the last `-std` on any repo-owned `.cpp` is not the pinned GNU
dialect, or when a repo `.c` file gets a C++ standard. `managed_components` and
build outputs are skipped. The logger compile test, the connectivity
fixture and the PSRAM probe have no board target, so they run only that
per-file check with `check_idf_target.py --compile-dialect <build>`, and
`compile-dialect-test` fails if one of them stops calling it. Style rules live at the top of
[`AGENTS.md`](../../AGENTS.md#c-standard-and-style).

`tools/lint.sh` then runs `tools/check_board_conditionals.py`, which fails on
any `#if`, `#ifdef`, `#ifndef` or `#elif` in `firmware/common` (vendor code
skipped) whose condition names a board, a modem or a chip target, such as
`CORES3`, `WAVESHARE`, `SIM7670` or `CONFIG_IDF_TARGET_ESP32S3`, also inside a
longer macro name, on a continued line or past a block comment. A name in a
trailing comment does not count. `CONFIG_IDF_TARGET_ARCH_*` names a CPU family
and stays allowed. Lint passes only on exit 0, so a check that cannot run
fails it. `board-conditionals-test` covers the rule. Shared code takes board
capabilities from hooks, `ServiceConfig` and sdkconfig defaults instead.

`tools/check_retired_names.py` then fails on any tracked file that still names
a retired AQ wire, NVS, Kconfig or serial name from before #93, such as the old
mDNS service, LAN handshake, GATT base UUID, NVS namespaces, `AQ_` Kconfig
symbols or `AQ <WORD>` serial tags. The dated bench records, the migration log
and the #93 audit are history and stay exempt. No `sdkconfig.rename` shim maps
the old Kconfig names, so a saved sdkconfig value under an old name is dropped.
The old board component names are retired too (#111). The board components
are `os_cores3`, `os_waveshare_logger` and `os_waveshare_diagnostic`.
The old logger source file names are retired too (#111). The logger sources
are `firmware/common/logger/src/os_logger*`.
The old common source file names are retired too (#111). They are now
`os_location`, `os_battery_health`, `os_console`, `os_ltr553` and `os_max17048`.
The last two later moved to embedded-sensor-codecs as
`embedded_sensor_codecs/ltr553.h` and `embedded_sensor_codecs/max17048.h` (#17).
`retired-names-test` covers the rule.

### Source paths

Two checkouts of one commit build the same image. Every repo-owned component
also calls `os_map_source_paths(${COMPONENT_LIB})` from
[`firmware/cmake/os_source_paths.cmake`](../../firmware/cmake/os_source_paths.cmake),
which adds `-ffile-prefix-map=<repo root>=.`. `__FILE__` in asserts and
`ESP_ERROR_CHECK` then reads `./firmware/common/...` instead of the checkout
path, because the SDK's `CONFIG_COMPILER_HIDE_PATHS_MACROS` maps only the board
project directory. Each board project also calls `os_map_debug_paths()`, a
`-fdebug-prefix-map` of the repo root for every component, since the app image
embeds the ELF SHA-256 and third-party debug info (managed components, the
NimBLE copy in the build directory) would otherwise still carry the path.
Neither flag changes code. The board build and `--compile-dialect` fail when a
repo C or C++ file misses the map. `pixi run repro-paths-check [board]
[variant]` builds HEAD twice and compares, see CI below. It needs the SDK and
the network for managed components, and it leaves uncommitted edits out.

Source paths in the ELF are relative to the repo root. Function and line
resolve from anywhere, but run `addr2line`, `gdb`, `idf.py monitor` and the
core dump tools from the repo root so they find the source files.

On 2026-10-17 one `std::format_to_n` call added to the CoreS3 image at `-Og`
with xtensa GCC 15.2.0 cost about 341 KB of flash image and 5 KB of DIRAM
against the same build with `snprintf`. Device code keeps `snprintf` until a
later toolchain shows a smaller cost.

### Editor setup

The repo root `.clangd` points clangd at the board compile databases, so build
each board once to create them. Run `pixi run cores3-build` and
`pixi run waveshare-build logger`. Run `pixi run waveshare-build diagnostic`
too before you edit the Waveshare diagnostic image, which has its own
database. Shared code under `firmware/common` borrows the CoreS3 database,
except `firmware/common/gnss_reader`, which only the Waveshare logger builds.
Never commit `compile_commands.json` or anything under `build/`.
A database describes the branch it was built on. After you switch branches,
or when a PR adds a component or a managed dependency, run
`pixi run cores3-build` or `pixi run waveshare-build logger` again for the
board you edit, then restart clangd so it reads the new database.

Host tests under `tools/` run without a board build. Each `tools/test_*.py`
passes its own `-I` list to the host `clang++`, and `tools/host_cxx.py` holds
only the dialect flag. `.clangd` adds `-std=c++23` and the shared include
folders most tests use. The tests with a fakes folder of their own
(`wifi_host_fakes`, `sd_memory_host_fakes`, `logger_work_host_fakes`,
`logger_run_fakes`) get the
exact list their script passes, and `test_h3_polygon.cpp` adds
`host_fakes/h3_alloc`. `test_stac_item.cpp` and `test_stac_collection.cpp` read the CoreS3 contract,
`partial_rebuild_fixture.cpp` reads the Waveshare field table and
`footer_fixture.h` reads the CoreS3 contract first, as the comments in
`.clangd` say. The editor needs one CoreS3 build for the tests that include a
location header. The host scripts build embedded-h3-location from a cache
clone whose path `.clangd` cannot name, so the editor reads the same commit
from `firmware/esp-idf-cores3/managed_components` and the `h3api.h` that the
build generates. On 2026-11-09, after `pixi run cores3-build`, every `.cpp`
and `.h` directly in `tools/` checked with 0 errors. A new test that adds an
include folder or a fakes folder needs the same line in `.clangd`.

Use the clangd that pixi pins (the `clang-tools` entry in `pixi.toml`) and let
it ask the xtensa compiler for its headers. In VS Code with the clangd
extension put this in your own `.vscode/settings.json`, which git ignores.

```json
{
  "clangd.path": "${workspaceFolder}/.pixi/envs/default/bin/clangd",
  "clangd.arguments": [
    "--query-driver=${userHome}/.espressif/tools/xtensa-esp-elf/**/bin/xtensa-esp32s3-elf-*"
  ]
}
```

If `OS_IDF_TOOLS_PATH` moves the SDK tools away from `~/.espressif`, change the
glob to match. clangd runs every compiler the glob matches, so keep it narrow
instead of the `**` the ESP-IDF extension docs show. The `esp-clangd` that
`pixi run idf-setup` installs also works as `clangd.path`.

Check a file from the repo root with the same flags.

```sh
.pixi/envs/default/bin/clangd --check=firmware/common/logger/src/os_logger.cpp \
  --check-locations=false \
  --query-driver="$HOME/.espressif/tools/xtensa-esp-elf/**/bin/xtensa-esp32s3-elf-*"
```

It ends with `All checks completed, 0 errors` once the databases exist. Spell
checkers that read `cspell.json` know the project words.

## Native migration validation 2026-10-09

The migration passed native board and generic component builds plus host
contracts. Those results establish compilation and logic compatibility.
A subsequent [dated CoreS3 native flash/readback](../boards/m5stack-cores3/bench-verified.md#board-1-first-native-esp-idf-flash-and-readback)
qualifies only its short SD/USB/sensor/time run. Waveshare has a short native
USB and SD readback of v2.15 on 2026-10-26 in its
[bench record](../boards/waveshare-esp32-s3-sim7670g/bench-verified.md#main-689bb61-usb-reflash-thing-id-and-first-geo-footer-2026-10-26),
and its phone sync, GNSS fix, endurance and power-cut durability remain
unqualified. Historical Arduino results retain their original image scope.
Proto 3 phone transfers, reconnect, coexistence, sustained arbitration and
power-cut durability need separate device qualification.

## Dependency and shared-code policy

Use current official documentation and verify the latest stable release before
choosing or changing an SDK/component version. Pin the exact version/source
identity and generated dependency resolution; document any older compatibility
choice with evidence. Do not silently track floating `latest`/`master` or add
Arduino APIs/components. SDK and host-tool environments remain separate.

All eleven components (OSCommon, OSSensors, OSRuntime, OSConnectivity, OSLogger,
OSLocation, `stac`, `gnss`, `gnss_reader`, `power` and `upload`) stay board-neutral and reusable.
Each board owns pin maps, controller initialization, power/display/sensor/RTC
capabilities, filesystem mounting and its measurement/provenance dictionary.
Reuse board-neutral interfaces with borrowed IO callbacks rather than copying
a sibling's GPIO, PSRAM or mount policy.

## Adding a board

Use the [ESP32-S3 porting note](board-porting.md) for logger hooks, transport
configuration, hardware capabilities and the qualification sequence. The
[adapter contract](../../firmware/common/logger/README.md) owns logger lifecycle
and callback details. Shared logic stays in `firmware/common`, with no board-name
conditionals or sibling trial dependencies.

## Verification

Every firmware PR runs the host gate and builds every board (CoreS3, Waveshare V2, CrowPanel e-paper and Waveshare ePaper-3.97). Use cached
build directories and the pinned Pixi environment. Run additional gates for the
changed subsystem. Preserve vendored bytes and licenses. Generic fixtures never
get flashed.

```sh
pixi run gate
pixi run connectivity-build-test
pixi run cores3-build
pixi run waveshare-build
```

`pixi run gate` runs `tools/gate.sh`. It runs `fmt-check`, `lint` and every
host contract and fixture task in a fixed list, with ASan and UBSan wherever
the task supports `--sanitize`. It stops at the first failure and prints which
task failed. Pass `--keep-going` to run the whole list and see every failure.
Tasks that need a board, a serial port, Bluetooth, a LAN peer or the ESP-IDF
SDK are not in the gate. Add a new host test task to that list when you add it
to `pixi.toml`, and to one shard in `tools/gate_shards.txt`. The clang,
clang-format and cppcheck used by the gate come from exact Pixi pins on macOS
and Linux, so local runs and CI see the same tools.

`pixi run gate --shard N/M` runs only shard N of the M shards in
`tools/gate_shards.txt`, in list order. Each line there is
`<shard> <task> <seconds>`, the seconds being the task's time in a CI run, and
the shards are balanced by those times. Every run, sharded or not, refuses to
start when a gate task is in no shard or in two, when a line names no gate
task, when a line is not `<shard> <task> <seconds>` with a shard of 1 or more,
or when a shard is empty, and `--shard` refuses an M that is not the
number of shards in the file. Put a new task in the lightest shard. A local
run with no `--shard` still runs every task, and `gate-shards-test` proves
each of these rules.

### Task stacks

`pixi run stack-budget --check` compares the static worst case of each tracked
task with its stack. On top of it comes a reserve of 608 bytes for what FreeRTOS
keeps on every task stack. `reserve_parts` in `tools/stack_budget.json` holds
the same list. The paths are below `components/` of the pinned ESP-IDF 6.1.1. An
SDK update fails the test until somebody reads the parts again.

| Part | Bytes | Source |
| :--- | ---: | :--- |
| Alignment of the stack top | 16 | `freertos/FreeRTOS-Kernel/tasks.c:1055` |
| Save area of the FPU and the vector unit | 320 | `xtensa/include/xtensa_context.h:344`, `freertos/FreeRTOS-Kernel/portable/xtensa/port.c:196` |
| Thread local data, compared with each ELF | 16 | `port.c:252` |
| Task wrapper | 32 | `port.c:145` |
| Interrupt frame, one, with the last window spill | 208 | `xtensa/include/xtensa_context.h:195`, `xtensa/xtensa_vectors.S:746` and `:755` |
| Overflow canary | 16 | `freertos/FreeRTOS-Kernel/include/freertos/stack_macros.h:95` |

A function with no frame data fails the check. It counted as zero without a
word until 2026-12-22. That was so for weak functions, ROM code, the Wi-Fi and
PHY libraries and names that share an address, and it hid the allocation hook
that overflowed the stack of `ipc0` (#297).

A call through a pointer follows the rules in `tools/stack_budget.json`. One
without a rule fails the check. A new rule needs its source, the line that sets
the pointer.

| Key | Meaning |
| :--- | :--- |
| `from`, `to` | The functions that make the call and the ones they can reach. `rom:name` is a ROM function |
| `exact` | `to` holds every value of the pointer. Such a call does not count towards `indirect_depth` |
| `called_by` | The rule holds only when one of these functions made the call to `from` and sets the pointer itself |
| `under` | The rule holds only below one of these functions, so a print goes to the console and not to the card |
| `dispatch` | For a task that runs what others hand it, such as `ipc`, `sys_evt` and `esp_timer`. `through` is the function that takes a callback, `callers` names each function that calls it and what it hands over, `elsewhere` lists function addresses the caller uses for something else. A caller that is missing fails, and so does a callback whose address the caller loads. Timers set through the OS table of the Wi-Fi library are the exception, see [below](#what-the-stack-check-does-not-cover) |
| `impossible` | A call the source rules out, with the reason |
| `no_target` | A pointer call that adds nothing, with the reason. The report prints it |
| `no_return` | Functions that never come back. The check proves it from the linked code |
| `moves_stack` | Assembler that switches to the stack of another task, with the reason |
| `unmatched` | Patterns an image has no code for, see [a new board](board-porting.md#stack-check-of-a-new-board). A pattern that matches nothing and is not listed fails |

A failed check groups its findings by kind and says for each kind which file to
change and which command to run. It prints the first eight of a kind, `--all`
prints every one.

Some ESP-IDF tasks run code of ours, or code we start.

| Task | Stack | What it runs for us | In the budget |
| :--- | ---: | :--- | :--- |
| `ipc0`, `ipc1` | 2,048 | The Bluetooth interrupt allocation and other calls the SDK sends to one core | Yes, `ipc`, the normal path |
| `sys_evt` | 3,072 | The Wi-Fi and IP event handlers of ESP-IDF, ours and the one of mDNS | Yes |
| `nimble_host` | 8,192 | GAP and GATT callbacks | Yes |
| `esp_timer` | 4,480 | The worker watchdog, the key scan of the e-paper boards, and the timers of mDNS, NimBLE, the PHY and the Wi-Fi library | Yes |
| `main` | 3,584 | `app_main` | Yes, except in the Waveshare diagnostic image |
| lwIP, `tcpip` | 3,072 | The SNTP and DNS callbacks of `network_time.cpp` | No |
| Wi-Fi, Bluetooth controller, `mdns`, FreeRTOS timer and idle | | No callback of ours | No |

`ipc`, `sys_evt` and `esp_timer` are larger than the ESP-IDF defaults of 1,280,
2,304 and 3,584 bytes. That costs 1,536, 768 and 896 bytes, together 3,200
bytes of internal memory. The upload task needs 18,432 bytes free when it
starts.

| Board | Free before | Free after, by subtraction |
| :--- | ---: | ---: |
| CrowPanel | about 31,700, an estimate | about 28,500 |
| CoreS3 | 28,671, measured | about 25,400 |
| ePaper-3.97 | 27,903, measured `dma_low` with upload off | about 24,700 |
| SIM7670G V2 | not measured | not known |

The bench of 2026-12-22 ran the larger stacks on three boards, with 60 clean
starts of 60 on each. Free DMA memory fell by 3,124 to 3,364 bytes. On CoreS3
the upload task was already running, so the 18,432 bytes do not apply to that
row.

| Board | `dma_free` before | `dma_free` after | `dma_min` before | `dma_min` after |
| :--- | ---: | ---: | ---: | ---: |
| CoreS3, upload on, at 62 s | 17,411 | 14,055 | 12,452 | 8,992 |
| ePaper-3.97, upload off | 33,159 | 29,795 | 32,040 | 27,940 |
| SIM7670G V2, Wi-Fi off | 50,503 | 47,379 | 32,040 | 32,064 |

The lowest free stack after 21 minutes was 2,024 bytes for `sys_evt` and 3,916
for `esp_timer` on CoreS3, and 2,028 and 3,916 on the ePaper-3.97. A BLE copy and
a LAN copy that overlapped for about 27 s, with uploads during both, took `dma_min` on
CoreS3 down to 6,612, the lowest seen on that image, see its [bench record](../boards/m5stack-cores3/bench-verified.md#2026-12-22-larger-sdk-task-stacks-324).
The other boards did not run that load. The SIM7670G
V2 ran only 75 s without Wi-Fi, and the CrowPanel was not on the bench.

#### What the stack check does not cover

The figures are static. The bench stayed far below them and did not reach the
deepest paths, so it does not prove them. These parts are left out.

- **Long chains of loose rules.** At most `indirect_depth` calls through rules
  that are not `exact` count on one path, 2 by default. The report shows how
  many it left out as `unresolved indirect`.
- **A new callback behind a wide rule.** A rule such as `from`
  `firmware/common/*::*` for the log sinks covers every pointer call in those
  files. A new callback there does not fail, it is taken for a log sink. Give a
  new callback its own rule. `dispatch` closes this gap for the event loop,
  `ipc` and the timers set by a direct call.
- **Timers set through the OS table of the Wi-Fi library.** The library and
  `wpa_supplicant/port/eloop.c` set their timers through a table of functions,
  and the check sees only the wrapper `esp_coex_common_timer_setfn_wrapper`.
  Its callbacks are listed by hand. A missing one stays silent and the figure of
  `esp_timer` can be too low. Without `cnx_obss_scan_timeout` it falls from
  3,632 to 2,096. Read the list again after an SDK update.
- **A callback in a constant table.** The check sees a callback that the code
  of the caller loads. One in a `static const` structure has to be named by
  hand.
- **The background scan of the Wi-Fi library.** An access point can ask a
  connected station to scan for its neighbours, and the library starts that
  scan in `esp_timer`. We found no setting that rules it out. The scan runs
  callbacks inside the closed library, and five functions that call them are in
  `no_target`. Instead the figure keeps the first PHY calibration on that path.
  It cannot run there, because the station is connected, and it is 1,104 bytes
  deeper than the rest of the path. The stack has 240 bytes more on top.
- **Library functions without a symbol.** 43 functions of the Wi-Fi and
  coexistence libraries on CoreS3 call 26 that have no name in the ELF. Those
  count as zero. Of our tasks only `board` and `esp_timer` reach any, eight with
  frames of 32 to 64 bytes.
- **Errors in `ipc`.** An error log or an assert comes only after a failure.
  The report prints NOT COVERED with that figure.
- **`main` of the Waveshare diagnostic image.** The shared print rules lead to
  a socket write that image never does.
- **`tcpip`.** The rules join lwIP paths that cannot happen together, and the
  sum is larger than the stack. Its measure is `tcpip` in `DIAG tasks`, the
  bytes never used.
- **Tasks with no callback of ours**, in the last row of the table above.
- **Recursion.** It is cut where it closes, and the report flags it.
- **Inline assembler.** A call inside inline assembler of a compiled function
  is not in the GCC call graph.
- **A build of another checkout.** The rules use repo paths and match nothing in
  a build made in another folder.

### Continuous integration

`.github/workflows/ci.yml` runs on every pull request, on pushes to `main`,
and by hand from the Actions tab (`workflow_dispatch`).

- **Workflow lint** runs `actionlint` (with `shellcheck`) and `zizmor` on
  `.github/` at exact conda-forge pins through `pixi exec`. Run the same
  commands locally before changing a workflow.
- **Host gate** runs `pixi run gate --keep-going --shard N/M` on Ubuntu with
  the locked Pixi environment, one parallel job per shard of
  `tools/gate_shards.txt` (`Host gate 1` to `Host gate 3`). Each job has its
  own 20 minute step. The matrix lists every shard, and each job passes its
  index and the job count, so a matrix with a shard too few or too many fails.
  Each task runs under GNU `timeout` from the Pixi
  `coreutils` pin, 300 s by default (`OS_GATE_TASK_TIMEOUT` overrides it), and
  a stalled task is reported as `TIMEOUT` by name in the gate summary. Split a
  task that comes near this limit, as `upload-test`, `upload-mutations-test`
  and `upload-mutations-b-test` run a third of the upload mutations each. The
  gate refuses to start when a `*-test` task in `pixi.toml` is missing from its
  list, except the two SDK fixtures the board job runs. Rebalance the shards
  from a fresh CI run's gate summaries when one shard passes 60 percent of its
  step.
- **Board scripts on macOS** runs `backup-test`, `esp-read-test` and
  `boards-test` on a macOS runner. The host gate runs the same tasks on Linux.
  Only the backup script runs to its end, with a fake esptool. The build,
  flash and restore scripts run their checks of the board, the files and the
  LZ4 hash, and stop before ESP-IDF or esptool. CI never runs `idf-setup` or a
  firmware build on macOS.
- **Board builds** run `pixi run idf-setup`, then `cores3-build`,
  `waveshare-build logger`, `waveshare-build diagnostic`, `crowpanel-build`,
  `epaper397-build`, and the generic `connectivity-build-test` and
  `logger-build-test` fixtures. The SDK comes
  from the same `setup-idf.sh` path developers use, so CI builds exactly the
  commit in `tools/idf-dependencies.lock`. After each build
  `idf-python-check` proves the IDF venv still matches the
  [IDF Python lock](#idf-python-lock). The SDK and ccache caches are
  restored on every run but written only by pushes to `main`, and the SDK is
  saved from the cores3 leg alone, so pull requests never evict the `main`
  entries. `waveshare-psram-build` stays a manual SDK fixture. A
  `bench-stall` leg compiles the CoreS3 and Waveshare logger bench images
  with `OS_BENCH=stall`, so the `CONFIG_OS_LOGGER_BENCH_STALL` code keeps
  building. `bench-delta` legs do the same with `OS_BENCH=delta` for the
  `CONFIG_OS_LOGGER_DELTA_INTEGERS` switch (#135) on CoreS3, Waveshare V2
  and the CrowPanel, whose history restore reads DELTA pages (#229). They
  only compile them and have no size or slot check.
- Each board job uploads its `idf.py size --format json2` report and
  `os-build-sha256.json` as the `size-<board>` artifact, and the ELF, map and
  `flash_args` as `firmware-<board>`. Both are kept 90 days for `main` builds
  and 7 days otherwise. The job summary shows a size table. For a pull request
  the change is measured against the green build of its base commit, else
  against the newest green `main` build, and the summary names which commit
  was used. A malformed baseline prints a warning and the absolute table.
- Each board job then runs `ota-slot-check`, which fails when the app image
  uses more than half of the smallest app slot in that variant's
  `partitions.csv`. The share and the measurements behind it live in
  `tools/ota_slot_check.py`.
- **Reproducible image paths** runs `repro-paths-check <board> <variant>` in
  one parallel leg per board, for the telemetry app a release ships, CoreS3
  `bringup` and the `logger` of Waveshare V2, CrowPanel and ePaper-3.97. The
  Waveshare diagnostic is not released and has no leg. `boards-test` fails
  when a leg is missing. Each leg
  builds its image in two git worktrees of the commit at paths of different
  length, with `SOURCE_DATE_EPOCH` set to the commit time, and fails unless
  every file in the two `os-build-sha256.json` manifests matches, the app,
  bootloader, partition table, OTA data, `sdkconfig` and flash arguments. The
  compiler database and project description hold absolute paths by design and
  are left out. On a failure it names the file, the count of differing bytes
  and whether a checkout path is in it. The job runs without ccache.
- **CI result** waits for every other job and fails unless each one passed.
  A skipped job passes only when its id is listed in `ALLOWED_SKIPS` in that
  job, which is empty today because no job has an `if:`. It is the single
  required check.
- `.github/workflows/release.yml` is a separate workflow for `v*` tags and
  is not part of `CI result`, see [Cutting a release](#cutting-a-release).
- `.github/workflows/scorecard.yml` runs the OpenSSF Scorecard weekly and on
  pushes to `main` and uploads its SARIF result to code scanning. It never
  runs on pull requests and is not part of `CI result`.
- Dependabot opens one grouped pull request a week for action pin updates,
  only for releases at least 7 days old (`.github/dependabot.yml`). It covers
  GitHub Actions only. Its `conda` ecosystem does not update lock files, so it
  cannot move `pixi.lock`, and it has no ecosystem for the ESP-IDF component
  manifests or `tools/idf-dependencies.lock` (checked against the
  [supported ecosystems](https://docs.github.com/en/code-security/dependabot/ecosystems-supported-by-dependabot/supported-ecosystems-and-repositories)
  on 2026-11-21). The IDF Python lock is resolved against the SDK's
  constraints file by `idf-python-lock`, so a single package bump from its
  `pip` ecosystem would leave that file. Those pins move by hand after a check
  of the latest stable release, as
  [Dependency selection](../../AGENTS.md#dependency-selection) asks.

CI proves compilation and host logic only. It never flashes a board, and board
runs stay manual and dated in each bench record. Every action is pinned to a
full commit SHA. Check the latest stable release before changing a pin.

CodeRabbit skips a pull request with more than 100 files. `.coderabbit.yaml`
leaves copied and generated files, fixtures and tests out of its review. The
gate covers those. Use only patterns that start with `!`, any other pattern
turns the list into an allowlist.

#### Required checks

Make only `CI result` required for `main`. In Settings, Rules, Rulesets, open
or create the `main` branch ruleset, enable Require status checks to pass, add
`CI result` with the source set to GitHub Actions, and save.

`CI result` needs every other job, so jobs and board matrix entries can be
added or renamed without a ruleset change. A new job must be added to its
`needs` list, or its failure will not block a merge. A job that gains an `if:`
must also be added to `ALLOWED_SKIPS`, or its skip blocks the merge. Keep the
job name `CI result` stable. If a merge queue is enabled later, add a
`merge_group` trigger to the workflow at the same time.

| Changed area | Additional Pixi tasks |
| --- | --- |
| Writer, codec, footer or schema | `parquet-test --sanitize`, `reader-test`, `waveshare-contract-test --sanitize` |
| Host compactor or DR 0002 measurements | `compact-test --sanitize`, `compact measure` on a local tree |
| Plantower, LTR553 or MAX17048 | `pms-frame-test`, `pms-wake-test`, `ltr553-test`, `max17048-test` |
| Battery health or logger power hooks | `battery-health-test`, `logger-power-test`, `waveshare-contract-test --sanitize` |
| Read only Python client | `client-test`, `ble-sync-test` |
| Disconnects, LAN rings or BLE policy | `disconnect-test`, `frame-ring-test`, `ble-policy-test`, `ble-advert-test`, `ble-sync-test`, `lan-concurrency-bench` |
| Settings, time or location | `config-test`, `network-time-test`, `location-test`, `logger-provision-test` |
| Logs and persistence | `debug-log-test`, `disconnect-test`, `logger-export-test` |
| Logger queues and lifecycle | `logger-build-test`, `logger-work-queue-test`, `logger-watchdog-test`, `logger-codec-store-test`, `logger-encoding-test`, `logger-rotation-test`, `logger-slot-names-test`, `logger-run-test`, `logger-footer-test`, `logger-directory-test`, `logger-archive-reset-test` |
| Storage governor, CRC cache or DMA buffer | `storage-governor-test`, `crc-cache-test`, `sd-transfer-buffer-test` |
| An e-paper driver or `epaper_ui/frame_stream.h` | `epd-bus-test`, `epaper-ui-test`, both e-paper board builds |
| Backup tooling | `backup-test` with offline fake esptool |
| `chip`, `flash-id`, `mac` or `efuse` wrappers | `esp-read-test` with a fake python |
| App signing or the tracked secrets guard | `release-sign-test`, `secrets-check-test` |
| Release workflow | `release-workflow-test`, then `actionlint` and `zizmor` as in CI |
| IDF Python lock or `tools/idf-env.sh` | `idf-python-lock-test`, `idf-setup`, `idf-python-check`, all three board builds |
| CMake helpers, compile flags or `sdkconfig` defaults | `repro-paths-check`, `compile-dialect-test` |
| Diagnostic or PSRAM configuration | `waveshare-build diagnostic`, `waveshare-psram-build` |

Task definitions in `pixi.toml` own exact commands and sanitizer defaults. The
archive, transport, settings, logger and geometry host fixtures compile actual
implementation code against platform fakes. `logger-directory-test` includes
FatFs mount-root handling through `stat`, since `mkdir` at the mounted root can
return `EINVAL`. `sd-transfer-buffer-test` reuses the 4 KiB internal DMA buffer
under simulated DMA heap pressure and checks the once only unavailable report
and its lifetime. It mounts nothing. That a card inserted after radios start
mounts with the kept buffer stays board qualification.

The LAN task owns non-blocking socket IO. The storage worker services samples
between bounded ring/credit waits and consumes copied requests serially.
`logger-work-queue-test` covers queue-before-wakeup, sample priority and
saturation. None of these host gates proves throughput, radio coexistence,
physical persistence or power-cut durability. Use the
[LAN qualification procedure](lan-performance.md) and dated board evidence
before making those claims. Shared mount assertions enforce the
[descriptor budget](../../firmware/common/src/archive_files.h). Shared SDK
defaults enable fast seek and board target checks enforce radio settings. Do not carry old generated sdkconfig values into a new target.

## Local provisioning and client boundaries

The shared [sync protocol](ble-sync-protocol.md) retains its UUIDs/opcodes and
512-byte BLE frame cap. STATUS/LIVE JSON allows 480 bytes. Clients request MTU
517 where possible; MTU 483 carries a maximum snapshot in one notification.
Notifications exceeding negotiated MTU − 3 are omitted after the complete value
is cached; use characteristic long reads for complete snapshots.
LIVE `t`/`rh` are ambient only and CoreS3 sends IMU temperature as `imu_t`. A board
without an RTC hook has no retained clock anchor; UTC stays null after boot until
automatic host SET_TIME or successful Wi-Fi SNTP. Until then no row is stored (decision record 0005).

Physical UART owner commands (`owner-pin`, `wifi-profile`, `config-hex`) bypass
DebugLog for secret-bearing replies. Use `pixi run owner-pin` and
`pixi run provision-usb` with explicitly checked ports; host tools must keep
credential profiles in memory and exclude them from captures and artifacts.
`config-hex`, `erase-archive` and `factory-reset` take the device PIN (#171).
`provision_usb.py` and `parquet_device.py` read it from `OS_DEVICE_PIN` or a
hidden prompt, never from argv, and never print it. `provision-usb` needs a
source image built with `CONFIG_OS_LOGGER_SERIAL_WIFI_PROFILE=y`, which no
shipped image sets.
They add no radio opcode or secret CONFIG JSON field. The real SET_CONFIG
validator/actions remain the single provisioning implementation.

## Local time and deployment location

The [time/location contract](time-and-location.md) describes default DHCP/router,
configured local and permitted public NTP order, offline RTC/host anchoring and
explicit mobile H3 provisioning. Use `pixi run network-time-test`, `location-test`,
`config-test` and `control-sync-test` for these changes, plus both schema reader
gates and affected board builds for logger location changes. These sanitizer
fixtures compile the pinned embedded-h3-location library, its official H3
core and real service/settings code. Existing
generated sdkconfig values override defaults: regenerate or explicitly update
`CONFIG_LWIP_SNTP_MAX_SERVERS=3` and
`CONFIG_LWIP_DHCP_GET_NTP_SRV=y` in disposable build configurations when moving
from the earlier native image. Also regenerate the logger configuration to select
`CONFIG_ESP32S3_UNIVERSAL_MAC_ADDRESSES_TWO=y`; the target checker rejects FOUR.
Do not modify owner NVS or physical flash for a
build configuration update.

Source and host checks do not establish router option-42 behavior on a specific
network, NTP accuracy/authenticity, physical radio coexistence, phone permission
or location behavior, SD timing or power-cut durability. The later CoreS3
native run observed successful network UTC and a short USB file readback;
router/local/public transitions and location provisioning remain unqualified.
Finalized owner archives and old schemas were
not rewritten.

## Local app signing

The app signing key lives only on the owner machine, in `secrets/` at the
repository root. It is never a GitHub secret and CI never sees it. `secrets/`
is ignored by git, and `pixi run lint` runs `tools/check_secrets.py`. It reads
the staged blobs, the working tree copy of each tracked file that differs from
the index, and every untracked file that no ignore rule covers. It fails when
any of them is under `secrets/`, in any letter case, holds a PEM, PGP or PuTTY
private key header, is a raw DER private key under any name (PKCS#1, SEC1,
PKCS#8 or PKCS#12), or has a key store name such as `.p12`, `.pfx`, `.jks`,
`.ppk`, `.gpg`, `.kbx` or `.keytab`. Ignored files are never read. `pixi run
secrets-check` runs the same check alone.

Firmware does not check app signatures yet. Turning that on is #40, and it
waits on an owner-approved bootloader reflash. Until then a signed image boots
exactly like an unsigned one. A signature proves origin only to someone who
holds the owner public key and trusts that it is the owner's. `release-sign`
writes that key next to the signed images, and the owner uploads it with each
release (see [Cutting a release](#cutting-a-release)). No owner public key is
published or pinned in this repository yet, so today only the owner can check
a release signature. Pinning its SHA-256 here once is an owner step.

ESP32-S3 Secure Boot v2 verifies RSA-3072 signatures only, so that is the one
scheme the task accepts.

### One-time owner setup

Run these from the repository root.

1. Create the directory, readable only by you.

   ```sh
   mkdir -m 700 secrets
   ```

2. Generate the key with the pinned espsecure. It writes the file readable by
   everyone, so restrict it right away.

   ```sh
   pixi run espsecure generate-signing-key --version 2 --scheme rsa3072 secrets/app_signing_key.pem
   chmod 600 secrets/app_signing_key.pem
   ```

3. Write `secrets/.env`. The key path is relative to `secrets/`.

   ```sh
   printf 'OS_APP_SIGNING_KEY=app_signing_key.pem\nOS_APP_SIGNING_SCHEME=rsa3072\n' > secrets/.env
   chmod 600 secrets/.env
   ```

   | Variable | Meaning |
   | --- | --- |
   | `OS_APP_SIGNING_KEY` | Required. File name of the PEM private key inside `secrets/` |
   | `OS_APP_SIGNING_SCHEME` | Optional. `rsa3072`, the default and the only accepted value |

   The file takes `NAME=VALUE` lines, an optional `export` prefix, `#`
   comments and optional quotes. Nothing else is read from it.

4. Back up `secrets/app_signing_key.pem` offline, for example on two encrypted
   USB drives kept in different places. Once #40 enables signed app checks, a
   device only takes an OTA image signed by this key. Losing the key then means
   every deployed device needs a USB reflash to take an update. Never copy the
   key into the repository, a cloud drive or a chat.

### Sign a release

Build the board images as usual, then sign the app `.bin` files into a
directory outside `secrets/`.

```sh
pixi run release-sign --out exports/signed \
  firmware/esp-idf-waveshare-sim7670g/build/logger/opensensor_waveshare.bin
```

For each input it runs `espsecure sign-data --version 2` to
`<out>/<name>.signed.bin`, then `espsecure verify-signature --version 2` on the
result. It writes the public half of the key as
`<out>/app_signing_public_key.pem` and checks every signed image against that
file alone too. It then writes `<out>/SHA256SUMS` in `sha256sum` format, which
lists the signed images and the public key, and prints the public key's
SHA-256. The public key holds no secret. It refuses to run when

- `secrets/.env` is missing or does not set `OS_APP_SIGNING_KEY`
- git tracks any path under `secrets/`
- `secrets/`, `secrets/.env` or the key is open to group or other
- the key is outside `secrets/`, password protected or not an RSA-3072 key
- the output directory or an input is inside `secrets/`
- an output, the public key or `SHA256SUMS` would replace one of the
  inputs, or is already a symlink
- the key or `secrets/.env` cannot be read, or `.env` is not UTF-8

It never prints the key, the `.env` values or any file contents. It names the
key only as `secrets/<name>`. `release-sign-test` and `secrets-check-test`
use throwaway keys in a temp dir and never touch `secrets/`.

## Cutting a release

`.github/workflows/release.yml` runs when a `v*` tag is pushed. It builds the
telemetry app of every board, CoreS3 `bringup` and the Waveshare V2,
CrowPanel and ePaper-3.97 `logger`, with the same pinned SDK and build tasks as
CI, with no cache. Each build sets `SOURCE_DATE_EPOCH` to the commit time,
the same as the CI `repro-paths` check, so the build date and time in the app
description come from the commit. Its IDF venv comes from the same hashed lock, and
`idf-python-check` runs after each build.

The tag must be Semantic Versioning, `vMAJOR.MINOR.PATCH` with an optional
pre-release such as `v1.2.0` or `v0.0.1-rc.1`, MAJOR, MINOR and PATCH below
10^9 and no build metadata. It must not end like a `git describe` suffix
(`-3-gabc1234`) or `-dirty`. The LAN OTA version rule reads such an ending as
commits after a shorter tag or drops it, see
[LAN OTA](ble-sync-protocol.md#lan-ota). Both the build and the release job
refuse any other tag before they build or upload. `release-workflow-test` runs
the workflow's own check line in bash against good and bad tags, and the OTA
host test parses the same good tags.
A tag with a pre-release part, such as `v0.0.1-rc.1`, gives a draft marked as a
pre-release, so GitHub never shows it as the latest release.

`pixi run release-identity` then fails the board leg unless the app image
names the tag as its app version (not `-dirty`), its project name matches the
build, its ESP-IDF version is the pinned one in `tools/idf-dependencies.lock`,
its ELF SHA-256 matches the built ELF, and it holds the board's `kFirmware`
from `telemetry_contract.h` and no other firmware identity. The identity goes
into `<asset>.identity.json` and the job summary. The release job checks
again that every identity file names the tag and lists each board's
`kFirmware` and ESP-IDF version in the release notes. The tag and `kFirmware`
are separate. The tag names the release, and `kFirmware` is the identity the
board reports in LIVE, its BLE info and its Parquet footers.

It then creates a **draft** release that holds the unsigned
app images, one first flash image per board with its `.sha256`, one SPDX SBOM
and one identity file per image, `SHA256SUMS` and a
build provenance attestation for every file in `SHA256SUMS`. Assets are named
`<app>-<variant>-<tag>`, `opensensor_cores3-bringup-<tag>.bin`,
`opensensor_waveshare-logger-<tag>.bin`, `opensensor_crowpanel-logger-<tag>.bin`
and `opensensor_epaper397-logger-<tag>.bin`. CI never
holds the signing key and never publishes. A manual run from the Actions tab
on any branch is a dry run. Its identity check expects the `git describe`
output of the commit in place of a tag. It builds and uploads the same files as the
`release-files` artifact and creates no release. A re-run for a tag that
already has a release, draft or published, fails before it attests or uploads
anything. `release-workflow-test` in the host gate pins these rules.

Each app `.bin` serves an OTA update or an app only flash of a board that
already runs this firmware. It has no bootloader or partition table, so it
cannot start a factory board. For that, each board leg also runs
`pixi run first-flash-image make` on the same build output. It writes
`<app>-<variant>-<tag>.first-flash.hex`, an Intel HEX file with the bootloader,
partition table, blank otadata and the same app, and its `.sha256`. The file is
for factory boards only, and [First flash](first-flash.md) explains its layout,
its checks and the one command that writes it. No board has a bench record for
that path yet. `release-sign` takes the `.bin` files only, so the app inside a
first flash image is unsigned.

Run these from the repository root, with `v1.2.0` standing for the new tag.

1. Check that CI passed on the `main` commit. The command prints `success`
   only when every job, `CI result` included, passed. Then tag the commit and
   push the tag.

   ```sh
   gh run list --workflow ci.yml --commit <main-commit> --event push \
     --json conclusion --jq '.[0].conclusion'
   git tag -a v1.2.0 -m v1.2.0 <main-commit>
   git push origin v1.2.0
   ```

2. Wait for the Release workflow to finish and the draft to appear. The run
   can take a few seconds to show up after the push, so the loop looks for it
   every 10 seconds and gives up after 30 tries, about 5 minutes, also when
   `gh` keeps failing. It does not sleep after the last try.
   `--exit-status` makes the watch fail when the run fails. The run is also on
   the repository Actions page under Release.

   ```sh
   run_id=""
   for try in $(seq 30); do
     run_id="$(gh run list --workflow release.yml --branch v1.2.0 --event push \
       --limit 1 --json databaseId --jq '.[0].databaseId // empty')" || run_id=""
     [ -n "$run_id" ] && break
     if [ "$try" -lt 30 ]; then sleep 10; fi
   done
   if [ -n "$run_id" ]; then
     gh run watch "$run_id" --exit-status
   else
     echo "no Release run for v1.2.0 after 5 minutes" >&2
     false
   fi
   ```

3. Download the draft and check it against `SHA256SUMS`. Then check the
   attestation of every image, first flash image, SBOM and identity file, tied to `release.yml`
   so an attestation from any other workflow in the repository does not pass.
   Then compare each board's `kFirmware` in the release notes with the
   identity this release should ship.

   ```sh
   gh release download v1.2.0 --dir exports/release-v1.2.0/unsigned
   (cd exports/release-v1.2.0/unsigned && pixi run sha256sum -c SHA256SUMS)
   for f in exports/release-v1.2.0/unsigned/*.bin exports/release-v1.2.0/unsigned/*.hex \
     exports/release-v1.2.0/unsigned/*.spdx.json \
     exports/release-v1.2.0/unsigned/*.identity.json; do
     gh attestation verify "$f" --repo walkthru-earth/opensensor-space-firmware \
       --signer-workflow walkthru-earth/opensensor-space-firmware/.github/workflows/release.yml
   done
   ```

4. Sign the app images with the local key, see [Local app signing](#local-app-signing).
   Skip this step and the next one for a release that the owner does not sign. The
   draft is then complete with its own `SHA256SUMS`.

   ```sh
   pixi run release-sign --out exports/release-v1.2.0/signed exports/release-v1.2.0/unsigned/*.bin
   ```

5. Join both checksum lists into one `SHA256SUMS`, then upload it with the
   signed images and the public key. It replaces the draft `SHA256SUMS`.

   ```sh
   cat exports/release-v1.2.0/unsigned/SHA256SUMS exports/release-v1.2.0/signed/SHA256SUMS \
     | LC_ALL=C sort -k 2 > exports/release-v1.2.0/SHA256SUMS
   gh release upload v1.2.0 --clobber \
     exports/release-v1.2.0/signed/*.signed.bin \
     exports/release-v1.2.0/signed/app_signing_public_key.pem \
     exports/release-v1.2.0/SHA256SUMS
   ```

6. Put the text for people above the table of the draft. It is in
   [release-notes.md](release-notes.md), written from what
   [next-release.md](next-release.md) collected. Do this **once**, on the day the page goes
   out, from an up to date `main`, after the last open place is filled in there. A
   second run would put the whole text in twice. For a later correction edit
   `notes.md` and run only the last command again.

   Check each sentence against this release first. The first command must print
   nothing, since each line it prints still has an open place. The `sed` leaves out
   the title and the note under it.

   ```sh
   sed -n '/^This is the/,$p' docs/shared/release-notes.md | grep -n OPEN
   gh release view v1.2.0 --json body --jq .body > exports/release-v1.2.0/table.md
   { sed -n '/^This is the/,$p' docs/shared/release-notes.md; echo; cat exports/release-v1.2.0/table.md; } \
     > exports/release-v1.2.0/notes.md
   gh release edit v1.2.0 --notes-file exports/release-v1.2.0/notes.md
   ```

7. Review the draft on GitHub, then publish it. A published release and its tag
   cannot be changed later, only its title and text can.

   ```sh
   gh release edit v1.2.0 --draft=false
   ```

The attestation covers the unsigned images, first flash images, SBOMs and
identity files as CI
built them. The signed images are those bytes plus the owner signature block,
and the owner key is their proof of origin. The joined `SHA256SUMS` and the public key are
uploaded by the owner, so the attestation does not cover them. A reader checks
a signed image with the public key from the release.

```sh
pixi run espsecure verify-signature --version 2 \
  --keyfile app_signing_public_key.pem opensensor_waveshare-logger-v1.2.0.signed.bin
```

That proves the image matches the key uploaded with it, not that the key is
the owner's, until the owner pins its SHA-256 in this document. Until #40 the
firmware does not check that signature.

## Owner maintenance

Physical serial `parquet erase-archive <pin>` (the `CONFIRM` word until #171)
removes only `/sd/output` and historical `/sd/parquet`, including partials and
quarantine. It closes archive/partial handles, discards the RAM batch, pauses
acquisition, rejects further archive requests and remains paused until reboot,
even after a deletion error. It never formats the card or deletes unrelated
card content. Use only for an explicitly requested destructive reset. The
`PARQUET ERASE_ARCHIVE` response reports success and deletion counts; a host
fixture does not prove physical FAT durability. Run it as
`OS_DEVICE_PIN=<dev pin> pixi run python tools/parquet_device.py command --port <port> 'parquet erase-archive'`,
or leave the variable unset to type the PIN at a hidden prompt.

Physical serial `parquet factory-reset <pin>` (#170) erases every setting and
secret, gives a new Thing id and `device_id`, keeps the archive and reboots,
see [factory reset](security-hardening.md#factory-reset). Send it the same
way with `'parquet factory-reset'`.
