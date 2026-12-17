# SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth.
"""One function per part. name() is in the device frame, name_print() is in its print pose."""
import math
import cadquery as cq
from params import *

V = cq.Vector

def box(x0, x1, y0, y1, z0, z1):
    return cq.Workplane("XY").box(x1 - x0, y1 - y0, z1 - z0, centered=False).translate((x0, y0, z0))

def cyl(x, y, z0, z1, d):          # axis Z
    return cq.Workplane("XY").workplane(offset=z0).center(x, y).circle(d / 2).extrude(z1 - z0)

def cyl_y(x, z, y0, y1, d):        # axis Y
    return cq.Workplane("XZ").workplane(offset=-y0).center(x, z).circle(d / 2).extrude(-(y1 - y0))

def cyl_x(y, z, x0, x1, d):        # axis X
    return cq.Workplane("YZ").workplane(offset=x0).center(y, z).circle(d / 2).extrude(x1 - x0)

def place(wp, rot, axis, move=(0, 0, 0)):
    """rotate about an axis through the origin then normalise so the bbox min is at 0,0,0 plus move"""
    s = wp.val().rotate(V(0, 0, 0), V(*axis), rot)
    b = s.BoundingBox()
    return cq.Workplane("XY").add(s.translate(V(move[0] - b.xmin, move[1] - b.ymin, move[2] - b.zmin)))

# shell
KEYS = (KB_L, KB_R)

def shell():
    o = box(-HX, HX, 0, SH_D, SH_Z0, SH_Z1).edges("|Y").edges(">Z").fillet(R_CORNER)
    o = o.faces(">Y").chamfer(CH_FRONT)
    o = o.faces("<Y").edges(cq.selectors.BoxSelector((-60, -1, SH_Z0 + 1), (60, 1, 110))).fillet(R_BACK)
    cav = box(-HX + WALL, HX - WALL, -1, SH_D - LIP, SH_Z0 + WALL, SH_Z1 - WALL).edges("|Y").edges(">Z").fillet(R_CORNER - WALL)
    s = o.cut(cav)
    # keyhole blocks, fused to the side wall or the top wall (call)
    kb_l = box(-HX + 1, KB_L["x1"], 0, KB_DEPTH, KB_L["z0"], KB_L["hz"] + POCKET_UP + 5.2 + 1.5)
    kb_r = box(KB_R["x0"], KB_R["x1"], 0, KB_DEPTH, KB_R["z0"], SH_Z1 - 1)
    s = s.union(kb_l).union(kb_r)
    for k in KEYS:
        hx, hz = k["hx"], k["hz"]          # hz is the seated screw, the head enters KH_SLOT_L lower
        he = hz - KH_SLOT_L
        s = s.cut(cyl_y(hx, he, -1, KB_SKIN, KH_HEAD))
        s = s.cut(box(hx - KH_SLOT_W / 2, hx + KH_SLOT_W / 2, -1, KB_SKIN, he, hz))
        s = s.cut(cyl_y(hx, hz, -1, KB_SKIN, KH_SLOT_W))
        # undercut pocket behind the skin, from below the head hole to above the seated head.
        # Printed face down its ceiling is the skin, a bridge, so no teardrop is needed.
        hw = KH_POCKET_W / 2
        s = s.cut(box(hx - hw, hx + hw, KB_SKIN, KH_POCKET_Y1, he - KH_HEAD / 2 - KH_POCKET_BELOW, hz + KH_HEAD / 2 + KH_POCKET_ABOVE))
    # openings
    s = s.cut(box(-WIN_W / 2, WIN_W / 2, SH_D - LIP - 1, SH_D + 1, WIN_Z0, WIN_Z0 + WIN_H).edges("|Y").fillet(WIN_R))
    s = s.cut(box(ROCK_X0, ROCK_X1, ROCK_Y0, ROCK_Y1, SH_Z1 - WALL - 2.5, SH_Z1 + 1))
    s = s.cut(box(-HX - 1, -HX + WALL + 1, USB_Y - USB_DEEP / 2, USB_Y + USB_DEEP / 2, USB_ZC - USB_H / 2, USB_ZC + USB_H / 2))
    s = s.cut(box(-HX - 1, -HX + USB_REC_D, USB_Y - USB_REC_Y / 2, USB_Y + USB_REC_Y / 2, USB_ZC - USB_REC_Z / 2, USB_ZC + USB_REC_Z / 2))
    s = s.cut(cyl_x(USB_Y, PEG_Z, -HX - 1, -HX + PEG_DEPTH, PEG_D))
    for x in ROD_X:
        s = s.cut(cyl(x, ROD_Y, SH_Z0 - 1, SH_Z0 + WALL + 1, ROD_HOLE_D))
    for x in CAB_X:
        s = s.cut(box(x - CAB_W / 2, x + CAB_W / 2, CAB_Y - CAB_L / 2, CAB_Y + CAB_L / 2, SH_Z0 - 1, SH_Z0 + WALL + 1))
    for x in HOOK_X:
        s = s.cut(box(x - HOOK_SLOT_W / 2, x + HOOK_SLOT_W / 2, HOOK_SLOT_Y0, HOOK_SLOT_Y0 + HOOK_SLOT_L, SH_Z0 - 1, SH_Z0 + WALL + 1))
    for sx, zc, *_ in SNAP_ARMS:
        x0, x1 = sorted((sx * (HX - WALL - 0.1), sx * (HX + 1)))
        s = s.cut(box(x0, x1, SNAP_WIN_Y0, SNAP_WIN_Y1, zc - SNAP_WIN_Z / 2, zc + SNAP_WIN_Z / 2))
    return s.clean()

def shell_print():       # front on the bed
    return place(shell(), -90, (1, 0, 0))

# push rod
def push_rod(x=ROD_X[0]):
    r = cyl(x, ROD_Y, ROD_Z0, ROD_Z1, ROD_D)
    return r.union(cyl(x, ROD_Y, COLLAR_Z0, COLLAR_Z1, COLLAR_D))

def push_rod_print():   # upright as on the plate, tip up, so the round rod never rests on a line contact
    return place(push_rod(), 0, (0, 0, 1))

# back plate

def snap_strain():
    """cantilever, rectangular section, end deflection. strain = 1.5 t d / L^2, worst arm"""
    return max(1.5 * t * SNAP_DEFLECT / L ** 2 for _, _, _, t, L in SNAP_ARMS)

def back_plate():
    px = HX - WALL - BP_CLR
    z0, z1 = SH_Z0 + WALL + BP_CLR, SH_Z1 - WALL - BP_CLR
    p = box(-px, px, 0, PL_T, z0, z1).edges("|Y").edges(">Z").fillet(R_CORNER - WALL - BP_CLR)
    notches = [box(-HX - 1, KB_L["x1"] + BP_CLR, -1, 10, KB_L["z0"] - BP_CLR, KB_L["hz"] + POCKET_UP + 5.2 + 1.5 + BP_CLR),
               box(KB_R["x0"] - BP_CLR, KB_R["x1"] + BP_CLR, -1, 10, KB_R["z0"] - BP_CLR, SH_Z1)]
    for n in notches:
        p = p.cut(n)
    zones = []
    for sx, zc, d, t, arm_l in SNAP_ARMS:
        tip = zc - d * SNAP_WIN_Z / 2
        zr = zc + d * arm_l
        zlo, zhi = sorted((tip, zr))
        xo, xi = sx * px, sx * (px - t)
        xs = sorted((xi, xi - sx * 1.0))
        p = p.cut(box(xs[0], xs[1], -1, PL_T + 1, *sorted((zr, tip - d * 1.0))))   # inner slot
        xt = sorted((xi - sx * 1.0, sx * (px + 1)))
        p = p.cut(box(xt[0], xt[1], -1, PL_T + 1, *sorted((tip, tip - d * 1.0))))   # tip gap
        zones.append(box(*sorted((xi - sx * 1.0, sx * (px + 2))), -1, 10, zlo - 1.0, zhi + 1.0))
        a = sorted((xi, xo))
        p = p.union(box(a[0], a[1], 0, SNAP_WIN_Y1 - 0.1, *sorted((tip, tip + d * 5.6))))   # raised tip
        b = sorted((xo, sx * (HX - WALL + SNAP_CATCH - 0.2)))
        p = p.union(box(b[0], b[1], SNAP_WIN_Y0 + 0.1, SNAP_WIN_Y1 - 0.1, *sorted((tip + d * 0.2, tip + d * 5.4))))
    clip = box(-px, px, 0, 10, z0, z1).edges("|Y").edges(">Z").fillet(R_CORNER - WALL - BP_CLR)
    for bx, by in STUDS:
        x, z = bx - BX0, by + BZ0
        cup = cyl_y(x, z, PL_T, CUP_Y1, CUP_OD).cut(cyl_y(x, z, PL_T, CUP_Y1 + 1, CUP_ID))
        for n in notches + zones:
            cup = cup.cut(n)
        p = p.union(cup.intersect(clip))
    px0, px1, pz0, pz1 = PACK[0] - BX0, PACK[1] - BX0, PACK[2] + BZ0, PACK[3] + BZ0
    g = PACK_PLAY
    ring = box(px0 - g - FENCE_T, px1 + g + FENCE_T, PL_T - 0.1, PL_T + FENCE_H, pz0 - g - FENCE_T, pz1 + g + FENCE_T)
    ring = ring.cut(box(px0 - g, px1 + g, 0, 9, pz0 - g, pz1 + g))
    for n in notches:
        ring = ring.cut(n)
    return p.union(ring).clean()

def back_plate_print():
    return place(back_plate(), 90, (1, 0, 0))

# TPU parts
def rocker_boot():
    cx = (ROCK_X0 + ROCK_X1) / 2
    cy = (ROCK_Y0 + ROCK_Y1) / 2
    ztop = SH_Z1
    cap = box(ROCK_X0 - BOOT_OVER, ROCK_X1 + BOOT_OVER, ROCK_Y0 - BOOT_OVER, ROCK_Y1 + BOOT_OVER, ztop, ztop + BOOT_T).edges("|Z").fillet(1.5)
    c = 0.2
    ring = box(ROCK_X0 + c, ROCK_X1 - c, ROCK_Y0 + c, ROCK_Y1 - c, ztop - WALL - 0.8, ztop)
    ring = ring.cut(box(ROCK_X0 + c + 1.0, ROCK_X1 - c - 1.0, ROCK_Y0 + c + 1.0, ROCK_Y1 - c - 1.0, ztop - WALL - 1, ztop + 1))
    lip = box(ROCK_X0 - 0.5, ROCK_X1, ROCK_Y0, ROCK_Y1 + 0.5, ztop - WALL - 0.8, ztop - WALL - 0.3)
    lip = lip.cut(box(ROCK_X0 + c + 1.0, ROCK_X1 - c - 1.0, ROCK_Y0 + c + 1.0, ROCK_Y1 - c - 1.0, ztop - WALL - 1, ztop))
    nub = cyl(cx, cy, LEVER_Z + 0.3, ztop + 0.1, 3.0)
    return cap.union(ring).union(lip).union(nub)

def rocker_boot_print():
    return place(rocker_boot(), 180, (1, 0, 0))

def usb_plug():
    xr = -HX + USB_REC_D                      # recess floor, X -54.8
    xo = xr - FLANGE_T                        # flange outer face
    fl = box(xo, xr, USB_Y - FLANGE_Y / 2, USB_Y + FLANGE_Y / 2, USB_ZC - FLANGE_Z / 2, USB_ZC + FLANGE_Z / 2).edges("|X").fillet(1.0)
    body = box(xr - 0.1, xr + PLUG_LEN, USB_Y - PLUG_D / 2, USB_Y + PLUG_D / 2, USB_ZC - PLUG_W / 2, USB_ZC + PLUG_W / 2)
    s = fl.union(body)
    for dy in (-1.5, 1.5):
        for sz in (-1, 1):
            zz = USB_ZC + sz * (PLUG_W / 2 + RIB / 2 - 0.05)
            s = s.union(box(xr, xr + PLUG_LEN, USB_Y + dy - 0.5, USB_Y + dy + 0.5, zz - RIB / 2, zz + RIB / 2))
    for sy in (-1, 1):
        yy = USB_Y + sy * (PLUG_D / 2 + RIB / 2 - 0.05)
        s = s.union(box(xr, xr + PLUG_LEN, yy - RIB / 2, yy + RIB / 2, USB_ZC - 0.5, USB_ZC + 0.5))
    strap = box(xo, -HX, USB_Y - TETHER_W / 2, USB_Y + TETHER_W / 2, USB_ZC + FLANGE_Z / 2 - 1.5, PEG_Z)
    head = cyl_x(USB_Y, PEG_Z, xo, -HX, 7.0)
    peg = cyl_x(USB_Y, PEG_Z, -HX, -HX + PEG_DEPTH - 0.2, PEG_PEG_D)
    return s.union(strap).union(head).union(peg)

def usb_plug_print():
    return place(usb_plug(), 90, (0, 1, 0))


# round 2, the device is right handed. Everything above is built in the internal frame, then mirrored across X 0.
import chin as _chin


def mir(wp):
    return cq.Workplane("XY").add(wp.val().mirror("YZ"))


def _mirrored(f):
    def g(*a, **k):
        return mir(f(*a, **k))
    return g


chin = _mirrored(_chin.chin_raw)
chin_cover = _mirrored(_chin.chin_cover_raw)
speaker_plug = _mirrored(_chin.speaker_plug_raw)
for _n in ("shell", "back_plate", "push_rod", "rocker_boot", "usb_plug"):
    globals()[_n] = _mirrored(globals()[_n])


def chin_print():        # on its end, the device +X end face on the bed
    return place(chin(), 90, (0, 1, 0))


def chin_cover_print():  # flat, inside face up
    return place(chin_cover(), 90, (1, 0, 0))


def speaker_plug_print():  # on its outer face, the groove side is a short wall
    return place(speaker_plug(), 90, (1, 0, 0))
