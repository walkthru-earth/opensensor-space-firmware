<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

# Slice a plate for the Bambu Lab A1, headless

This is the method that worked on 2026-12-08 for the wall device. The agent
slices and hands off. The agent never starts a print.

The older desk stand has its own script,
`hardware/enclosures/waveshare-epaper-397-sen63c/slice.py`. It uses the same
Bambu Studio CLI but differs. It builds presets from `0.16mm Optimal @BBL A1`
and `Generic PLA @BBL A1`, sets infill 15 percent and 6 top layers, lets the
slicer arrange (`--arrange 1`) and slices in one step with no per-object
settings. Use it for simple plates of flat parts. Use this guide when parts
need their own placement, support or brim.

## Tools

The method uses the Bambu Studio CLI and its system profiles. Check what the
machine has before you start. On a Mac the CLI is
`/Applications/BambuStudio.app/Contents/MacOS/BambuStudio` and the system
profiles are in `/Applications/BambuStudio.app/Contents/Resources/profiles/BBL`.
On Linux use the AppImage. Tested on Fedora 45 on 2026-12-31 with
`BambuStudio_ubuntu24.04-v02.09.02.65-20261208142859.AppImage` from
[release 02.09.02.65](https://github.com/bambulab/BambuStudio/releases/tag/v02.09.02.65),
SHA-256 `7a94fed5e851157dd6ec18877a7657dd6d6407284c592736d3144555ed5bc04c`.
Check the hash with `sha256sum <file>.AppImage`, run `chmod +x <file>.AppImage`,
then unpack it with `./<file>.AppImage --appimage-extract`. The CLI is
`squashfs-root/AppRun` and the profiles are in
`squashfs-root/resources/profiles/BBL`. The commands below use the macOS paths
and the name `BambuStudio`, so put your paths there.

On the owner's Mac on 2026-12-08, Bambu Studio 02.09.02.62 was installed and
OrcaSlicer was not (`/Applications/Orca.app` there is an unrelated app). That
is a note about that machine on that date, not a rule.

## 1. Resolve complete presets

```
pixi run -e cad cad orcaslicer complete \
  --profiles "/Applications/BambuStudio.app/Contents/Resources/profiles/BBL" \
  --printer "Bambu Lab A1 0.4 nozzle" --process "0.20mm Standard @BBL A1" \
  --filament "eSUN PLA+ @BBL A1" --out presets
```

The plain `cad` command worked too. For PETG pick the matching PETG HF name
from the `filament` folder in the profiles path.

## 2. Process overrides

The CLI takes no per-key overrides. Write them into `presets/process.json`.

| Key | Value |
| --- | --- |
| wall_loops | 3 |
| top_shell_layers / bottom_shell_layers | 5 / 4 |
| sparse_infill_density / sparse_infill_pattern | 20% / gyroid |
| brim_type | auto_brim |
| enable_support | 0 (global) |
| support_type / support_threshold_angle | tree(auto) / 30 |
| bridge_no_support | 1 |
| curr_bed_type | "Textured PEI Plate" |

Without `curr_bed_type` the CLI picked Cool Plate.

## 3. Scan overhangs first

Before trusting the slicer, scan each print-pose STL with trimesh. Take faces
with normal z below -0.71 and z above 0.3, group them into connected regions,
and list area, size and height. This tells you what needs support or a bridge.

## 4. Place the parts yourself

`--arrange 1` rotated a part 45 degrees and pushed one to a second plate.
Translate each print-pose STL to its plate position with trimesh, then run
with `--arrange 0 --orient 0`. Positions are kept. Stand thin rods upright,
not lying round on a line contact.

## 5. Export an unsliced project

```
BambuStudio --load-settings "presets/printer.json;presets/process.json" \
  --load-filaments presets/filament-1.json --arrange 0 --orient 0 \
  --outputdir "$PWD/out" --export-3mf name.3mf <stls...>
```

- `--export-3mf` takes a bare file name. A full path fails with "Unable to
  open the file".
- The CLI writes a stray `result.json` into the current directory. Delete it
  if it lands in the repo.

## 6. Per-object settings

Unzip the project, edit `Metadata/model_settings.config`, rezip. Under each
`<object>`, after its name and extruder lines, add
`<metadata key="enable_support" value="1"/>` or
`<metadata key="brim_type" value="outer_only"/>` with a `brim_width`.

```python
import zipfile
src, dst = "out/name.3mf", "name_project.3mf"
with zipfile.ZipFile(src) as zi, zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as zo:
    for it in zi.infolist():
        data = zi.read(it.filename)
        if it.filename == "Metadata/model_settings.config":
            data = patch(data.decode()).encode()   # your string edit
        zo.writestr(it, data)
```

Use supports only on parts whose supports can be removed. Never use them in
closed inner chambers, supports get trapped there. Use bridges instead.

## 7. Slice the patched project

```
BambuStudio --slice 0 --outputdir "$PWD/out" --export-3mf name.gcode.3mf "$PWD/name_project.3mf"
```

## 8. Check the result

- `result.json` has `error_string` "Success.", one plate, and time and grams
  in `sliced_plates[0]`.
- G-code header lines `; printer_model`, `filament_settings_id`,
  `nozzle_temperature`, `curr_bed_type` and `wall_loops` match what you set.
- Find which objects got support. Parse the `M624 <base64>` object markers
  and the `; FEATURE: Support` lines with the `; Z_HEIGHT:` that follows.
- Look at `Metadata/plate_1.png` inside the sliced 3MF.

## 9. Hand off

1. Copy `<name>_project.3mf` and `<name>.gcode.3mf` to the git-ignored
   `artifacts/enclosures/<name>/print-<material>-a1/`.
2. Open the project with `open -a BambuStudio <file>` on macOS or
   `squashfs-root/AppRun <file>` on Linux.
3. Tell the owner to check the plate type, the spool mapping and a clean
   plate before starting.

## Materials

- eSUN PLA+ is for proof of concept. The Bambu profile sets 220 C nozzle and
  65 C bed. HDT is about 53 C, so indoor only.
- TPU parts (boots, plugs) never go on a PLA plate. Print them separately from
  the external spool.
