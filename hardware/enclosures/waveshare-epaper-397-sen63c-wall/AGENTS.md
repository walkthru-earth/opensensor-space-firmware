<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

# Agent notes for the ePaper-3.97 and SEN63C wall device

Read the repo `AGENTS.md`, then `.claude/skills/hardware-design/SKILL.md`,
then [DESIGN.md](DESIGN.md) and [report.md](report.md) in this folder.
`params.py` is the source of truth for every number. When the docs and
`params.py` disagree, fix the docs.

## Build

Run from this folder. This set is CadQuery, not build123d.

- `uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py` builds
  every part, runs the checks and exports. It takes about 95 s on an idle
  machine. cadquery and Python are pinned, and the build stops when the
  cadquery version differs. A check that comes out NaN fails the build.
- Add `--render` for the PNGs. That needs the pixi `cad` environment
  (`pixi install -e cad`). The build starts the cad server when it is down
  and stops it after. A failed render stops the build.
- The fit check reads the vendor STEP files from the desk stand's ignored
  vendor folder, or from `OPENSENSOR_VENDOR_DIR`. Never copy them into git.
- Output goes to `artifacts/enclosures/waveshare-epaper-397-sen63c-wall/`,
  which git ignores.
- To slice a plate, follow `.claude/skills/hardware-design/print-and-slice.md`.

## Files

- `params.py` holds every number, tagged SPEC, call or ASSUMED.
- `parts.py` holds the shell, back plate, rods, boot and plug.
- `chin.py` holds the chin module, the sensor cover and the speaker plug.
- `build.py` holds checks, exports and renders.
- `report.md` holds the latest build numbers and open items.

## Frame

- Right handed. CAD +X is the viewer's left, Y is out of the wall, Z is up.
- USB-C and TF are on the viewer's left. Keys, rocker and speaker are on the
  right.
- Parts are modelled in an internal frame and mirrored across X 0 at the end
  by `parts.mir`. Params for the chin and plenum are in the internal frame.

## Rules

- Keyholes have the head hole at the bottom and the slot running up. `hz` in
  `params.py` is the seated screw.

- No weatherproof claim without a dated test record.
- The vendor STEP files stay out of git.
- Never start a print. Hand off the files and let the owner check the plate.
- TPU parts never go on a PLA plate.
- Commit only when the owner asks.
