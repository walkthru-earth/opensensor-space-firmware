<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

# Waveshare ePaper-3.97, SEN63C and speaker wall device

A slim wall-hung housing for the Waveshare ESP32-S3-ePaper-3.97 with a
Sensirion SEN63C and a small speaker in a chin module below the display. It
hangs on two wall screws through two keyhole slots and lifts off with no
tools. The design and every call are in [DESIGN.md](DESIGN.md), the latest
build numbers in [report.md](report.md), and `params.py` holds every number.
The board measurements are in
[hardware/parts/boards/waveshare-epaper-397.md](../../parts/boards/waveshare-epaper-397.md)
and the sensor rules in
[hardware/parts/sensors/sen63c.md](../../parts/sensors/sen63c.md).

This set is CadQuery. The desk stand in `../waveshare-epaper-397-sen63c/`
is build123d and stays separate.

## Files

| File | What it does |
| --- | --- |
| `params.py` | Every number, tagged SPEC, call or ASSUMED |
| `parts.py` | Shell, back plate, push rods, rocker boot and USB plug, each with a `*_print()` pose |
| `chin.py` | Chin module, sensor cover and speaker plug |
| `build.py` | Builds, checks and exports. PNG renders with `--render` |
| `SPEC-v1.md` | The build spec the first round was modelled from |
| `report.md` | Latest build numbers, overhang findings and what is left |
| `AGENTS.md` | Notes for an agent picking this design up |

## How to run

Run from this folder.

```
uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py
```

It builds every part, prints the checks and writes STEP and STL to
`artifacts/enclosures/waveshare-epaper-397-sen63c-wall/`, which git ignores.
Add `--render` for the PNGs. Renders need the pixi `cad` environment
(`pixi install -e cad`), and the build starts the cad server when it is down
and stops it after. The build stops when cadquery is not 2.8.0, when a fit or
pair check cannot be computed, or when a render fails.

The fit check reads the board and sensor vendor STEP files from the desk
stand's ignored vendor folder, or from `OPENSENSOR_VENDOR_DIR`. Where to get
them and their hashes are in the desk stand
[README](../waveshare-epaper-397-sen63c/README.md#vendor-files). Never copy
them into git.

Slicing for the Bambu Lab A1 is in
`.claude/skills/hardware-design/print-and-slice.md`.

## Change log

- 2026-12-08, first CadQuery model of eight parts. Not printed yet.
- 2026-12-08, review fixes. The keyhole slots run up from the head hole, the
  push rod collars drop in through the chin roof, and a speaker plug closes
  the speaker loading tunnel. Shell, chin and the new speaker plug change.
- 2026-12-08, speaker seal check added to the test plate.
- 2026-12-17, build tooling only. cadquery 2.8.0 and Python 3.13 pinned,
  renders opt in with `--render`, NaN checks fail the build, finer STL, and
  the push rods export upright as the plate prints them. No part geometry
  changed, nothing needs a reprint.
