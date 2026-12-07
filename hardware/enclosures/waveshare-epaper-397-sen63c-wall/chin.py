# SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth.
"""Chin module and sensor cover, internal frame (X mirrored at the end by parts.py). Import through parts.py."""
import math
import cadquery as cq
import parts as P
from params import *

V = cq.Vector
S2 = math.sqrt(0.5)


def dd(x):
    return CH_D_END + (CH_D_MID - CH_D_END) * (1 - (x / HX) ** 2)


def ctrl(d):
    th = math.radians(CURVE_TH)
    return [(d, CURVE_ZV), (d, CURVE_ZV + CURVE_B), (LIP_Y1 + CURVE_A * math.cos(th), LIP_Z - CURVE_A * math.sin(th)), (LIP_Y1, LIP_Z)]


def bez(Q, t):
    u = 1 - t
    return tuple(u ** 3 * Q[0][k] + 3 * u * u * t * Q[1][k] + 3 * u * t * t * Q[2][k] + t ** 3 * Q[3][k] for k in (0, 1))


def bez_d(Q, t):
    u = 1 - t
    return tuple(3 * (u * u * (Q[1][k] - Q[0][k]) + 2 * u * t * (Q[2][k] - Q[1][k]) + t * t * (Q[3][k] - Q[2][k])) for k in (0, 1))


def inner_pt(Q, t):
    b, d = bez(Q, t), bez_d(Q, t)
    n = math.hypot(*d)
    return (b[0] - WALL * d[1] / n, b[1] + WALL * d[0] / n)    # outward normal is (dz, -dy)/|d|


def edges(x, pts_spec):
    E = []
    for s in pts_spec:
        if s[0] == "l":
            E.append(cq.Edge.makeLine(V(x, *s[1]), V(x, *s[2])))
        elif s[0] == "a":
            E.append(cq.Edge.makeThreePointArc(V(x, *s[1]), V(x, *s[2]), V(x, *s[3])))
        elif s[0] == "b":
            E.append(cq.Edge.makeBezier([V(x, *q) for q in s[1]]))
        else:
            E.append(cq.Edge.makeSpline([V(x, *q) for q in s[1]]))
    return cq.Wire.assembleEdges(E)


def outer_wire(x):
    d = dd(x); r = R_BOT; Q = ctrl(d)
    return edges(x, [("l", (0, 0), (d - r, 0)), ("a", (d - r, 0), (d - r + r * S2, r - r * S2), (d, r)), ("l", (d, r), (d, CURVE_ZV)),
                     ("b", Q), ("l", (LIP_Y1, LIP_Z), (LIP_Y0, LIP_Z)), ("l", (LIP_Y0, LIP_Z), (LIP_Y0, SH_Z0)),
                     ("l", (LIP_Y0, SH_Z0), (0, SH_Z0)), ("l", (0, SH_Z0), (0, 0))])


def inner_wire(x):
    d = dd(x); Q = ctrl(d); zr = SH_Z0 - WALL
    lo, hi = 0.0, 1.0
    for _ in range(50):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if inner_pt(Q, m)[1] < zr else (lo, m)
    tc = (lo + hi) / 2
    pts = [inner_pt(Q, tc * k / 8) for k in range(9)]
    pts[-1] = (pts[-1][0], zr)
    return edges(x, [("l", (WALL, FLOOR_Z1), (d - WALL, FLOOR_Z1)), ("l", (d - WALL, FLOOR_Z1), (d - WALL, CURVE_ZV)),
                     ("s", pts), ("l", pts[-1], (WALL, zr)), ("l", (WALL, zr), (WALL, FLOOR_Z1))])


def loft(fn, xlim, n=15):
    return cq.Workplane("XY").add(cq.Solid.makeLoft([fn(-xlim + 2 * xlim * k / (n - 1)) for k in range(n)], False))


def td_pts(R, t, half):
    """right end teardrop in local (u along the side toward the end, v off the side), mirrored for the left. Returns T1, mid, T2, e"""
    return (-t, 0), (-t + 0.3827 * R, 0.0761 * R), (-t + S2 * R, 0.2929 * R), t - 0.4142 * R


def prism_xz(R, t, zmax=46):
    h = HX
    T1, M, T2, e = td_pts(R, t, h)
    w = cq.Workplane("XZ").workplane(offset=1).moveTo(-h, zmax).lineTo(-h, e)
    w = w.lineTo(-(h + T2[0]), T2[1]).threePointArc((-(h + M[0]), M[1]), (-(h + T1[0]), 0)).lineTo(h + T1[0], 0)
    w = w.threePointArc((h + M[0], M[1]), (h + T2[0], T2[1])).lineTo(h, e).lineTo(h, zmax).close()
    return w.extrude(-52)


def prism_xy(R, t):
    h = HX
    ys = dd(h - t)
    T1, M, T2, e = td_pts(R, t, h)
    f = lambda p: (p[0], ys - p[1])
    w = cq.Workplane("XY").workplane(offset=-1).moveTo(-h, -1).lineTo(h, -1).lineTo(h, ys - e)
    w = w.lineTo(h + T2[0], f(T2)[1]).threePointArc((h + M[0], f(M)[1]), (h + T1[0], ys))
    w = w.lineTo(h + T1[0], 70).lineTo(-(h + T1[0]), 70).lineTo(-(h + T1[0]), ys)
    w = w.threePointArc((-(h + M[0]), f(M)[1]), (-(h + T2[0]), f(T2)[1])).lineTo(-h, ys - e).close()
    return w.extrude(50), ys - e


def inlet_range():
    return (-51.0, DIV_X - DIV_T / 2 - SLOT_MARGIN)


def outlet_range():
    return (DIV_X + DIV_T / 2 + SLOT_MARGIN, RECESS_X1 - 0.6)


def chin_raw():
    box, cyl, cyl_y = P.box, P.cyl, P.cyl_y
    pxy, ye = prism_xy(TD_R_FRONT, TD_R_FRONT)
    outer = loft(outer_wire, HX).intersect(prism_xz(TD_R_BOT, TD_R_BOT)).intersect(pxy)
    k = ye + HX - 2.5 * math.sqrt(2)     # cavity plan chamfer line y + |x| = k
    cxy = cq.Workplane("XY").workplane(offset=-1).polyline([(-54, -1), (54, -1), (54, k - 54), (k - 70, 70), (70 - k, 70), (-54, k - 54)]).close().extrude(50)
    cxz = cq.Workplane("XZ").workplane(offset=1).polyline([(-54, 46), (-54, 8), (-51, 5), (51, 5), (54, 8), (54, 46)]).close().extrude(-52)
    s = outer.cut(loft(inner_wire, HX - WALL).intersect(cxz).intersect(cxy))
    rx = cq.Workplane("XZ").polyline([(-RECESS_X0, -1), (RECESS_X0, -1), (RECESS_X0, 0), (RECESS_X1, SKIRT_Z), (-RECESS_X1, SKIRT_Z), (-RECESS_X0, 0)]).close().extrude(-50)
    ry = cq.Workplane("YZ").polyline([(SKIRT_RIM, -1), (RECESS_YF0, -1), (RECESS_YF0, 0), (RECESS_YF1, SKIRT_Z), (SKIRT_RIM, SKIRT_Z)]).close().extrude(60, both=True)
    s = s.cut(rx.intersect(ry))
    s = s.cut(box(ACCESS_X0, ACCESS_X1, -1, WALL + 0.5, ACCESS_Z0, ACCESS_Z1))
    pw = box(-HX + WALL, HX - WALL, PL_Y0, PL_Y1, FLOOR_Z1 - 0.5, SH_Z0 - WALL)
    sq = OPEN_GROW * 2 + IN_SQ
    pw = pw.cut(box(IN_SQ_X - sq / 2, IN_SQ_X + sq / 2, PL_Y0 - 1, PL_Y1 + 1, IN_SQ_Z - sq / 2, IN_SQ_Z + sq / 2))
    pw = pw.cut(cyl_y(IN_RND_X, IN_RND_Z, PL_Y0 - 1, PL_Y1 + 1, IN_RND_D + 2 * OPEN_GROW))
    pw = pw.cut(cyl_y(OUT_X, OUT_Z, PL_Y0 - 1, PL_Y1 + 1, OUT_D + 2 * OPEN_GROW))
    dv = box(DIV_X - DIV_T / 2, DIV_X + DIV_T / 2, PL_Y0, 50, FLOOR_Z1 - 0.5, SH_Z0 - WALL)
    s = s.union(pw.union(dv).intersect(outer))
    for x0, x1 in inlet_range(), outlet_range():
        for j in range(int((x1 - x0 - SLOT_W) // SLOT_P) + 1):
            xa = x0 + j * SLOT_P
            s = s.cut(box(xa, xa + SLOT_W, SLOT_Y0, SLOT_Y1, SKIRT_Z - 0.1, FLOOR_Z1 + 0.1))
    # speaker pocket, a sealed cap that runs back to the chin back wall as a loading tunnel.
    # The speaker slides in from the back and speaker_plug closes the tunnel, so the back volume stays sealed.
    hx, hy = SP_L / 2 + SP_CLR + SP_CAP_T, SP_W / 2 + SP_CLR + SP_CAP_T
    zt = FLOOR_Z1 + SP_FOAM + SP_H + SP_CLR
    s = s.union(box(SP_X - hx, SP_X + hx, WALL - 0.5, SP_Y + hy, FLOOR_Z1 - 0.5, zt + SP_CAP_T))
    s = s.cut(box(SP_X - hx + SP_CAP_T, SP_X + hx - SP_CAP_T, -1, SP_Y + hy - SP_CAP_T, FLOOR_Z1, zt))
    # lead notch in the tunnel roof, under the roof cable hole
    s = s.cut(box(SPK_LEAD_X - SPK_LEAD_W / 2, SPK_LEAD_X + SPK_LEAD_W / 2, WALL, SP_Y - SP_W / 2 - SP_CLR - SPK_PLUG_GAP, zt - 0.1, zt + SP_CAP_T + 0.1))
    for dx, dy in [(0, 0)] + [(SP_PITCH * math.cos(math.radians(60 * a)), SP_PITCH * math.sin(math.radians(60 * a))) for a in range(6)]:
        s = s.cut(cyl(SP_X + dx, SP_Y + dy, SKIRT_Z - 1, FLOOR_Z1 + 0.5, SP_HOLE_D))
    for x in ROD_X:
        s = s.union(cyl(x, ROD_Y, SKIRT_Z, SH_Z0, TUBE_OD))
    for x in ROD_X:      # collar pocket open through the roof. The rod drops in from above before the shell goes on,
        # the shell floor then retains the collar and leaves ROD_STROKE of travel up to the key
        s = s.union(cyl(x, ROD_Y, COLLAR_Z0 - 1.5, SH_Z0 - WALL, COLLAR_D + 2.5))
        s = s.cut(cyl(x, ROD_Y, COLLAR_Z0, SH_Z0 + 1, COLLAR_D + 0.4))
        s = s.cut(cyl(x, ROD_Y, -1, SH_Z0 + 1, TUBE_ID))
    for x in CAB_X:
        s = s.cut(box(x - CAB_W / 2, x + CAB_W / 2, CAB_Y - CAB_L / 2, CAB_Y + CAB_L / 2, SH_Z0 - WALL - 1, SH_Z0 + 1))
    z1 = SH_Z0 + WALL
    top = z1 + TAB_GAP + TAB_LIP + 0.5
    for x in HOOK_X:
        prof = [(TAB_Y0, SH_Z0 - 2.0), (TAB_Y1, SH_Z0 - 2.0), (TAB_Y1, top), (TAB_Y0, top), (TAB_Y0 - TAB_LIP, z1 + TAB_GAP + 0.01), (TAB_Y0, z1 + TAB_GAP + TAB_LIP)]
        s = s.union(cq.Workplane("YZ").workplane(offset=x - (HOOK_SLOT_W - 0.6) / 2).polyline(prof).close().extrude(HOOK_SLOT_W - 0.6))
    return s.clean()


def chin_cover_raw():
    """flat cover for the sensor loading hole, Y 0 to 2, two snap fingers along Z, two ribs, a cable notch"""
    box = P.box
    x0, x1, z0, z1 = ACCESS_X0 + COVER_CLR, ACCESS_X1 - COVER_CLR, ACCESS_Z0 + COVER_CLR, ACCESS_Z1 - COVER_CLR
    cx = CAB_X[0]
    c = box(x0, x1, 0, WALL, z0, z1).cut(box(cx - CAB_W / 2, cx + CAB_W / 2, -1, 3, z1 - COVER_NOTCH_D, z1 + 1))
    zr = z0 + 2.5
    zc = zr + COVER_FL
    ztip = zc + 3.0
    for sx in (-1, 1):
        xe = x0 if sx < 0 else x1
        si = -sx
        t = COVER_FT
        c = c.cut(box(*sorted((xe + si * t, xe + si * (t + 1.0))), -1, 3, zr, ztip + 1.0))
        c = c.cut(box(*sorted((xe, xe + si * (t + 1.0))), -1, 3, ztip, ztip + 1.0))
        q = xe + sx * (COVER_TOOTH + 0.3)
        poly = [(xe + si * t, 2.0), (xe, 2.0), (q, 2.0 + COVER_TOOTH + 0.3), (q, 3.8), (xe + si * 0.4, 4.6), (xe + si * t, 4.6)]
        tooth = cq.Workplane("XY").workplane(offset=zc - 2.8).polyline(poly).close().extrude(5.6)
        c = c.union(tooth)
    for x in COVER_RIB_X:
        c = c.union(box(x - 1.5, x + 1.5, WALL - 0.1, SENS_Y0, z0 + 6, z1 - 6))
    return c.clean()


def speaker_plug_raw():
    """plug for the speaker loading tunnel, Y 0 to the speaker back, a lead groove on top under the roof notch"""
    box = P.box
    hx = SP_L / 2 + SP_CLR - SPK_PLUG_CLR_X
    zt = FLOOR_Z1 + SP_FOAM + SP_H + SP_CLR
    y1 = SP_Y - SP_W / 2 - SP_CLR - SPK_PLUG_GAP
    p = box(SP_X - hx, SP_X + hx, 0, y1, FLOOR_Z1 + SPK_PLUG_CLR_Z, zt - SPK_PLUG_CLR_Z)
    return p.cut(box(SPK_LEAD_X - SPK_LEAD_W / 2, SPK_LEAD_X + SPK_LEAD_W / 2, -1, y1 + 1, zt - SPK_PLUG_CLR_Z - SPK_LEAD_D, zt)).clean()
