# SPDX-License-Identifier: CC-BY-4.0. Copyright Walkthru.Earth.
"""Build every part, check and export. Run: uvx --quiet --python 3.13 --with cadquery==2.8.0 python -I build.py [--render]
--render also makes the PNGs with text-to-cad in the pixi cad env. It starts the cad server when it is down and stops it after."""
import os, sys, subprocess, math, itertools, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cadquery as cq

CQ_PIN = "2.8.0"     # keep equal to the version in every copy of the run command
if cq.__version__ != CQ_PIN:
    sys.exit(f"cadquery {cq.__version__} found, this build is pinned to {CQ_PIN}. "
             f"Run uvx --quiet --python 3.13 --with cadquery=={CQ_PIN} python -I build.py")
from params import *
import parts as P

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))
OUT = REPO + "/artifacts/enclosures/waveshare-epaper-397-sen63c-wall"
# Vendor STEP files stay outside git and are never copied. Default is the desk stand's ignored vendor folder,
# OPENSENSOR_VENDOR_DIR points at another folder that holds the same two files.
VEND = os.environ.get("OPENSENSOR_VENDOR_DIR", REPO + "/artifacts/enclosures/waveshare-epaper-397-sen63c/vendor")
VEND_FILES = ("waveshare-epaper-397.stp", "sen6x.step")


def bb(s):
    b = s.BoundingBox()
    return [round(v, 2) for v in (b.xmin, b.xmax, b.ymin, b.ymax, b.zmin, b.zmax)]


PARTS = {  # name: (device solid, print solid)
    "shell": (P.shell(), P.shell_print()),
    "chin": (P.chin(), P.chin_print()),
    "back_plate": (P.back_plate(), P.back_plate_print()),
    "push_rod_a": (P.push_rod(ROD_X[0]), P.push_rod_print()),
    "push_rod_b": (P.push_rod(ROD_X[1]), P.push_rod_print()),
    "rocker_boot": (P.rocker_boot(), P.rocker_boot_print()),
    "usb_plug": (P.usb_plug(), P.usb_plug_print()),
    "chin_cover": (P.chin_cover(), P.chin_cover_print()),
    "speaker_plug": (P.speaker_plug(), P.speaker_plug_print()),
}
TPU = ("rocker_boot", "usb_plug")


def overhangs(wp, limit=0.7075):
    """clusters of faces tilted past 45 degrees from vertical facing the bed, print pose, Z up"""
    verts, tris = wp.val().tessellate(0.05, 0.2)
    par = {}

    def find(a):
        while par.setdefault(a, a) != a:
            par[a] = par[par[a]]; a = par[a]
        return a
    sel = []
    for t in tris:
        p = [verts[i] for i in t]
        u = (p[1].x - p[0].x, p[1].y - p[0].y, p[1].z - p[0].z); v = (p[2].x - p[0].x, p[2].y - p[0].y, p[2].z - p[0].z)
        n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
        ln = math.sqrt(sum(c * c for c in n))
        if ln < 1e-9:
            continue
        zc = sum(q.z for q in p) / 3
        if n[2] / ln < -limit and zc > 0.05:
            sel.append((t, p, ln / 2))
            keys = [tuple(round(c, 2) for c in (q.x, q.y, q.z)) for q in p]
            for k in keys[1:]:
                par[find(keys[0])] = find(k)
    cl = {}
    for t, p, a in sel:
        k = find(tuple(round(c, 2) for c in (p[0].x, p[0].y, p[0].z)))
        c = cl.setdefault(k, dict(a=0, x=[1e9, -1e9], y=[1e9, -1e9], z=[1e9, -1e9]))
        c["a"] += a
        for q in p:
            for ax, val in (("x", q.x), ("y", q.y), ("z", q.z)):
                c[ax][0] = min(c[ax][0], val); c[ax][1] = max(c[ax][1], val)
    res = []
    for c in cl.values():
        dx, dy = c["x"][1] - c["x"][0], c["y"][1] - c["y"][0]
        res.append((round(c["a"], 1), round(dx, 1), round(dy, 1), round(c["z"][0], 1), round(min(dx, dy), 1)))
    return sorted(res, reverse=True)


def vendor():
    for f in VEND_FILES:
        if not os.path.isfile(os.path.join(VEND, f)):
            sys.exit(f"vendor file {f} is missing in {VEND}. Set OPENSENSOR_VENDOR_DIR to the folder that holds {', '.join(VEND_FILES)}.")
    b = cq.importers.importStep(os.path.join(VEND, VEND_FILES[0])).val()
    O = cq.Vector(0, 0, 0)    # round 2, proper rotations only. board x = 52.92 - bx, y = 12.65 + bz, z = by + 38.5
    b = b.rotate(O, cq.Vector(1, 0, 0), 90).rotate(O, cq.Vector(0, 0, 1), 180).translate(cq.Vector(BX0, 12.65, BZ0))
    # sensor turned 180 about Y, inlet end at X 52.5, Z = 31.2 - sheet y
    s = cq.importers.importStep(os.path.join(VEND, VEND_FILES[1])).val().rotate(O, cq.Vector(0, 1, 0), 180).translate(cq.Vector(24.9, 6.5, 18.4))
    return {"board": b, "sensor": s}


def fit(vend):
    rows = []
    for vn, vs in vend.items():
        vb = vs.BoundingBox()
        for pn, (dev, _) in PARTS.items():
            ps = dev.val()
            try:
                dist = vs.distance(ps)
            except Exception:
                dist = float("nan")
            vol = 0.0
            pb = ps.BoundingBox()
            if not (pb.xmax < vb.xmin or pb.xmin > vb.xmax or pb.ymax < vb.ymin or pb.ymin > vb.ymax or pb.zmax < vb.zmin or pb.zmin > vb.zmax):
                try:
                    vol = vs.intersect(ps).Volume()
                except Exception:
                    vol = float("nan")
            rows.append((vn, pn, round(vol, 2), round(dist, 3)))
    return rows


def pairs():
    """interference between printed parts in the device frame"""
    rows = []
    for (an, (a, _)), (bn, (c, _)) in itertools.combinations(PARTS.items(), 2):
        try:
            v = a.val().intersect(c.val()).Volume()
        except Exception:
            v = float("nan")
        try:
            d = a.val().distance(c.val())
        except Exception:
            d = float("nan")
        rows.append((an, bn, round(v, 2), round(d, 3)))
    return rows


def net_areas():
    chin = P.mir(PARTS["chin"][0])     # boxes below are in the internal frame
    out = {}
    for nm, (x0, x1) in (("inlet", (-54, DIV_X - DIV_T / 2)), ("outlet", (DIV_X + DIV_T / 2, 54))):
        thin = P.box(x0, x1, SLOT_Y0, SLOT_Y1, 3.5, 4.5)       # 1 mm thick, so volume equals area
        out["slots " + nm] = round(thin.val().Volume() - thin.intersect(chin).val().Volume(), 1)
        wall = P.box(x0, x1, PL_Y0 + 0.2, PL_Y0 + 1.2, FLOOR_Z1, CH_Z1 - WALL)
        out["plenum wall " + nm] = round(wall.val().Volume() - wall.intersect(chin).val().Volume(), 1)
    return out


def export_all():
    for n, (dev, prn) in PARTS.items():
        cq.exporters.export(prn, f"{OUT}/{n}.step")
        cq.exporters.export(prn, f"{OUT}/{n}.stl", tolerance=0.01, angularTolerance=0.05)   # SKILL.md curved part rule
    assy = cq.Assembly(name="wall_device")
    col = {"shell": (0.85, 0.85, 0.82), "chin": (0.7, 0.8, 0.9), "back_plate": (0.9, 0.7, 0.5), "rocker_boot": (0.2, 0.2, 0.2), "usb_plug": (0.2, 0.2, 0.2)}
    for n, (dev, _) in PARTS.items():
        assy.add(dev, name=n, color=cq.Color(*col.get(n, (0.7, 0.7, 0.75))))
    assy.export(f"{OUT}/assembly.step")
    comp = cq.Workplane("XY").add(cq.Compound.makeCompound([d.val() for d, _ in PARTS.values()]))
    cq.exporters.export(comp, f"{OUT}/assembly.stl", tolerance=0.01, angularTolerance=0.08)
    off = {"shell": (0, 30, 0), "back_plate": (0, -25, 0), "chin": (0, 0, -22), "push_rod_a": (0, 0, -40), "push_rod_b": (0, 0, -40),
           "rocker_boot": (0, 0, 22), "usb_plug": (28, 0, 0), "chin_cover": (0, -45, 0), "speaker_plug": (0, -45, 0)}
    ex = cq.Compound.makeCompound([d.val().translate(cq.Vector(*off[n])) for n, (d, _) in PARTS.items()])
    cq.exporters.export(cq.Workplane("XY").add(ex), f"{OUT}/exploded.stl", tolerance=0.01, angularTolerance=0.08)
    # section through the chin plenum at Z 18 (keep the part below the cut)
    sec = PARTS["chin"][0].intersect(P.box(-60, 60, -1, 50, -1, 18))
    cq.exporters.export(sec, f"{OUT}/section_chin.stl", tolerance=0.02, angularTolerance=0.1)
    keep = P.box(30, 70, -5, 60, -5, 120)     # section plane X 30, keeps the USB side with the board and sensor
    vend = vendor()
    solids = [d.val().intersect(keep.val()) for d, _ in PARTS.values()] + [v.intersect(keep.val()) for v in vend.values()]
    cq.exporters.export(cq.Workplane("XY").add(cq.Compound.makeCompound(solids)), f"{OUT}/section_side.stl", tolerance=0.03, angularTolerance=0.15)


def cad(*args):
    return subprocess.run(["pixi", "run", "-e", "cad", "cad", *args], cwd=REPO, capture_output=True, text=True)


def render():
    if shutil.which("pixi") is None:
        sys.exit("--render needs pixi and its cad env. Run pixi install -e cad, or build without --render.")
    st = cad("server", "status", "--json")
    started = st.returncode == 0 and st.stdout.strip() == "null"     # null means the server is down
    if started:
        print("starting the cad server for the renders, it is stopped again after")
        r = cad("server", "start")
        if r.returncode != 0:
            sys.exit(f"cad server start failed: {(r.stderr or r.stdout).strip()[-200:]}")
    try:
        render_views()
    finally:
        if started:
            cad("server", "stop")


def render_views():
    views = [("assembly", "front_iso", "150:25"), ("assembly", "side", "left"), ("section_side", "section_side", "left"), ("assembly", "back", "front"),
             ("assembly", "underside", "bottom"), ("section_chin", "section_chin", "top"), ("exploded", "exploded", "145:25")]
    failed = []
    for src, name, cam in views:
        png = f"{OUT}/{name}.png"
        if os.path.exists(png):
            os.remove(png)      # never report a stale render as this run's
        r = cad("stl", "snapshot", f"{OUT}/{src}.stl", png, "--camera", cam, "--width", "1400", "--height", "1000")
        print("render", name, r.returncode, (r.stderr or r.stdout).strip()[-120:])
        if r.returncode != 0 or not os.path.isfile(png):
            failed.append(name)
    if failed:
        sys.exit(f"render failed for {', '.join(failed)}")


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    print("== parts")
    for n, (dev, prn) in PARTS.items():
        s = dev.val()
        print(f"{n:12s} valid={s.isValid()} solids={len(dev.solids().vals())} vol={s.Volume():.0f} bbox={bb(s)} print_bbox={bb(prn.val())}")
    print("snap strain %", round(P.snap_strain() * 100, 2), "limit", STRAIN_MAX * 100)
    print("== net open areas", net_areas(), "targets inlet 112 outlet 222")
    print("== overhangs (area, dx, dy, z, min dim), min dim >= 5 is a finding")
    for n, (_, prn) in PARTS.items():
        oh = overhangs(prn)
        big = [o for o in oh if o[4] >= 5]
        print(n, "clusters", len(oh), "flagged", len(big), big[:5])
    export_all()
    failed = []     # a boolean the kernel could not compute gives NaN, which is a failure, never a pass
    print("== vendor fit (vendor, part, intersect mm3, min gap mm)")
    for r in fit(vendor()):
        print(r)
        if math.isnan(r[2]) or math.isnan(r[3]):
            failed.append(r)
    print("== printed part pairs (a, b, intersect mm3, min gap mm)")
    for r in pairs():
        nan = math.isnan(r[2]) or math.isnan(r[3])
        if nan or r[2] > 0 or r[3] < 0.2:
            print(r, "CHECK FAILED" if nan else "")
        if nan:
            failed.append(r)
    if failed:
        sys.exit(f"{len(failed)} fit or pair checks could not be computed (NaN): {failed}")
    if "--render" in sys.argv:
        render()
    else:
        print("renders skipped, pass --render to make the PNGs (needs the pixi cad env)")
