# SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth.
"""Every number of the wall device. Tags: SPEC (SPEC-v1.md), call (my decision), ASSUMED.
Internal frame X right, Y out of the wall (0 = wall face), Z up. Units mm.
parts.mir mirrors every part across X 0 at the end, so in the exported device frame CAD +X is the viewer's left."""
import math

# ---- overall
W = 112.0            # SPEC width
HX = W / 2
WALL = 2.0           # SPEC
SH_Z0, SH_Z1, SH_D = 34.0, 104.0, 17.0     # SPEC shell Z range and depth
LIP = 1.5            # SPEC front lip
R_CORNER = 10.0      # SPEC front view corners
CH_FRONT = 1.5       # SPEC front perimeter chamfer
R_BACK = 1.5         # call, SPEC says R5 but a 2.0 wall plus a back plate cannot take it
BP_CLR = 0.3         # SPEC back plate clearance

# ---- shell openings
WIN_W, WIN_H, WIN_R = 88.4, 53.84, 2.5     # SPEC
WIN_Z0 = 41.69                             # SPEC
WIN_ZC = WIN_Z0 + WIN_H / 2
ROCK_X0, ROCK_X1, ROCK_Y0, ROCK_Y1 = 17.6, 34.6, 6.0, 12.5   # SPEC (centre 26.1, 17 long)
USB_ZC, USB_Y, USB_H, USB_DEEP = 68.5, 9.88, 13.5, 7.5       # SPEC
USB_REC_Z, USB_REC_Y, USB_REC_D = 17.5, 11.5, 1.2            # SPEC (17.5 along Z, 11.5 along Y)
PEG_Z = USB_ZC + USB_REC_Z / 2 + 5.5       # call peg hole above the recess
PEG_D, PEG_DEPTH = 4.0, 1.6                # SPEC D, call blind depth
ROD_X = (21.03, 31.03)                     # SPEC
ROD_Y = 10.35                              # SPEC
ROD_HOLE_D = 4.4                           # SPEC
CAB_X = (-20.0, 38.0)                      # SPEC
CAB_Y = 4.0                                # SPEC
CAB_W, CAB_L = 6.0, 4.0                    # SPEC (X by Y)
HOOK_X = (-40.0, 47.0)                     # call, 47 not 46 to keep 1.5 off the X 38 cable hole
HOOK_SLOT_W, HOOK_SLOT_L = 10.0, 3.0       # SPEC
HOOK_SLOT_Y0 = 12.0                        # SPEC

# ---- keyhole blocks (SPEC), extended to the side wall by call
# hz is where the screw sits when the device hangs. The head enters the head hole
# KH_SLOT_L lower and the device slides down, so the slot runs UP from the head hole.
KB_L = dict(x0=-52.6, x1=-39.6, z0=70.5, z1=90.5, hx=-46.1, hz=86.5)
KB_R = dict(x0=23.1, x1=39.1, z0=79.5, z1=99.5, hx=31.1, hz=95.5)
KB_DEPTH, KB_SKIN = 6.8, 2.0
KH_HEAD, KH_SLOT_W, KH_SLOT_L = 9.5, 4.8, 9.0
KH_POCKET_W, KH_POCKET_Y1 = 10.4, 5.6
KH_POCKET_BELOW, KH_POCKET_ABOVE = 0.5, 0.3   # call, pocket clearance below the head hole and above the seated head

# ---- snap windows
SNAP_WIN_Z, SNAP_WIN_Y0, SNAP_WIN_Y1 = 6.0, 2.5, 4.5   # SPEC
SNAP_CATCH = 1.0                           # SPEC
# back plate snap fingers in the internal frame (mirrored at the end).
# side (+1/-1), window centre Z, root direction, finger thickness, root to catch centre
SNAP_ARMS = [(1, 50.0, +1, 1.6, 15.0), (1, 90.0, -1, 1.6, 15.0),     # call
             (-1, 50.0, -1, 0.9, 10.0), (-1, 66.0, -1, 0.9, 10.0)]   # round 2 call, left upper moved below the keyhole block
SNAP_DEFLECT = 0.9                         # call, catch 1.0 less 0.1 play
PETG_EL = 0.05                             # SPEC
STRAIN_MAX = PETG_EL / 2 * 0.6             # SPEC 1.5 percent

# ---- chin
CH_Z1 = 34.0                               # SPEC
CH_D_END, CH_D_MID = 40.0, 42.0            # round 2 call (was 38, 40), the curve needs the room
R_BOT = 4.0                                # SPEC
SKIRT_Z, SKIRT_RIM = 3.0, 2.0              # SPEC
FLOOR_Z1 = 5.0                             # SPEC
SENS_X0, SENS_L, SENS_H, SENS_Z0 = -52.5, 55.4, 25.7, 5.5   # SPEC
SENS_Y0, SENS_Y1 = 6.0, 27.8               # SPEC
PL_Y0, PL_Y1 = 28.4, 30.0                  # SPEC plenum wall
DIV_X = -23.5                              # SPEC
DIV_T = 1.6                                # SPEC
OPEN_GROW = 0.75                           # SPEC
IN_SQ, IN_RND_D = 7.0, 6.0                 # SPEC sensor square inlet side and round inlet diameter
IN_SQ_X, IN_SQ_Z = -45.8, 24.9              # round 2, sensor flipped, square Z 21.4 to 28.4 (x mirrored at the end)
IN_RND_X, IN_RND_Z = -45.8, 13.0              # round 2, Z = 31.2 - 18.2
OUT_X, OUT_Z, OUT_D = -10.1, 18.4, 20.5        # round 2, Z = 31.2 - 12.8
SLOT_W, SLOT_P, SLOT_Y0, SLOT_Y1, SLOT_MARGIN = 2.4, 3.6, 30.6, 37.4, 2.4   # SPEC, Y1 was 35.4, round 2 call for air area
SP_L, SP_W, SP_H, SP_X, SP_Y = 10.5, 14.9, 4.5, 45.0, 14.0    # SPEC
SP_FOAM, SP_CAP_T, SP_CLR = 0.5, 1.2, 0.2
SP_HOLE_D, SP_PITCH = 1.6, 3.0             # SPEC
SPK_PLUG_CLR_X, SPK_PLUG_CLR_Z = 0.1, 0.15 # call, speaker loading plug, snug in X
SPK_PLUG_GAP = 0.2                         # call, plug end to speaker back
SPK_LEAD_X, SPK_LEAD_W, SPK_LEAD_D = 40.5, 3.0, 1.2   # call, lead groove on the plug and notch in the pocket roof, under the X 38 roof hole
TUBE_OD, TUBE_ID = 7.0, 4.6                # SPEC
ACCESS_X0, ACCESS_X1 = -52.6, 3.3          # call, sensor loading hole in the chin back wall
ACCESS_Z0, ACCESS_Z1 = 5.2, 31.8           # call
LIP_Y0, LIP_Y1, LIP_Z = 17.2, 18.0, 38.5   # round 2, lip over the shell front, 0.2 gap, tip 0.8 thick
CURVE_ZV, CURVE_TH, CURVE_A, CURVE_B = 20.0, 20.0, 12.0, 9.0   # call, 40 deg start cannot clear the sensor corner, see report
TD_R_BOT, TD_R_FRONT = 10.0, 8.0           # SPEC round 2, teardrop radii on the end faces
COVER_CLR = 0.3                            # call
COVER_FT, COVER_FL, COVER_TOOTH = 1.2, 13.0, 1.0   # call finger thickness, root to tooth, tooth depth
COVER_RIB_X = (-38.0, -5.0)                # call, keeps X -20 free for the cable
COVER_NOTCH_D = 3.5                        # call, cable notch depth at the cover top, width CAB_W at CAB_X[0]
RECESS_X0, RECESS_X1 = 44.0, 51.1          # call, skirt recess half width at Z 0 and Z 3 (2 rim, follows the R10 corner)
RECESS_YF0, RECESS_YF1 = 34.0, 37.6        # call, skirt recess front edge at Z 0 and Z 3 (clears the R4 round, passes the slots)
POCKET_UP = 1.0                            # call, rectangle part above the head hole centre before the 45 degree point

# ---- hook tabs on the chin (call from SPEC catch 1.0)
TAB_Y0, TAB_Y1 = 12.5, 14.1
TAB_LIP = 1.0
TAB_GAP = 0.2

# ---- back plate
PL_T = 2.0                                 # SPEC
STUDS = [(2.7, 2.7), (96.8, 2.7), (2.7, 57.3), (96.8, 57.3)]   # SPEC board frame
BX0, BZ0 = 52.92, 38.5                     # SPEC board to device
CUP_OD, CUP_ID, CUP_Y1 = 8.0, 5.0, 6.85    # SPEC
FENCE_H, FENCE_T = 1.2, 1.2                # SPEC height, call width
PACK = (13.5, 75.0, 12.5, 53.5)            # SPEC bx0 bx1 by0 by1
PACK_PLAY = 0.5

# ---- small parts
ROD_D, ROD_Z0, ROD_Z1 = 4.2, 3.0, 37.3     # SPEC
COLLAR_D, COLLAR_L = 6.5, 1.5              # SPEC
ROD_STROKE = 1.0                           # call, collar top to the shell floor. 0.51 tip gap plus key travel (ASSUMED 0.3) plus margin
COLLAR_Z1 = CH_Z1 - ROD_STROKE             # collar top at rest
COLLAR_Z0 = COLLAR_Z1 - COLLAR_L
BOOT_OVER, BOOT_T = 2.0, 1.2               # SPEC
LEVER_Z = 100.91                           # measured on the vendor board STEP, rocker top
PLUG_W, PLUG_D = 13.1, 7.1                 # SPEC
PLUG_LEN = 1.4                             # call
FLANGE_Z, FLANGE_Y, FLANGE_T = 17.0, 11.0, 1.8   # SPEC 1.0, call 1.8 so it prints on the bed with the strap and sits 0.6 proud
RIB = 0.5                                  # SPEC
TETHER_W, PEG_PEG_D = 3.0, 4.0             # SPEC

