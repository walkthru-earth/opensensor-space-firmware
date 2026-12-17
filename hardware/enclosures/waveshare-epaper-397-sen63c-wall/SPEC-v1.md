<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

> Historical build spec for rounds 1 and 2. Its X numbers use a left-handed frame (+X to the viewer's right). Round 2 mirrored every part across X 0 so the exported solids are right-handed. See `report.md` and `DESIGN.md` for the current frame.

# Wall device v1, CadQuery build spec

Waveshare ESP32-S3-ePaper-3.97 + Sensirion SEN63C + kit speaker, hung on a wall by
two keyholes. Units mm. Tool: CadQuery (`uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I x.py`).

## Frame

X across, +X to the viewer's right, X 0 on the display active area centre.
Y out of the wall, Y 0 is the wall face of the device. Z up, Z 0 the underside.
Board frame (vendor STEP, `bx, by, bz`) to device: `x = bx - 52.92`, `z = by + 38.5`,
`y = 12.65 + bz` (PCB front face bz 0 is at Y 12.65, display face bz 1.35 at Y 14.0).
USB-C and TF are on the viewer's left (bx 0), the antenna on the right.

## Parts and print poses

| Part | Material | Print pose |
| --- | --- | --- |
| display shell | PETG | face down (front on the bed) |
| chin module | PETG | on its back (wall face on the bed) |
| back plate | PETG | flat, inside face up |
| two push rods | PETG | lying flat |
| rocker boot, USB plug | TPU 95A | flat |

No supports in any part. Overhangs at most 45 degrees from vertical in the print pose.

## Display shell (Z 34 to 104)

- Outer: width 112, depth 17 (Y 0 to 17), Z 34 to 104. Front-view outline corners R10
  (these are edges along Y, free to round). Front perimeter edge: 45 degree chamfer 1.5
  (it is on the bed). Back perimeter edge (sides and top meeting the back plane): R5
  round (it is on top in print, free). Bottom face flat at Z 34 (it sits on the chin).
- Walls 2.0, front lip 1.5. Open at the back, closed by the back plate.
- Window through the front: 88.4 x 53.84, R2.5, centred at X 0, Z from 41.69 to 95.53.
- Acrylic recess behind the lip: 1.0 deep (Y 14.5 to 15.5), outline 94.4 x 59.84 centred
  on the window, R3. The display face sits on a 0.5 foam ring at Y 14.0 to 14.5.
- Rocker slot in the top wall: X 19.1 to 33.1 widened 1.5 a side (16.0..34.6 is fine,
  centre X 26.1, 17 long), Y 6.0 to 12.5, through the top wall.
- USB-C opening in the left wall: centre Z 68.5, Y 9.88, 13.5 tall x 7.5 deep, plus an
  outside recess 17.5 x 11.5 x 1.2 for the TPU plug flange.
- Two push rod holes in the bottom wall, diameter 4.4, at X 21.03 and X 31.03, Y 10.35.
- Two cable holes in the bottom wall for the sensor and speaker leads, 6 x 4 slots,
  at X -20 and X 38, Y 4.
- Keyhole blocks inside, from the back face (Y 0 to 6.8), each 13 wide (X) x 20 tall:
  left block X -52.6 to -39.6, Z 70.5 to 90.5, head hole centre Z 86.5;
  right block X 23.1 to 39.1, Z 79.5 to 99.5, head hole centre Z 95.5.
  In each: head hole D 9.5 through the back skin (Y 0 to 2.0), slot 4.8 wide from the
  head hole down 9, undercut pocket 10.4 wide, Y 2.0 to 5.6, from 1 below the slot end
  to 2 above the head hole top, pocket top as a 45 degree point (teardrop) so it
  prints. A flex tab along X across the slot top lets the head click in.
- Snap catches for the back plate: four windows 6 x 2 in the side walls (two per side),
  Y 2.5 to 4.5, at Z 50 and Z 90.

## Chin module (Z 0 to 34)

- Outer: width 112, front-view corners R10 at the bottom, depth 38 at the ends and 40
  at the X 0 centre (front face bulges 2 as a smooth arc across X). The top surface runs
  flat under the display shell (Y 0 to 17, Z 34), then slopes down 30 degrees toward the
  viewer and blends with an R10 round into the front face, so no flat ledge collects
  water. Bottom front edge: R4 round. Back face flat (bed).
- A skirt: the underside is recessed 3 up (floor underside at Z 3) inside a 2 thick rim,
  so all underside openings sit hidden inside the skirt.
- Walls 2.0 (front, sides, back, roof), floor 2.0 at Z 3 to 5.
- SEN63C stand-in pocket: sensor 55.4 x 25.7 x 21.8 (max sizes), long axis along X, inlet
  end at X -52.5, so X -52.5 to 2.9. Opening face toward +Y at Y 27.8, rim at Y 6.0.
  Bottom on a 0.5 foam pad at Z 5.0 to 5.5, so the sensor is Z 5.5 to 31.2. Round inlet
  and connector edge up. Plug zone Y 2.0 to 6.0 behind the rim (ASSUMED 4.0).
- Plenum wall: 1.6 thick, Y 28.4 to 30.0 (0.6 gasket between it and the sensor face),
  X -54 to the right inner wall, Z 5 to the roof. Openings: square inlet 7 x 7 and round
  inlet D 6 copied at sensor x 6.7 (X -45.8), at sensor heights z 2.8..9.8 and 18.2 above
  the sensor bottom; outlet D 20.5 at sensor x 42.4 (X -10.1), centre 12.8 above the
  sensor bottom. Make each opening 0.75 larger per side.
- Plenum: Y 30.0 to the front inner wall (6 deep at the ends), Z 5 to the roof.
  Divider wall 1.6 at X -23.5 (sensor x 29), Y 28.4 to the front inner wall.
  Inlet chamber X -54 to -23.5, outlet chamber X -23.5 to the right wall.
- Underside openings, through the floor inside the skirt, only under the plenum: slots
  2.4 wide (X) on 3.6 pitch, Y 30.6 to 35.4, across each chamber, leaving 2.4 solid each
  side of the divider. Report the net open area of each chamber (target inlet 112,
  outlet 222).
- Speaker pocket: kit speaker 10.5 (X) x 14.9 (Y) x 4.5 (Z) lying flat on a 0.5 foam ring,
  centre X 45, Y 14, on the floor; 7 holes D 1.6 through the floor under it (hex pattern,
  3 mm pitch); a closed cap pocket around it (1.2 walls) as its back volume.
- Push rod guide tubes: two tubes OD 7, ID 4.6, at X 21.03 and 31.03, Y 10.35, from the
  floor to the roof, open through the floor and the roof.
- Two hook tabs on the chin top that rise into the display shell through two slots in its
  bottom wall (slots 10 x 3, Y 12 to 15, X positions your call, clear by 1.5 of the push
  rod holes, the cable holes and the board's bottom edge parts, start from X -40 and
  X 46) and catch on the inside face of that wall (catch 1.0, 30 degree lead, 45 degree return). The chin hangs from them.
- Cable holes in the roof matching the shell's two cable holes.

## Back plate

- Flat 2.0 plate filling the shell back opening with 0.3 clearance, outer face flush
  with Y 0. Cut-outs around the two keyhole blocks (0.3 clearance).
- Four snap arms in the plate plane that click into the shell's four side windows, catch
  1.0, root strain at most 1.5 % for PETG (elongation 5 %, half of it times 0.6).
- Four stud cups rising from the plate to Y 6.85 (stud ends at Y 7.05, 0.2 gap) at the
  stud centres (bx, by) (2.7, 2.7), (96.8, 2.7), (2.7, 57.3), (96.8, 57.3), cup OD 8, ID 5.0.
- Battery fence 1.2 high around the pack: pack 61.5 (X) x 41 (Z) x 4.0, play 0.5, at bx
  13.5 to 75.0, by 12.5 to 53.5, lying on the plate.

## Small parts

- Push rod: D 4.2, from Z 3.0 (flush with the skirt floor underside) to Z 37.3 (key
  plunger at by -0.69 is Z 37.81, 0.5 gap), collar D 6.5 x 1.5 just under the chin roof.
- Rocker boot (TPU): a cap that covers the rocker slot with 2 overlap a side, 1.2 thick,
  a nub down to 0.3 above the lever, held by a lip that clips under the slot edges.
- USB plug (TPU): 13.1 x 7.1 plug with 0.5 interference ribs, 17 x 11 x 1.0 flange, a
  tether strap 3 wide to a 4 D peg in a hole next to the recess.

## Fit check

Load the vendor STEP files and place them in the device frame:
- Board: `/Users/yharby/Documents/gh/walkthru-earth/opensensor/opensensor-space-firmware-enclosure397/artifacts/enclosures/waveshare-epaper-397-sen63c/vendor/waveshare-epaper-397.stp`
  with the frame map above.
- Sensor: `.../vendor/sen6x.step` in the same folder. Its STEP frame maps to the sensor
  sheet frame by x = X + 27.6, y = Z + 12.8, z = 21.3 - Y (z 0 is the opening face). Place
  sheet x along device +X from X -52.5, sheet y up device Z from Z 5.5, sheet z toward
  device -Y from the face at Y 27.8.
Report the intersection volume and smallest gap of each vendor body with every printed
part. Do not copy the vendor files anywhere.

## Deliverables

Folder `/Users/yharby/Documents/gh/walkthru-earth/opensensor/opensensor-space-firmware/hardware/enclosures/waveshare-epaper-397-sen63c-wall/`
(git branch already checked out; do not commit). Source: `params.py` (every number with
a source tag, or `call` or `ASSUMED`), `parts.py` (one function per part returning a
CadQuery solid in the device frame and one in its print pose), `build.py` (builds,
checks, exports, renders). Keep each file under 300 lines, write each in its own tool call.

Exports to the git-ignored `artifacts/enclosures/waveshare-epaper-397-sen63c-wall/`:
STEP and STL per part in its print pose, an assembly STEP, and PNG renders (front iso,
side, back, underside, a section through the chin plenum, an exploded view). Render with
`cd /Users/yharby/Documents/gh/walkthru-earth/opensensor/opensensor-space-firmware && pixi run -e cad cad stl snapshot <stl> --help`
or `cad step snapshot`. Look at every render and fix what looks wrong.

Checks to print: valid single solid per part, volume, bounding box, vendor fit results,
net open areas, overhang check in the print pose if you can (faces pointing down more
than 45 degrees, excluding small bridges under 5 mm), and the snap arm strain.

Time box 30 minutes or 45 tool calls. Then write `report.md` next to the source with
the results, every place you changed this spec and why, and what is left.
