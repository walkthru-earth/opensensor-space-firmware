<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

# Wall device, CadQuery build report (round 2)

Source is `params.py`, `parts.py`, `chin.py` and `build.py`. Run `uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py` (about 95 s on an idle machine, add `--render` for the PNGs, which need the pixi `cad` env). Exports and renders go to `artifacts/enclosures/waveshare-epaper-397-sen63c-wall/`. Parts are modelled in an internal frame and mirrored across X 0 at the end (`parts.mir`), so every exported solid is right handed and physical. USB and TF are on the viewer's left (CAD +X), the rocker, keys and speaker on the right (CAD -X).

## Parts (nine, each one valid solid)

Volumes from the 2026-12-17 build with cadquery 2.8.0 (OCP 7.9.3.1) on Python 3.13.

| Part | Volume mm3 | Print pose |
| --- | --- | --- |
| shell | 16807 | front face down |
| chin | 40606 | on its end, device +X end face on the bed |
| chin cover | 3153 | flat, inside face up |
| back plate | 13250 | flat, inside face up |
| speaker plug | 305 | outer face down |
| push rod x2 | 504 | upright, tip up |
| rocker boot (TPU) | 409 | cap down |
| USB plug (TPU) | 514 | flange and strap down |

## Round 2 changes

1. Handedness. Board placed unmirrored with x = 52.92 - bx, y = 12.65 + bz, z = by + 38.5 (rotation 90 about X then 180 about Z). Sensor is a proper 180 degree rotation about Y then translated (24.9, 6.5, 18.4), so the inlet end sits at X 52.5. Plenum openings follow, square inlet Z 21.4 to 28.4, round inlet Z 13.0, outlet centre Z 18.4. Cable path behind the sensor at the roof hole is kept clear, the cover ribs are at X 5 and 38 (device -X) and the cable notch is over the roof hole.
2. Chin top is one convex Bezier from the lip tip (Y 18.0, Z 38.5) to a vertical tangent at Z 20. The lip is 0.8 thick, Y 17.2 to 18.0, covering the shell front Z 34 to 38.5 with a 0.2 gap. Bottom front R4 and the 2 mm bulge are kept (depth now 40 at the ends and 42 at the centre). Start angle is 20 degrees, not 40. A convex curve that leaves at 40 degrees and reaches vertical at Z 20 passes 0.9 under the sensor top front corner (Y 27.8, Z 31.2), so it cannot clear. A scan of convex curves found 20 degrees works with 2.8 mm to the outer surface. Sensor to chin gap is 0.52 mm.
3. Chin prints on its end. All end face edges use a teardrop, a circular arc to 45 degrees then a straight 45 degree line to the face (R10 for the front view bottom corners, R8 for the plan view front corners). The cavity corners are chamfered to keep 2 mm walls there.
4. Air area. Inlet underside slots 114.7 mm2 (target 112), outlet 310.5 (target 222). Cost was chin depth +2 (40 and 42) and slots 6.8 long (Y 30.6 to 37.4) instead of 4.8. The skirt recess front edge moved to Y 34 to 37.6 to follow. Plenum wall openings are 116.4 inlet and 380.1 outlet.
5. Sensor cover (PETG) closes the back loading hole, Y 0 to 2, 0.3 clearance, two snap fingers along Z (t 1.2, root to tooth 13, strain 0.96 percent) with 45 degree underside teeth catching behind the wall, two 4 mm ribs to the sensor rim at Y 6.0, a 6 x 3.5 cable notch. Prints flat with no supports (overhang check shows no flagged face).
6. Four back plate snaps. Left side now has two thin fingers (t 0.9, L 10, strain 1.22 percent) at Z 50 and Z 66, right side two (t 1.6, L 15, 0.96 percent). Left window moved from Z 90 to Z 66. The battery fence and the stud cups are cut around the keyhole notches and the finger zones, so the lower left stud cup is open on its outer side. Shell versus plate intersection is 0.

## Checks

- Vendor fit with real unmirrored STEPs. All intersections 0. Gaps in mm, board to shell 0.25, board to rocker boot 0.30, board to plate 0.46, board to USB plug 0.48, board to rods 0.51, board to chin 0.79, sensor to chin 0.52, sensor to cover 0.50, sensor to shell 2.8.
- Printed pairs. Only the USB plug ribs touch the opening (1.2 mm3 of intended interference).
- Snap strain worst 1.22 percent against 1.5.

## Overhang findings, print pose (area mm2, extents mm, clusters with min dimension 5 or more)

- Chin on its end. The 45 degree teardrops pass, no flag. Remaining flags are the cavity far end ceiling (24.0 x 26.4 at height 110), the divider face (26.2 x 9.6 at 31.7), and the speaker tunnel walls (6.4 x 20.9 and 5.2 x 21.7). The far end ceiling is the main risk. It bridges the whole cavity cross section and needs either an open end with a printed cap or a 45 degree pyramid roof.
- Shell. The rectangular keyhole pockets flag four clusters under the 2 mm skin, 14.4 x 23.7, 16.0 x 22.5 and two of 10.4 x 19.3, plus the USB peg hole disc (7.8). The plate supports them under the keyhole blocks.
- Push rods upright. The only flag is the collar underside at height 28.5, a ring ledge 1.15 wide around the D 4.2 rod. The scan sizes it by its 6.5 bounding box.
- Rocker boot lip 17.5 x 7.0.

## Spec changes carried from round 1

Shell back edge R1.5 (not R5, the plate cannot sit flush otherwise). Shell bottom corners square. Acrylic recess not cut (the cavity already holds it). Keyhole blocks fused to the side or top wall, left block raised to Z 94.2. Keyhole pocket is now a plain rectangle, see the review fixes below. Skirt recess has sloped sides and front. Collar sits in a pocket with a D 9 boss. USB flange 1.8 thick. Rocker lever Z 100.91 measured on the vendor STEP. Hook tab lip points toward the wall side (spec catch direction), now printable because Y is horizontal in the end pose.

## Left to do

- Cavity far end ceiling and divider bridges in the end pose.
- Sensor back stop beyond the two cover ribs, and cable clip.
- Rocker boot lip on two sides only.
- The lofted chin still looks lumpy in the 2026-12-17 renders, with per part STL at tolerance 0.01 and 0.05 and the assembly STL at 0.01 and 0.08. Finer STL did not fix it, so check the loft surface itself next.

## Round 2 review fixes (PR #257)

- Keyholes. The slot ran down from the head hole, so gravity pulled the screws back to the entry. The head hole is now 9 below the seated screw and the slot runs up. The seated screw positions are unchanged. The pocket is a rectangle from 0.5 below the head hole to 0.3 above the seated head, no point, because face down its ceiling is the skin.
- Push rods. The collar was sealed under the roof and touched it at rest, so the rods could not be fitted or press the keys. The collar pocket now opens through the roof, the rod drops in from above before the shell goes on and the shell floor retains it. Collar at Z 31.5 to 33.0, 1.0 travel to the shell floor, tip gap 0.51 unchanged.
- Speaker. The cap was closed on all sides. It now runs back to the chin back face as a loading tunnel, closed by a new speaker plug (PETG, 9th part) with a lead groove under a notch in the tunnel roof below the X 38 roof cable hole. Chin to plug gap 0.1.
- `build.py` finds the repo from its own path, reads the vendor files from the desk stand's ignored vendor folder or `OPENSENSOR_VENDOR_DIR`, names a missing file, and stops when a render fails.
- Sensor inlet sizes, the cover cable notch and the snap arms moved into `params.py`. The shell windows come from the same snap arm list.
- Not done, the keyhole flex tab. See DESIGN.md Open items.
- Rebuild after the fixes. Nine valid single solids, vendor fit intersections all 0 with the same gaps, snap strain 1.22 percent, every render produced.

## Review fixes, 2026-12-17 (PR #257)

- `build.py` checks that cadquery is 2.8.0 and stops otherwise. Every copy of the run command pins cadquery 2.8.0 and Python 3.13.
- The assembly STEP is written with `Assembly.export`, since `Assembly.save` is deprecated in cadquery 2.8.0.
- Renders are opt in with `--render`. The plain build no longer needs the pixi `cad` env or a cad server. `--render` starts the cad server when it is down and stops it after.
- A fit or pair check the kernel cannot compute gives NaN, which now fails the build with the rows named.
- Per part STL export uses tolerance 0.01 and angular tolerance 0.05, the SKILL.md rule for curved parts.
- `push_rod_print()` stands the rod upright, tip up, as the plate does.
- Rebuild after the fixes. Nine valid single solids, vendor fit intersections all 0 with the same gaps, snap strain 1.22 percent, slot areas 114.7 inlet and 310.5 outlet. With `--render` on a machine where the cad server was down, the build started it, made all seven PNGs and stopped it.
