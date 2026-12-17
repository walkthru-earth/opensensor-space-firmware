<!-- SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth. -->

# Waveshare ePaper-3.97, SEN63C and speaker wall device, design

Status is a built proof of concept, 2026-12-08. The parts are modelled in
CadQuery and one plate was sliced in PLA+ for the owner. Nothing is printed
or tested yet, and no weatherproof claim is made. Round 2 build numbers are in
[report.md](report.md), and `params.py` is the source of truth for every
dimension.

## Intent

One slim housing that turns the Waveshare ESP32-S3-ePaper-3.97, a SEN63C and
a small speaker into a finished OpenSensor Thing. It hangs on a wall indoors
or in a sheltered outdoor spot. The owner wants it to feel like an elegant
product, not a box, with rounded forms and no large openings. The desk stand
in `../waveshare-epaper-397-sen63c/` stays as it is, this is a new set.

The owner sets two screws in the wall and leaves their heads out a few
millimetres. Two keyhole slots in the back of the device drop over the heads
and gravity locks it. It lifts off with no tools.

Final material is PETG on the owner's Bambu Lab A1 combo, 0.4 mm nozzle
(`materials-and-closures.md` lists PETG and TPU as "Ideal" on the A1, ASA and
ABS as "Not Recommended"). The first proof of concept print is eSUN PLA+, see
Proof of concept print.

## Goals

1. Hangs on two wall screws through two keyhole slots, held by gravity, with a
   small flex tab per slot so a bump or wind cannot lift it off. The flex tab
   is not built yet, see Open items.
2. The display slab is 17 mm deep. Only the chin under the display is deeper,
   40 mm at the ends and 42 mm at the centre.
3. No opening on the front or top faces except the display window and the
   rocker slot under its TPU boot. Air, sound and the two keys go through the
   underside.
4. The SEN63C openings face forward as its guide allows, sealed to a hidden
   plenum. Air enters and leaves only through slots under the chin.
5. The sensor sits below the ESP32-S3 and on the far side from it, behind a
   wall, so board heat does not bias temperature and humidity.
6. A speaker on the H2 header plays through holes in the underside.
7. Every control and port stays usable. Rocker from the top, BOOT and PWR
   from below through push rods, USB-C through a plugged side opening, the TF
   card by opening the back.
8. Screwless. The board, battery, sensor and speaker go in and come out by hand.

## Non-goals

- No weatherproof, waterproof or IP claim. The repo rule forbids it without a
  dated test record.
- Not for full sun or direct rain on the display. See Open items, outdoor site.
- No pole mount, no desk foot in this version. A desk foot that hangs on the
  same keyholes is a later accessory.
- No firmware change beyond what the speaker and rotation already support.

## Anti-goals

- Temperature or humidity biased by the board, the battery or the sun.
- Rain or splash reaching the board through the window seam, the rocker slot,
  the USB-C opening or the air slots.
- The device lifting off the wall in wind or when a key is pressed.
- Exhaust air drawn straight back into the inlets.
- Fan tone or speaker buzz from loose parts or hard plastic contact.
- Metal near the Wi-Fi antenna.

## Constraints and source numbers

Frames. Board frame (bx, by, bz) is the Waveshare STEP, as in
`hardware/parts/boards/waveshare-epaper-397.md`. Device frame for this set is right handed, with
CAD +X on the viewer's left, Y out of the wall (0 is the wall, +Y toward the
viewer) and Z up from the underside. The board stands in its default
orientation, keys down and rocker up. USB-C and TF are on the viewer's left
(CAD +X). The keys, rocker and speaker are on the viewer's right (CAD -X). The
parts are modelled in an internal frame and mirrored across X 0 at the end, so
every exported solid is physical. The board sits at x = 52.92 - bx.

| Item | Value | Source |
| --- | --- | --- |
| PCB | 99.5 x 60.0 x 1.6 | board sheet, Outline |
| Whole board envelope | bz -5.6 to 1.35, 6.95 deep | board sheet, Envelope |
| Active display | bx 9.72 to 96.12, by 4.19 to 56.03 | board sheet |
| USB-C | bx 0.15 to 7.68, by 25.21 to 34.79, mouth centre bz -2.77, plugs in along +bx | board sheet, USB-C |
| TF slot | bx 1.51 to 16.52, by 6.28 to 22.38, card in along +bx | board sheet, TF slot |
| Keys BOOT and PWR | bx 71.2 to 76.7 and 81.2 to 86.7, plungers end at by -0.69, press toward +by | board sheet, Keys |
| Rocker | bx 72.03 to 86.03, lever end by 62.41 | board sheet, Rocker |
| Warm area | bx 74 to 93, by 22 to 38, on the back | board sheet, Heat |
| Antenna trace | bx 93.1 to 98.75, by 22.25 to 36.89 | board sheet, Antenna |
| Studs | four M2.5 x 4 at (2.7, 2.7), (96.8, 2.7), (2.7, 57.3), (96.8, 57.3), OD 4.5, ends at bz -5.6 | board sheet, Studs |
| Speaker header H2 | bx 54.18 to 58.43, PH1.25 2 pin | board sheet, Headers |
| LiPo pack | 61.5 x 41 x 4.0, lead about 55 | owner measured 2026-11-26 |
| SEN63C | 55.2 x 25.6 x 21.3 (opening face to rim) | `hardware/parts/sensors/sen63c.md` |
| SEN63C openings | inlets at x 3.2 to 10.2 (square) and Ø6 at x 6.7, outlet Ø20.5 at x 42.4, all on one face | sensor sheet, section 2 |
| Effective areas | inlets 56 mm², outlet 148 mm² | sensor sheet, MG Fig 1 |
| Orientation | openings sideways OK, up not OK, down marginal | sensor sheet, MG 2.2 |
| Over-temperature at the sensor | below 5 K, sensor below heat sources | sensor sheet, MG 2.4 |
| Outside airflow | above 1 m/s, isolate the sensor | sensor sheet, MG 2.3 |
| Operating range | recommended 10 to 40 °C and 20 to 80 %RH, short term -10 to 50 °C, never condensing | sensor sheet, DS Tables 8 and 10 |
| Sun | avoid direct sun or use a light shade, it offsets temperature, ages the sensor and biases PM | SEN6x MG v1.1, 2.5, p.8 |
| Display panel | operating 0 to 50 °C, storage -25 to 70 °C, sunlight and heat "may degrade" it | 3.97inch e-Paper User Manual v1.0, 6.1 p.7 and 14 p.28 (files.waveshare.com) |
| Charging | the TG28 pauses charging outside about 0 to 45 °C read by a 10K NTC on the board, not in the pack | TG28 Datasheet V1.0, 6.7.4.4 p.21, schematic R19 |
| LiPo, typical 454261 | charge 0 to 45 °C, discharge -20 to 60 °C | Varta LPP 454261 8TH datasheet |
| ESP32-S3 module | -40 to 65 °C ambient | ESP32-S3-WROOM-1 datasheet v1.8, p.3 |
| Antenna keep-out | at least 15 mm clear in all directions inside the housing, the display already lies over it | Espressif ESP32-S3 hardware design guidelines, PCB layout |
| PETG HF | Tg 66 °C, HDT 62 °C at 1.8 MPa, 69 °C at 0.45 MPa | Bambu PETG HF TDS V1.0 |
| Printer | A1, 256 mm cube, PLA, PETG, TPU ideal, ASA and ABS not recommended for large or dense parts | `materials-and-closures.md`, Bambu A1 FAQ |
| TPU on the A1 | TPU 95A HF compatible with the 0.4 nozzle, not with the AMS lite, feed it from the external spool | Bambu filament guide |
| Speaker in the kit | "8Ω 1W speaker x1" | Waveshare SKU 33810 package list, retailer copy |
| Kit speaker size | 10.5 x 14.9 x 4.5 | owner measured 2026-12-07 |
| Speaker amp | NS4150B class D from 3.3 V, bridged output on H2, 1.3 W into 8 ohm at 5 V and 1 % THD, no 3.3 V figure | schematic page 1, NS4150B datasheet V1.1 p.3 |
| Candidate speaker | Waveshare 2030 cavity speaker Type B, 8 ohm 2 W, 20 x 30 x 6.8, PH1.25 2 pin, about 120 mm lead | thepihut.com product page |
| Wall screw | ISO 7049 ST4.2 pan head about 8.0 to 8.2 across and 2.8 to 3.1 high | Würth and Fabory listings, standard not read |
| Keyhole reference | 9.5 head hole, 4.8 neck (Whiteside 3051 bit). Slot at least 4 wide and at least 2 under the head hole (MakerWorld 1820771) | as named |
| Watertight print | 3 to 4 perimeters, layer 0.15 to 0.2, flow up 5 to 10 % | Prusa, Watertight prints |

## Approaches considered

The SEN63C is at least 21.3 mm thick whichever way it turns, so where it sits
decides how slim the device can be.

1. **Hidden chin (picked by the owner on 2026-12-07, built).** A 17 mm slab holds
   the display, board and battery. A rounded chin below it, 40 to 42 mm deep, holds
   the sensor lying flat and the speaker. The sensor faces forward into a
   hidden plenum that opens only on the underside. Most hidden openings, the
   deepest chin.
2. **Louvre wedge.** The body tapers from 27.5 mm at the bottom to 15.5 mm at
   the top and tilts the display back about 7 degrees. The sensor breathes
   straight through a louvred band on the lower front, so no plenum depth is
   needed. Slimmer bottom, but a visible vent band and a display that faces
   the sky outdoors.
3. **Dropped early.** Sensor behind the board makes every part of the device
   at least 30 mm deep. A vertical sensor in a side spine makes the device
   wider and puts the sensor beside the ESP32 heat rather than below it.

Prior art. The AirGradient Open Air outdoor monitor (OSHWA TH000014) puts
its sensor grille on a face that points down, recessed inside a skirt, and
hangs on two keyhole slots or zip ties (airgradient.com/outdoor). PurpleAir
asks for the open end to face the ground and prefers partial shade. Option 1
follows the same idea.

The concept renders came from throwaway Sculta scripts, not in git. The print
model is CadQuery. It builds the lofted chin and the Bezier front curve, and
it loads the vendor STEP files for fit checks. The desk stand folder still
uses build123d.

## Design

### Build

Run `uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py` in this
folder. It takes about 95 s. Add `--render` for the PNGs, which need the pixi
`cad` environment, and the build starts and stops the cad server itself. A
failed render or a NaN check stops the build.
Exports and renders go to `artifacts/enclosures/waveshare-epaper-397-sen63c-wall/`,
which git ignores.

The fit check needs the vendor files `waveshare-epaper-397.stp` and
`sen6x.step`. They stay out of git. By default `build.py` reads them from
`artifacts/enclosures/waveshare-epaper-397-sen63c/vendor/`, the desk stand's
ignored folder. Set `OPENSENSOR_VENDOR_DIR` to use another folder. The build
stops and names the missing file if one is absent.
Files are `params.py` (every number), `parts.py` (shell, back plate, rods,
boot, plug), `chin.py` (chin module, sensor cover, speaker plug) and `build.py` (checks,
exports, renders).

### Parts

| Part | Material | Print pose | Notes |
| --- | --- | --- | --- |
| Display shell | PETG | front face down | front, sides, top, keyhole blocks, rocker slot, USB-C opening |
| Chin module | PETG | on its end, device +X end face on the bed | sensor bay, plenum, speaker pocket, underside slots, hook tabs |
| Sensor cover | PETG | flat, inside face up | closes the back loading hole of the chin, two snap fingers |
| Back plate | PETG | flat, inside face up | clips into the shell from behind, battery fence, stud cups |
| Speaker plug | PETG | outer face down | closes the speaker loading tunnel, lead groove on top |
| Push rods x2 | PETG | upright, tip up | BOOT and PWR, pressed from below |
| Rocker boot | TPU 95A | cap down | covers the rocker slot |
| USB plug | TPU 95A | flange and strap down | tethered to the shell |
| Window | 1 mm clear acrylic | bought or laser cut | outdoor units, optional indoors |
| Foam | closed cell, from stock | | sensor gasket, display gasket, decoupling pads |

### Shell

```
   side section, wall on the left

   wall |  ___________
        | |  top      |   slab 17 deep
        | |  board    |]  display window
        | |  battery  |]
        | |___________|
        | |  sensor |pl|    \  chin 40 deep at the ends,
        | |_________|en|_____/ 42 at the centre
        |      push rods  | air slots (down only)
```

- The slab is 112 wide, 17 deep, Z 34 to 104. Front view corners are R10, the
  front perimeter has a 1.5 chamfer and the back edge is R1.5. A wall of 2.0
  and a back plate cannot take the R5 in the spec.
- The display window is the active area plus 1.0 a side with R2.5 corners.
  The acrylic recess is not cut, the cavity already holds it.
- Keyhole blocks at the two top corners are part of the shell, so the shell
  hangs on the screws and the back plate carries no load.
- Cable holes, hook slots and rod holes pass through the shell floor into the
  chin.

### Chin module

- Width 112, depth 40 at the ends and 42 at the centre, so the front bulges
  2 mm. The top is one convex Bezier from a 0.8 thick lip over the shell front
  (Y 17.2 to 18.0, 0.2 gap) to a vertical tangent at Z 20.
- The curve starts at 20 degrees, not 40. A convex curve leaving at 40 degrees
  passes 0.9 under the sensor top front corner, so it cannot clear. Sensor to
  chin gap is 0.52 mm.
- The chin prints on its end. Every end face edge is a teardrop, a circular
  arc to 45 degrees then a 45 degree line (R10 for the front view bottom
  corners, R8 for the plan view front corners).
- The SEN63C is mounted upside down, rotated 180 about Y, with its openings
  facing forward into the plenum. The inlet end is at X 52.5 (toward the
  viewer's left). The sensor is below the board and on the far side from the
  warm area.
- A plenum wall 1.6 thick stands in front of the sensor with openings that
  copy the Sensirion example retainer plate. A divider splits the plenum into
  an inlet chamber and an outlet chamber.
- Air passes only through slots under the chin, hidden by the skirt. The air
  path is indirect, so the sensor sees no straight line to the outside.

| Opening | Built | Target |
| --- | --- | --- |
| Inlet underside slots | 114.7 mm2 | 112 |
| Outlet underside slots | 310.5 mm2 | 222 |
| Plenum wall inlet | 116.4 mm2 | |
| Plenum wall outlet | 380.1 mm2 | |

  Source is `report.md`. Getting the inlet area cost 2 mm of chin depth and
  slots 6.8 long.

- The sensor cover closes the back loading hole. It has two snap fingers,
  two ribs to the sensor rim and a cable notch.

### Speaker

- The speaker is the one in the kit, 10.5 x 14.9 x 4.5 (owner measured
  2026-12-07). It sits in a sealed pocket at the viewer's right end of the
  chin and fires down through a hole pattern in the underside.
- The pocket runs back to the chin back face as a loading tunnel. The speaker
  slides in from the back and the speaker plug closes the tunnel, so the back
  volume stays sealed. The wall behind the device holds the plug in.
- The lead leaves through a notch in the tunnel roof, under the roof cable
  hole, and lies in a groove on top of the plug.
- It rests on foam, never hard plastic, so it does not buzz the shell. Its
  lead runs up to H2. H2 is a bridged amplifier output, so neither wire is
  ground and neither may touch the shield or the battery lead.
- If it is too quiet, the Waveshare 2030 cavity speaker Type B (30 x 20 x 6.8,
  same PH1.25 plug) is the fallback and needs a bigger pocket.

### Controls and ports

- **Rocker.** A slot in the top wall over the lever, covered by a TPU boot
  that overlaps the slot by 2 mm a side.
- **BOOT and PWR.** Two PETG push rods stand in guide tubes from the underside
  to the key plungers, pressed from below. Each rod has a collar that sits in
  a pocket open through the chin roof. The rod drops in from above before the
  shell goes on, then the shell floor keeps it in. At rest the tip is 0.51 below
  the key and the collar has 1.0 of travel up to the shell floor. Key travel
  is ASSUMED 0.3 until measured.
- **USB-C.** An opening in the viewer's left wall at the mouth, with a recess
  and a peg hole for a tethered TPU plug. The recess shows on the side wall,
  see Open items.
- **TF card.** Reached by lifting the device off the wall and unclipping the
  back plate.

### Back plate and closure

- Inset into the shell from behind, outer face flush with the shell back.
- Four snap fingers, two a side. Left side fingers t 0.9, L 10, strain 1.22
  percent. Right side fingers t 1.6, L 15, strain 0.96 percent. The limit is
  1.5 percent. The shell has a window for each finger.
- Four cups press the board studs forward so the display sits on its foam
  ring. Rigid stops set the squeeze, not the latches.
- A battery fence on the inside face holds a 61.5 x 41 x 4 pack. The size is
  from the owner measurement of 2026-11-26. No real battery has been fit
  checked against this fence.

### Wall hanging

- Two keyholes near the top, each screw head at least 15 mm from the antenna
  trace. The left block is raised to Z 94.2 in the build.
- Head hole 9.5, slot 4.8 wide and 9 long, pocket 10.4 wide behind a 2.0
  skin. Sources are in the table above. The head hole is at the bottom and
  the slot runs up from it. The head goes in, the device slides down 9 mm and
  the screw ends at the top of the slot, so gravity keeps it seated. The
  seated screw positions are unchanged from round 2. Hook tabs on the chin and
  slots in the shell join the chin to the shell.
- A paper drilling template with the hole spacing is part of the hand off and
  is not made yet.

### Checks run

From `report.md`. Vendor STEP fit with real unmirrored files, all
intersections 0. Gaps in mm, board to shell 0.25, board to rocker boot 0.30,
board to plate 0.46, board to USB plug 0.48, board to rods 0.51, board to
chin 0.79, sensor to chin 0.52, sensor to cover 0.50, sensor to shell 2.8.
Snap strain worst 1.22 percent against 1.5. Overhang scan in the print pose.

## Proof of concept print

One plate in eSUN PLA+ on the A1. The first plate (2026-12-08, about 3.2 h
and 90 g) had six parts and predates the keyhole, push rod and speaker fixes.
The refreshed plate has seven parts (the speaker plug added), about 3.2 h and
90 g, and replaces it in the same folder.

- Supports only under the display shell keyhole blocks.
- The chin has a 6 mm brim.
- The rods stand upright.
- TPU parts (rocker boot, USB plug) are left off and print separately from the
  external spool.
- PLA+ has an HDT of about 53 C, so this is for fit and look indoors only.
- Files are in
  `artifacts/enclosures/waveshare-epaper-397-sen63c-wall/print-pla-plus-a1/`.
- The plate follows `.claude/skills/hardware-design/print-and-slice.md`.

## Test plate (not made yet)

Small labelled samples, printed in PETG before a final shell.

1. Keyhole block with its hook tab, hung on the owner's actual screw.
2. A slice of the chin with the plenum wall, gasket seat, divider and
   underside slots, sized to take the real SEN63C.
3. One push rod in its guide tube over a key on the real board.
4. The rocker slot with a TPU boot.
5. The USB-C opening with a TPU plug.
6. A corner of the window recess with the 1 mm acrylic and foam ring.
7. One back plate snap finger and its window.
8. The speaker tunnel with the speaker plug and the lead in its groove. Play a
   tone and listen for leaks around the plug and the lead notch. If it leaks,
   add a thin foam strip around the plug and a dab of putty on the notch.

## Assembly and maintenance

1. Fit the foam gasket to the sensor face and press the SEN63C into the chin,
   then close the back hole with the sensor cover.
2. Slide the speaker into its tunnel from the back, lay its lead in the plug
   groove, push the plug in and route the lead up through the roof cable hole
   to H2.
3. Drop the two push rods into their tubes from above, collar up.
4. Join the chin to the shell. Lay the board face down into the shell so the display sits on its foam
   ring behind the window. Plug in the sensor, speaker and battery.
5. Set the pack in its fence on the back plate and clip the plate in.
6. Put the head holes over the two wall screws and slide the device down until
   the screws stop at the top of the slots.

To charge, open the USB-C plug. For the TF card or the battery, lift the
device off the wall and unclip the back plate.

## Checks the builder runs

- `build.py` fits the real vendor STEP files, checks intersections, gaps, snap
  strain, overhang clusters and the open area of each underside opening.
- Still to add are snapshots and sections through the plenum, the keyholes, the
  push rods and the window recess.

## Decided by the owner

- Option 1, the hidden chin, on 2026-12-07.
- Hangs on two screws fixed in the wall, female keyholes in the device, locked
  by gravity, 2026-12-07.
- As slim and elegant as possible, rounded, no large openings, 2026-12-07.
- Speaker and SEN63C both inside, works indoors and outdoors, 2026-12-07.
- The kit speaker, measured 10.5 x 14.9 x 4.5, 2026-12-07.

## Calls made in this design (owner can change)

- PETG for the shell, because the A1 is open and the repo lists ASA as not
  recommended there.
- Board in its default orientation, so the rocker is on top and the keys at
  the bottom.
- Sensor openings face forward into a hidden plenum, not down.
- Inlet opening 114.7 mm2 against a target of 112, outlet 310.5 against 222.
  The chin grew to 40 and 42 deep to get there.
- Sensor mounted upside down so the cable and openings suit the chin.
- Light colour filament to limit sun heating.

## Left to the builder

- Foam sizes from stock.
- Final snap sizes after a PETG test plate.

## Open items

- Not weatherproof and untested. No test record exists.
- The keyhole flex tab of Goal 1 is not built. A strip in the skin would print
  over the pocket with nothing under it in the face down pose, so it needs its
  own design round. Until then gravity and the 9 mm slot hold the device.
- Chin surface is faceted in the STL. It needs a real spline and a finer STL
  tolerance. The B-rep is smooth.
- Chin ends are boxy and flat. The owner wants them shaped.
- The front curve starts at 20 degrees, not 40, because of the sensor corner.
- The far end ceiling of the chin cavity (24 x 26 at height 110) is a bridge
  in the end pose and is the main print risk.
- The USB tether recess shows on the side wall.
- A swappable underside plate is planned and not built. Indoor would have open
  slots, outdoor a drip edge with angled slots and mesh.
- No battery has been fit checked against the fence.
- The speaker back volume seal around the plug and the lead notch is not
  verified. It needs the test plate item 8.
- Sensor back stop beyond the two cover ribs, a cable clip and a rocker boot
  lip on two sides only are still to do (`report.md`).
- Outdoor site. Shade or sun, and rain on the front or not. Pending the owner.
  Every limit in the table points to shade. The panel stops at 50 °C, charging
  pauses near 45 °C, PETG softens near 62 °C and Sensirion asks for no direct
  sun.
- Kit speaker. Its lead length and whether its back is closed. Read both off
  the part.
- Owner's wall screw head diameter and shank.
- Egypt summer shade temperatures can pass the SEN63C recommended 40 °C. The
  device can still read, but outside the recommended range.
- Condensation outdoors at night. The SEN63C must never see condensing air.
- Insect mesh over the underside openings for outdoor units. Sensirion asks
  for more open area when a mesh is used, no factor is given.
- Pressure. The inside must stay at ambient. The back plate seam vents it. A
  Gore PolyVent XS (M6) is the fallback if the seam is sealed later.
- No UV figure was found for PETG, PLA or the panel. Bambu only says PETG HF
  has "superior" UV resistance.
- Calipers, the same list as the desk stand plus the SEN63C face to rim height.
