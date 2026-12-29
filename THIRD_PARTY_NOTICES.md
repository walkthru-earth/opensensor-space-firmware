# Third-party notices

This repository and the firmware images built from it contain work by
[Walkthru.Earth](https://walkthru.earth) and work by third parties.

The [CC BY 4.0 license](LICENSE) covers only original Walkthru.Earth work. It
does not relicense any third-party component listed here. Each component keeps
its own license, copyright headers and NOTICE files, and those terms apply when
you copy the source or ship a binary that contains it.

If you distribute a firmware image (`.bin`, `.elf` or a merged flash image) built
from this repository, ship this file together with the license texts referenced
below, and keep the visible Walkthru.Earth credit described in the
[README](README.md#license-and-attribution).

The firmware inventory below was taken from the ESP32-S3 linker maps of the
`esp-idf-cores3` and `esp-idf-waveshare-sim7670g` builds against the pinned
ESP-IDF in [`tools/idf-dependencies.lock`](tools/idf-dependencies.lock)
(ESP-IDF v6.1.1, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`), and each
license was checked against the license files, SPDX headers and `sbom.yml`
manifests in that source tree. Only ESP32-S3 is hardware verified.

## 1. Third-party code vendored in this repository

| Component | Path | Version | License | Copyright |
| :--- | :--- | :--- | :--- | :--- |
| LZ4 library | [`firmware/common/vendor/lz4`](firmware/common/vendor/lz4) | 1.11.0 | BSD-2-Clause, see [`LICENSE`](firmware/common/vendor/lz4/LICENSE) | Copyright (c) Yann Collet (source headers), Copyright (c) 2011-2020, Yann Collet (`LICENSE`) |
| esp-nimble host patch | [`firmware/common/vendor/esp-nimble`](firmware/common/vendor/esp-nimble) | backport of esp-nimble `d7061976e9` and `79316193f9` onto `544bb66` | Apache-2.0, see [`LICENSE`](firmware/common/vendor/esp-nimble/LICENSE) and [`NOTICE`](firmware/common/vendor/esp-nimble/NOTICE) | Copyright 2015-2022 The Apache Software Foundation, modifications Copyright 2017-2022 Espressif Systems (Shanghai) CO., LTD. |
| Inter typeface | [`firmware/common/epaper_ui/vendor/inter`](firmware/common/epaper_ui/vendor/inter) | 4.1, baked into glyph bitmaps in `fonts_compact_gen.cpp` and `fonts_large_gen.cpp` | SIL OFL 1.1, see [`OFL.txt`](firmware/common/epaper_ui/vendor/inter/OFL.txt) | Copyright (c) 2016 The Inter Project Authors |
| Cairo typeface | [`firmware/common/text/vendor/cairo`](firmware/common/text/vendor/cairo) | 3.130, baked into glyph bitmaps in `os_arabic_fonts_s_gen.cpp` and `os_arabic_fonts_l_gen.cpp` | SIL OFL 1.1, see [`OFL.txt`](firmware/common/text/vendor/cairo/OFL.txt) | Copyright 2009 The Cairo Project Authors |
| Microsoft RSA and ECC Root Certificate Authority 2017 | [`firmware/common/upload/ca/upload_extra_roots.pem`](firmware/common/upload/ca/upload_extra_roots.pem) | copied unchanged from ESP-IDF 6.1.1 `cacrt_all.pem`, Mozilla data of 2026-02-11 | MPL-2.0, as the Mozilla root store data | Public root certificates of Microsoft Corporation |

Notes

- Only the LZ4 `lib/` sources (`lz4.c`, `lz4.h`) are vendored, and those are
  BSD-2-Clause. Other parts of the upstream LZ4 repository, such as the
  command-line programs, use different licenses and are not included here. See
  [`firmware/common/vendor/lz4/README.md`](firmware/common/vendor/lz4/README.md)
  for the pinned source and hashes.
- The esp-nimble patch changes one NimBLE host file, `ble_hs_hci.c`, at
  build time. The build compiles a patched copy in place of the SDK file, and
  the patched code stays Apache-2.0. See
  [`firmware/common/vendor/esp-nimble/README.md`](firmware/common/vendor/esp-nimble/README.md)
  for the pinned hashes and the upstream commits.
- Every e-paper image, the CrowPanel and the ePaper-3.97 today, carries
  bitmaps rendered from Inter, not the font file. The OFL lets a font be
  embedded in a product, and the bitmaps stay under the OFL. See
  [`firmware/common/epaper_ui/vendor/inter/README.md`](firmware/common/epaper_ui/vendor/inter/README.md)
  for the release and hash.
- The shared text component carries Arabic bitmaps rendered from Cairo, not
  the font file, and only an image that links it carries them, the CrowPanel
  and the ePaper-3.97 today. They stay under the OFL. See
  [`firmware/common/text/vendor/cairo/README.md`](firmware/common/text/vendor/cairo/README.md)
  for the release, upstream commits and hash.

## 2. Algorithms reused without copied code

| Item | Where | Terms |
| :--- | :--- | :--- |
| Howard Hinnant `days_from_civil` date algorithm | [`firmware/common/src/utc_clock.h`](firmware/common/src/utc_clock.h) | Public domain, per the author ("Consider these donated to the public domain", [chrono-Compatible Low-Level Date Algorithms](https://howardhinnant.github.io/date_algorithms.html)) |

## 3. ESP-IDF v6.1.1 framework linked into the firmware

ESP-IDF is Copyright Espressif Systems (Shanghai) CO LTD and is licensed under
Apache-2.0 unless a component states otherwise. Espressif components used by the
firmware (drivers, HAL, `esp_system`, `esp_wifi`, `esp_netif`, `nvs_flash`,
`spi_flash`, `vfs`, `esp_pm`, `esp_psram`, `sdmmc`, `bt`, the bootloader and
others) are Apache-2.0. The upstream projects bundled inside ESP-IDF that end up
in the linked image are listed below.

| Component | ESP-IDF path | Version | License | Copyright |
| :--- | :--- | :--- | :--- | :--- |
| ESP-IDF | `/` | 6.1.1 | Apache-2.0 | Copyright Espressif Systems (Shanghai) CO LTD |
| Apache Mynewt NimBLE (BLE host) | `components/bt/host/nimble/nimble` | 1.6.0 | Apache-2.0, with `NOTICE` | Copyright 2015-2022 The Apache Software Foundation, modifications Copyright 2017-2022 Espressif Systems (Shanghai) CO., LTD. |
| TinyCrypt (used by NimBLE security manager) | `components/bt/common/tinycrypt` | Espressif fork | BSD-3-Clause, ECC files BSD-2-Clause | Copyright (c) 2017 Intel Corporation, ECC code Copyright (c) 2014 Kenneth MacKay, Espressif changes Apache-2.0 |
| lwIP TCP/IP stack | `components/lwip/lwip` | 2.2.0 | BSD-3-Clause | Copyright (c) 2001, 2002 Swedish Institute of Computer Science and lwIP contributors |
| Mbed TLS and TF-PSA-Crypto | `components/mbedtls/mbedtls` | 4.1.1, with TF-PSA-Crypto 1.1.1 | Apache-2.0 OR GPL-2.0-or-later, used here under Apache-2.0 | Copyright The Mbed TLS Contributors |
| Mozilla CA certificate data (common CA bundle) | `components/mbedtls/esp_crt_bundle` | `cacrt_all.pem` of 2026-02-11, filtered by `cmn_crt_authorities.csv` | MPL-2.0 | Mozilla root store data as extracted by curl's mk-ca-bundle |
| FreeRTOS kernel | `components/freertos/FreeRTOS-Kernel` | 10.5.1 | MIT, Espressif SMP additions Apache-2.0 | Copyright (C) 2021 Amazon.com, Inc. or its affiliates |
| FatFs | `components/fatfs/src` | R0.16 | FatFs license (1-clause BSD style) | Copyright (C) 2025 ChaN |
| wpa_supplicant | `components/wpa_supplicant` | 2.10 | BSD-3-Clause | Copyright (c) 2002-2022 Jouni Malinen and contributors |
| TLSF allocator | `components/heap/tlsf` | Espressif fork | BSD-3-Clause | Copyright (c) 2006-2016 Matthew Conte |
| Wi-Fi, PHY, coexistence and BLE controller libraries (binary) | `components/esp_wifi/lib`, `components/esp_phy/lib`, `components/esp_coex/lib`, `components/bt/controller/lib_esp32c3_family` | ESP-IDF 6.1.1 | Apache-2.0 | Copyright Espressif Systems (Shanghai) CO LTD |

## 4. Toolchain runtime libraries linked into the firmware

ESP-IDF v6.1.1 builds this firmware with picolibc (`CONFIG_LIBC_PICOLIBC=y`), not
newlib. The libraries below come from the Espressif `xtensa-esp-elf` GCC 15.2.0
toolchain. Their license texts ship with the toolchain under
`xtensa-esp-elf/share/licenses/`.

| Component | Version | License | Copyright |
| :--- | :--- | :--- | :--- |
| picolibc C library | 1.8.10 | BSD-3-Clause and other permissive licenses inherited from newlib, see `share/licenses/picolibc/COPYING.picolibc` | Copyright 2019 Keith Packard, The Newlib Project and others |
| GCC runtime (`libgcc`) and C++ library (`libstdc++`) | GCC 15.2.0 | GPL-3.0-or-later WITH GCC-exception-3.1 | Copyright Free Software Foundation, Inc. |

The GCC Runtime Library Exception allows these libraries to be linked into
firmware under any license.

## 5. Managed components from the ESP Component Registry and GitHub

Versions are pinned in each board's `dependencies.lock` and component
`idf_component.yml` and track the latest stable releases. They describe builds
from current source. Older images may contain earlier versions of the same
components, which carry the same licenses and copyright notices.

| Component | Version | Used by | License | Copyright |
| :--- | :--- | :--- | :--- | :--- |
| `espressif/mdns` | 1.16.0 | CoreS3, Waveshare SIM7670G, CrowPanel ePaper 4.2, Waveshare ePaper-3.97 | Apache-2.0 | Copyright Espressif Systems (Shanghai) CO LTD |
| `espressif/led_strip` | 3.1.1 | Waveshare SIM7670G | Apache-2.0 | Copyright Espressif Systems (Shanghai) CO LTD |
| `m5stack/m5unified` | 0.3.1 | CoreS3 | MIT | Copyright (c) 2021 M5Stack |
| `m5stack/m5gfx` | 0.3.1 | CoreS3 | MIT, with bundled third-party parts listed below | Copyright (c) 2021 M5Stack |
| `walkthru-earth/embedded-h3-location` (git, tag `v2.1.0`, commit `6adb86d026d369fb1808ca7b0bff53d7528589fe`) | 2.1.0 | CoreS3, Waveshare SIM7670G, CrowPanel ePaper 4.2, Waveshare ePaper-3.97 | CC-BY-4.0 AND Apache-2.0, see its `LICENSE` and `NOTICE` | Copyright (c) 2025-2026 Walkthru.Earth |
| `walkthru-earth/embedded-sensor-codecs` (git, tag `v1.2.0`, commit `4085ff512c95a23eb98ba88a4b357f9f9a05278e`) | 1.2.0 | CoreS3, Waveshare SIM7670G, CrowPanel ePaper 4.2, Waveshare ePaper-3.97 | CC-BY-4.0, see its `LICENSE` and `NOTICE` | Copyright (c) 2026 Walkthru.Earth |
| Uber H3, vendored unmodified inside `embedded-h3-location` under `vendor/h3` (tag `v4.6.0`, commit `33ec62807261311a26eb59f8a1c95163c988efff`) | 4.6.0 | CoreS3, Waveshare SIM7670G, CrowPanel ePaper 4.2, Waveshare ePaper-3.97 | Apache-2.0, see `vendor/h3/LICENSE` and `vendor/h3/NOTICE` in that library | Copyright 2017-2021 Uber Technologies, Inc. |

`embedded-h3-location` is fetched from GitHub by the component manager, not
the ESP Component Registry. `firmware/common/location/idf_component.yml` pins
the tag and each board `dependencies.lock` records the commit. The library's
own code is Walkthru.Earth CC-BY-4.0 and its vendored H3 stays Apache-2.0. The
library checks every H3 file against the SHA-256 list in
`vendor/h3/manifest.json` at configure time. The CoreS3 and Waveshare logger
linker maps keep H3 objects (`h3Index`, `faceijk`, `algos`, `linkedGeo`,
`latLng`, `cellsToMultiPoly` and others) and the library's `location.cpp` and
`multipolygon.cpp`. The Waveshare diagnostic image links none of it. The
Apache-2.0 H3 `NOTICE` must accompany any binary that contains H3 code.

`embedded-sensor-codecs` is fetched the same way.
`firmware/common/sensors/idf_component.yml` pins the tag and each board
`dependencies.lock` records the commit. It holds the SEN6x family, SPS30,
LTR-553 and MAX17048 drivers, the Plantower frame parser and warm-up rule,
the sensor module contract, an I2C scan planner and drivers no board
includes yet, all Walkthru.Earth CC-BY-4.0 written from the public
datasheets, with no third-party code. The CoreS3 and both Waveshare SIM7670G
linker maps keep its `pms_frame.cpp` object. The other drivers are header only,
so they compile into the board apps that use them. The CrowPanel and
ePaper-3.97 maps load the library archive and pull no object from it.

M5GFX bundles code and fonts under their own licenses, as listed in its README.
LovyanGFX (BSD-2-Clause FreeBSD, lovyan03), TJpgDec (ChaN), Pngle (MIT,
kikuchan), QRCode (MIT, Richard Moore and Nayuki), result (MIT, Matthew
Rodusek), Adafruit GFX and GLCD fonts (BSD-2-Clause, Adafruit Industries),
TFT_eSPI fonts 2, 4, 6, 7 and 8 (BSD-2-Clause FreeBSD, Bodmer), converted IPA
fonts (IPA Font License), efont (BSD-3-Clause, The Electronic Font Open
Laboratory) and the TomThumb font (BSD-3-Clause). Only the parts the CoreS3
firmware references are linked, but the M5GFX license files should travel with
any CoreS3 image.

## 6. Host tools, not shipped in firmware

The Python and C++ host tools under [`tools/`](tools) run on a developer machine
and are not part of any firmware image. Their dependencies, such as Python,
pyarrow, DuckDB, bleak, pyserial, esptool, CMake, Ninja, clang-tools and
cppcheck, are installed by [Pixi](pixi.toml) from conda-forge and PyPI under
their own licenses and are not redistributed by this repository.
`pixi.toml` holds the allowed version ranges and `pixi.lock` holds the exact
resolved versions. As of 2026-12-17 the workspace requires Pixi 0.87.0 and the
lock resolves Python 3.15.3, pyarrow 26.0.1, NumPy 2.5.5, DuckDB 2.0.1, bleak
3.1.0, pyserial 3.5, esptool 5.7.0, CMake 4.5.1, Ninja 1.13.2, ccache 4.14.4,
clang-tools, clangxx and compiler-rt 23.1.7, cppcheck 2.23.0, jsonschema
4.26.0, rfc3986-validator 0.1.1, PyYAML 6.0.5, cryptography 51.0.1, Pillow
13.0.0, ripgrep 16.0.0, GNU coreutils 9.12, Git 2.56.1, pip 26.3.1 and Node.js
26.15.1. `pixi run upload-catalog` fetches stac-opensensor and the npm packages
of its lock file, such as the AWS SDK for JavaScript, into the user cache. The
opt-in `cad` environment adds text-to-cad `cad` 0.11.30 and uv 0.13.17 from
PyPI. The ESP-IDF Python venv is a separate hashed lock in
[`tools/idf-python`](tools/idf-python), see
[docs/shared/development.md](docs/shared/development.md#idf-python-lock).

The JSON Schemas `template.json`, `profile.json`, `schema.json`,
`registry.json` and `footer.json` in
[`tools/stac_opensensor/v0.1.0`](tools/stac_opensensor/v0.1.0), the registries
[`tools/stac_opensensor/registry/properties.json`](tools/stac_opensensor/registry/properties.json)
and
[`tools/stac_opensensor/registry/scales.json`](tools/stac_opensensor/registry/scales.json),
the example
[`tools/stac_opensensor/footers/m5stack-cores3.json`](tools/stac_opensensor/footers/m5stack-cores3.json)
and the profile text
[`tools/stac_opensensor/PROFILE.md`](tools/stac_opensensor/PROFILE.md) are
copies of [stac-opensensor](https://github.com/walkthru-earth/stac-opensensor)
at commit `a4140af6d04bdbe149dfee002295dde9b6c4754e`. The schemas,
registries and the example are unmodified. In `PROFILE.md` only the relative
links to other files are rewritten, as absolute links at its commit.
[`tools/stac_opensensor_draft/upload-targets.json`](tools/stac_opensensor_draft/upload-targets.json)
is an unmodified copy from an open draft of the same repository, at the commit in
[`tools/contract_copies.json`](tools/contract_copies.json). Copyright (c) 2025-2026 Walkthru.Earth, licensed
[CC-BY-4.0](https://creativecommons.org/licenses/by/4.0/). The host contract
tests use them to validate the board templates, the scales the templates
copy and the `opensensor` Parquet footer each board writes. The files are
not in any firmware image. Parts of the registries are. The generator copies
the registry labels into the column titles and the `who-2021-pm25` and
`who-2021-pm10` scale entries into `opensensor:scales`, and each board image
carries its template as `kTemplateJson`, so these entries ship under the
same license.

The GeoParquet metadata schema
[`tools/geoparquet/v2.0.0/schema.json`](tools/geoparquet/v2.0.0/schema.json)
is an unmodified copy of `format-specs/schema.json` from
[opengeospatial/geoparquet](https://github.com/opengeospatial/geoparquet) at
commit `1edd56fb020a188fcb35fd8babe89c41e241288e` (git blob `99b8312`),
Copyright the GeoParquet contributors, licensed
[Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0). The host tests use
it to validate the `geo` Parquet footer each board writes. It is not in any
firmware image.

The PROJJSON v0.7 schema
[`tools/geoparquet/v2.0.0/projjson.schema.json`](tools/geoparquet/v2.0.0/projjson.schema.json),
which the GeoParquet schema refers to, is an unmodified copy of
`schemas/v0.7/projjson.schema.json` from
[OSGeo/PROJ](https://github.com/OSGeo/PROJ) at commit
`6e2704671063e8a6a1efa8b230f5e5c4c08f8990`, the same bytes as
<https://proj.org/schemas/v0.7/projjson.schema.json> on 2026-12-29. Copyright
Even Rouault and PROJ contributors, 2019-2023, licensed MIT. The host tests use
it so that they need no network. It is not in any firmware image. The license
text from the `COPYING` file of PROJ is

> Permission is hereby granted, free of charge, to any person obtaining a
> copy of this software and associated documentation files (the "Software"),
> to deal in the Software without restriction, including without limitation
> the rights to use, copy, modify, merge, publish, distribute, sublicense,
> and/or sell copies of the Software, and to permit persons to whom the
> Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included
> in all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
> OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
> THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
> FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
> DEALINGS IN THE SOFTWARE.

The four SigV4 test vectors in [`tools/test_upload.cpp`](tools/test_upload.cpp)
(their canonical requests, strings to sign and signatures) are test data from
the AWS signing test suite `tests/aws-signing-test-suite/v4` in
[awslabs/aws-c-auth](https://github.com/awslabs/aws-c-auth), licensed
[Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0). Its NOTICE reads
"AWS C Auth", "Copyright Amazon.com, Inc. or its affiliates. All Rights
Reserved." and "SPDX-License-Identifier: Apache-2.0.". They use the public
`AKIDEXAMPLE` example credentials, which sign nothing real. The host upload
test uses them to check the signer. They are not in any firmware image.
