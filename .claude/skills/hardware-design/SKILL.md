---
name: hardware-design
description: Generic rules and steps for designing or modifying 3D printed hardware for any set of OpenSensor parts together (boards, sensors, displays, antennas, batteries), such as enclosures, bases, stands, mounts and sensor chambers. Use before writing a hardware design doc, before modelling in CadQuery or build123d, and before changing an existing printed part.
---

# Hardware design rules

These rules apply to every printed part in this repo, whatever boards and
sensors it combines. A design for one set of parts follows them and records
only what is specific to that set. Read the repo `AGENTS.md` first, its
writing rules apply here too.

The `cad-designer` subagent (`.claude/agents/cad-designer.md`) runs these
steps end to end. Slicing on the Bambu A1 is in `print-and-slice.md` next to
this file.

New designs are modelled in **CadQuery** (owner decision 2026-12-08, after a
bake-off of build123d with text-to-cad, OpenSCAD, CadQuery and Sculta). The
two older projects, `waveshare-epaper-397-sen63c` and
`crowpanel-epaper-42-sen63c`, stay **build123d**. Maintain them with
text-to-cad and its `cad` and `print3d` skills as before.

## Where things live

| Path | Holds |
| --- | --- |
| `.claude/skills/hardware-design/SKILL.md` | These generic rules |
| `.claude/skills/hardware-design/design-template.md` | The design doc every set starts from |
| `.claude/skills/hardware-design/materials-and-closures.md` | Filament, printer and screwless closure research with sources |
| `.claude/skills/hardware-design/print-and-slice.md` | Slicing and printing on the Bambu A1 |
| `hardware/parts/boards/<board>.md` | One measurement sheet per board, reusable by every set that uses it |
| `hardware/parts/sensors/<sensor>.md` | One design-in sheet per sensor or sensor family |
| `hardware/enclosures/<set-slug>/` | One folder per set of parts, holding `DESIGN.md`, `README.md` with a dated change log and the CadQuery files below |
| `artifacts/enclosures/<set-slug>/` | Exported STEP, STL and PNG renders, ignored by git |

Name a set after its parts, for example `crowpanel-epaper-42-sen63c`. A new
set reuses existing part sheets and adds a sheet only for a part that has
none. Vendor STEP and board files stay out of git unless their license
allows it, and then go in `THIRD_PARTY_NOTICES.md`.

## Steps

1. **Frame it.** Name the parts, where the Thing lives (desk, wall, pole,
   vehicle, outdoor), the printer, the material, what must stay reachable
   and the closure rule. Ask the owner only what changes the geometry and is
   not already answered in the repo or the conversation.
2. **Part sheets.** For each part without a sheet, get the vendor STEP,
   board files and current datasheets and write its sheet. Download each into
   its own empty scratch directory, treat it as untrusted, run Python with
   `python3 -I` from another directory, and record URL, commit or SHA-256
   and date. Every number names its source. Missing values say "not in
   source". Read numbers from geometry, never from a picture. End each sheet
   with a short caliper list.
3. **Design doc.** Copy `design-template.md` to
   `hardware/enclosures/<set-slug>/DESIGN.md` and fill it in. Lay out two or
   three approaches and let the owner pick one before writing the rest.
4. **Builder check.** Have a fresh reviewer read the doc as the builder
   and list what they would have to guess. Answer what the repo answers,
   settle the minor points as marked calls, and bring the rest to the owner
   in one message.
5. **Owner approval.** No model code before the owner agrees to the short
   spec or design doc. A reply to its summary in chat is enough.
6. **Test plate first** (skip it when the owner says so). Model a small plate with one sample of every fit
   (sliding fit ladder, latch arms, a slice of each seat or cradle against
   the real part, a vent sample). The owner prints it and the results set the
   clearances.
7. **Model in rounds.** Write a short build spec (frame, parts with print
   poses, numbers). One lean subagent (sonnet is fine) builds it in a time
   box of about 30 minutes or 45 tool calls, following "CadQuery projects"
   below. The renders go to the owner to react to before the next round.
8. **Check.** `build.py` prints the checks listed below. Look at every render
   yourself and fix what looks wrong before you report. Renders show layout,
   never dimensions.
9. **Export and hand off.** `build.py` exports to
   `artifacts/enclosures/<set-slug>/`. Slicing is in `print-and-slice.md`.
   Report the checks, the assumptions, the print settings and pose, and the
   owner's print test as numbered steps with times. Physical print and fit
   results go on the tracking GitHub issue as a dated record.

## CadQuery projects

Run from the design folder with
`uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py`. Pin the
exact cadquery and Python versions in every copy of the command, and have
`build.py` stop when the installed cadquery differs. The build runs through
uvx and not the pixi `cad` environment because cadquery 2.8.0 needs
`cadquery-ocp<8.0`, while that environment's text-to-cad kernel stack uses
`cadquery-ocp-novtk` 8.0, so the two cannot share one environment. Only
cadquery and Python are pinned. Their dependencies float within cadquery's
own version bounds. The wall example takes about 95 s on an idle machine,
and much longer when other builds share the cores. The plain build needs no
pixi environment. `--render` adds the PNGs, which need the pixi `cad`
environment and a running cad server, so `build.py` starts the server when it
is down and stops it after. The first example is `hardware/enclosures/waveshare-epaper-397-sen63c-wall/`.
Each file stays under 300 lines and carries the CC-BY-4.0 Walkthru.Earth
header.

| File | Holds |
| --- | --- |
| `params.py` | Every number with a source tag. Use the vendor STEP source, `SPEC`, `call` for a designer decision, or `ASSUMED` |
| `parts.py` | One function per part returning a solid in the device frame, plus a `*_print()` function returning it in its print pose |
| extra modules | Split out a hard part, for example `chin.py` |
| `build.py` | Builds, checks, exports per part STEP and STL in print pose and the assembly STEP. PNG renders only with `--render`. A check the kernel cannot compute (NaN) fails the build |
| `report.md` | Results, every deviation from the spec and why, what is left |

PNG renders come from text-to-cad in the pixi `cad` environment. Run
`pixi run -e cad cad stl snapshot <file.stl>` or `cad step snapshot`. Slicer
presets come from `cad orcaslicer complete`.

`build.py` must print these checks.

- Each part is a valid single solid, with its volume and bounding box.
- Vendor STEP fit. For each vendor body against every printed part, the
  intersection volume and the minimum gap. Load vendor files read only from
  their path and never copy them into git.
- Net air open areas when the design has a sensor.
- Overhang scan in the print pose. List faces pointing down more than 45
  degrees and ignore bridges under about 5 mm.
- Snap arm root strain against the limit.

Rules learned the hard way.

- The device frame is right handed, X across, Y out of the wall (away from
  the back) and Z up. State which way the viewer's right is. A left handed
  spec silently mirrored all geometry in v1. After every placement check the
  board's USB and key sides against the vendor STEP.
- Export STL fine enough that curves do not look faceted. Use about
  `tolerance=0.01, angularTolerance=0.05` for parts with visible curves.
- A smooth form needs a real curve (spline or loft), not stacked straight
  segments.
- Pick a print pose per part and design its overhangs for that pose. Trapped
  inner chambers must be bridges or 45 degree roofs and never need supports.

## Changing an existing design

1. Read the set's `DESIGN.md`, `README.md` change log, `params.py` and the
   latest print record on its issue. Use the tool the project already uses,
   CadQuery or build123d with text-to-cad.
2. Change parameters, not copies. Keep part function names stable.
3. If the change touches a shared part sheet, update the sheet and list
   every set that uses it, since each may need a recheck.
4. Rerun the same checks with the same flags and compare.
5. Add a dated change log line saying what changed, why, and which printed
   parts must be reprinted.

## Rules for any set of parts

### Measurement and fit

- One stated coordinate frame per part, written at the top of its sheet.
- Size every pocket for the largest part the tolerances allow, never the
  nominal one.
- Without a measured fit, plan for the vendor CAD to be off by a few tenths
  of a millimetre and leave clearance around openings. The test plate then
  sets the real values.
- If vendor CAD is for an older board revision than the owner's unit, say
  so and add the edge positions to the caliper list.

### Boards and displays

- Every control, port, card slot, button, header and status LED stays
  usable with the part fitted. Each gets its own clearance from the measured
  position.
- Lips and bezels stop below the active display area.
- Never press a tact switch or plunger by accident. Leave a window or pin
  access for reset and boot buttons.
- Map the heat sources (MCU module, regulators, chargers, USB bridges) on
  each board sheet and keep sensors away from them.
- Keep plastic thin and keep metal, magnets and foil away from radio
  antennas (Wi-Fi, BLE, LoRa, cellular, GNSS). A GNSS antenna also needs a
  clear view of the sky.

### Sensors

- The sensor's own design-in guide decides. Its sheet lists the rules with
  page numbers, and the design follows them.
- Mount the sensor in the orientation the guide allows. Fan driven
  particulate sensors usually forbid openings facing up.
- Couple inlets and outlets straight to outside air with short paths.
  Grilles need at least the guide's minimum open area. Printed bars block
  part of each opening, so take at least twice the minimum unless a test
  shows less is enough, and record that as a call.
- Seal inlet from outlet and both from the enclosure interior with soft
  gasket material. Vent the interior to ambient pressure away from the
  grilles. Keep exhaust from flowing straight back into the inlets.
- Temperature and humidity sensors sit below and away from heat sources, in
  their own chamber, never insulated.
- Shade openings from direct light, and shield them where outside airflow is
  faster than the guide allows.
- Hold sensors through foam or rubber, never hard plastic against a fan
  driven sensor. Stiffen thin walls near fans and use soft feet.
- Keep cables within the sensor's length limit, leave room for the plug and
  its bend, and leave room for any pull-ups or adapters the wiring needs.
- Print sensor chambers in a material that has stopped outgassing, and let
  prints and glue cure before the sensor goes in.

### Closures (screwless by default)

- No screws, glue or heat inserts on anything the owner opens. Prefer
  gravity cradles with one release latch, sliding dovetails with an end
  detent, lugs plus one hook, bayonet or quarter turn locks, and magnets
  away from antennas. The catalogue with sources is in
  `materials-and-closures.md`.
- Size snap arms from the current filament datasheet. Allowed strain for a
  latch opened often is about half the elongation at break, times 0.6
  (derived, see `materials-and-closures.md`). Taper the arm and check the
  root strain with an assert.
- Print latch arms flat so they flex along the layers, never built up along
  Z. Split a part if that is the only way to lay its latch flat.
- No latch carries a constant load. Gaskets and clamps are compressed by
  rigid stops, because PLA and PLA+ creep.
- Avoid living hinges and crush ribs on anything opened more than a few
  times.

### Printability

- Flat bed faces, chamfers instead of overhangs, no supports inside a
  closure, a small chamfer on bed edges against elephant foot.
- Choose the print pose per part first. Overhangs past 45 degrees need a
  teardrop or chamfer, and inner chambers close with a bridge or a 45 degree
  roof.
- Vent slots run so the wall prints without bridges, or use teardrop or
  pointed tops.
- Every part fits the owner's printer build volume with margin, see the
  printers table in `materials-and-closures.md`.

### Materials and use

- Proof of concept prints use eSUN PLA+ (Bambu profile "eSUN PLA+ @BBL A1",
  HDT about 53 C). Indoor only, never sun or a hot car. Final parts use
  PETG HF (HDT 62 C) with TPU 95A for seals and boots, on the Bambu Lab A1
  (256 x 256 x 256 mm). Outdoor units need a UV stable material, rain
  protection and a radiation shield for temperature sensors. Check the
  printer can print the material before choosing it.
- Snap strain is at most 1.5 percent for PETG. Printed eSUN PLA+ breaks at
  4.14 percent in X-Y (Feb 2026 TDS), so PLA+ snaps opened often stay at or
  under 1.2 percent, and 0.9 percent along Z. The 20 percent figure that
  still circulates is a moulded-specimen value, do not use it. The sources
  are in `materials-and-closures.md`.
- Never call a design weatherproof, waterproof or outdoor rated without a
  dated test record.
