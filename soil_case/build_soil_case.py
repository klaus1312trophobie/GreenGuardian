#!/usr/bin/env python3
"""Green Guardian - sealed head housing for the Adafruit STEMMA Soil Sensor (I2C capacitive, #4026), PETG.

Only the electronics head is enclosed; the probe leaves through a slot and goes into the soil.
Two printed parts, snap closure (no screws, no glue for the closure):

  soil_case_base.stl   tray: board lies flat on its floor, two pins through the mounting holes, four snap hooks
  soil_case_cover.stl  cover over the components: sockets press the board onto the pins, pockets for the hooks
  soil_case_plugs.stl  4 press-in stoppers for fill port + vent (2 needed, 2 spare)
  soil_case_plate.stl  everything side by side in print orientation (one print job)

Sealing concept (see README.md): the case has two small potting chambers, one at each passage.
  probe end : the board runs through a slot in a double wall; the chamber between the walls is filled
              with neutral-cure silicone and surrounds the board on all four sides.
  cable end : the JST-PH wires leave through a notch in a double wall; same chamber, same silicone.
  seam      : cover lip in the base cavity (labyrinth) on three sides, the fourth side is the probe chamber.
Each chamber has a fill port and a vent in the cover roof. The electronics themselves stay unpotted.

Board data from the official Adafruit EagleCAD file
(github.com/adafruit/Adafruit-STEMMA-Soil-Sensor-PCB, "Adafruit STEMMA Soil Sensor.brd"):
  outline 76.2 x 13.97 mm, 2 holes drill 2.54 at (22.86, 2.54) and (22.86, 11.176),
  sensing copper (signal SENSOR) starts at x = 25.4, JST-PH 4 pin SMD side entry X1 at (3.556, 6.985),
  opening towards x = 0. Height 7.0 mm overall (Adafruit product page) -> about 5.4 mm above a 1.6 mm board.

Frame = board frame: x along the board (0 = connector end), y across, z up, board bottom at z = 0.
Print: base floor down, cover roof down, no supports. All dimensions in mm.
"""
import os, sys, math
import numpy as np
from manifold3d import Manifold, CrossSection, JoinType, set_circular_segments

set_circular_segments(96)
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))

# ----------------------------------------------------------------------------- board
PCB_W, PCB_T = 13.97, 1.6
YC = PCB_W / 2
HOLES = [(22.86, 2.54), (22.86, 11.176)]
SENSE_X0 = 25.4
JST = (0.556, 8.056, 0.985, 12.985, PCB_T, PCB_T + 5.5)        # header body x0 x1 y0 y1 z0 z1
PLUG = (-4.0, 0.6, YC - 5.0, YC + 5.0, PCB_T, PCB_T + 4.6)      # inserted PHR-4 plug (approx.)

# ----------------------------------------------------------------------------- case
WALL = 1.8
CAV_HW = 8.5                    # cavity half width (board 7.0 + lip + play)
OUT_HW = CAV_HW + WALL
R_OUT = 2.5
FLOOR = 2.0
Z0 = -FLOOR                     # base bottom
ZS = PCB_T                      # seam = board top
ROOF = 1.8
ZR = ZS + 7.6                   # roof underside (5.5 header + 2.1 air)
ZT = ZR + ROOF

# x layout: end wall | cable chamber | baffle | electronics | baffle | probe chamber | end wall
X_OUT0 = -16.0
X_C2 = (X_OUT0 + WALL, -9.4)
X_C1 = (-8.0, 25.0)
X_C3 = (26.4, 30.0)
X_OUT1 = X_C3[1] + WALL
POT_FLOOR = -0.8                # chambers go below the board so silicone surrounds it

SLOT_CLR = 0.2                  # probe slot play around the board edges
NOTCH_W, NOTCH_H = 6.0, 5.5     # cable notch in the cover (above the seam)

LIP_T, LIP_CLR, LIP_H = 1.0, 0.2, 1.2
PIN_R, SOCK_R, SOCK_BORE = 1.1, 2.2, 1.3

PORT_R, VENT_R = 1.5, 0.75
PORT_Y, VENT_Y = YC + 4.5, YC - 5.5
PLUG_CLR, PLUG_PEG_L, PLUG_HEAD_T, PLUG_RIM = 0.1, 1.6, 1.0, 1.0   # press-fit stoppers for port + vent

# snap hooks on the long sides
HOOK_X = (2.0, 18.5)
HOOK_W, HOOK_T, HOOK_GAP = 6.0, 1.4, 0.15
POCKET_Z, POCKET_H, POCKET_D = 5.6, 1.6, 0.8
LIP_IN = 0.85                   # hook lip reach (0.15 gap + 0.7 into the 0.8 pocket)
HOOK_TOP = ZT - 1.0


# ----------------------------------------------------------------------------- helpers
def rrect_x(x0, x1, hw, r):
    cs = CrossSection.square([x1 - x0 - 2 * r, 2 * hw - 2 * r], center=True).offset(r, JoinType.Round)
    return cs.translate([(x0 + x1) / 2, YC])

def box(x0, x1, y0, y1, z0, z1):
    return Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])

def ccw(pts):
    a = sum(pts[i][0] * pts[(i + 1) % len(pts)][1] - pts[(i + 1) % len(pts)][0] * pts[i][1] for i in range(len(pts)))
    return pts if a > 0 else pts[::-1]

def prism_x(poly_yz, x0, x1):
    m = CrossSection([np.array(ccw(list(poly_yz)), dtype=np.float64)]).extrude(x1 - x0)
    return m.transform(np.array([[0, 0, 1, x0], [1, 0, 0, 0], [0, 1, 0, 0]], dtype=np.float64))

def cyl(x, y, r, z0, z1, r1=None):
    return Manifold.cylinder(z1 - z0, r, r if r1 is None else r1).translate([x, y, z0])

def chamber(x0, x1, z0, z1):
    return box(x0, x1, YC - CAV_HW, YC + CAV_HW, z0, z1)


# ----------------------------------------------------------------------------- base
def make_base():
    m = rrect_x(X_OUT0, X_OUT1, OUT_HW, R_OUT).extrude(ZS - Z0).translate([0, 0, Z0])
    m -= chamber(*X_C1, 0, ZS + 1)                                   # board rests on the floor at z = 0
    m -= chamber(*X_C2, POT_FLOOR, ZS + 1)
    m -= chamber(*X_C3, POT_FLOOR, ZS + 1)
    m -= box(-SLOT_CLR, X_OUT1 + 1, -SLOT_CLR, PCB_W + SLOT_CLR, 0, ZS + 1)   # probe slot through both walls
    for x, y in HOLES:                                               # locating pins through the board
        m += cyl(x, y, PIN_R, 0, ZS + 1.4)
        m += cyl(x, y, PIN_R, ZS + 1.4, ZS + 2.0, PIN_R * 0.55)
    for s in (1, -1):                                                # snap hooks
        for hx in HOOK_X:
            yw = YC + s * OUT_HW
            yi, yo = yw + s * HOOK_GAP, yw + s * (HOOK_GAP + HOOK_T)
            m += prism_x([(yw - s * 0.5, Z0), (yo, Z0), (yo, ZS)], hx - HOOK_W / 2, hx + HOOK_W / 2)
            m += prism_x([(yw - s * 0.5, Z0), (yo, Z0), (yo, HOOK_TOP), (yi, HOOK_TOP), (yi, ZS), (yw - s * 0.5, ZS)],
                         hx - HOOK_W / 2, hx + HOOK_W / 2)
            zl = POCKET_Z + 0.1
            lip = [(yi, zl), (yi - s * LIP_IN, zl), (yi - s * LIP_IN, zl + 0.6), (yi, zl + 0.6 + LIP_IN)]
            m += prism_x(lip, hx - HOOK_W / 2, hx + HOOK_W / 2)
    return m


# ----------------------------------------------------------------------------- cover (use orientation)
def make_cover():
    m = rrect_x(X_OUT0, X_OUT1, OUT_HW, R_OUT).extrude(ZT - ZS).translate([0, 0, ZS])
    # locating lip inside the base cavity: both long sides + cable end (probe end is the potting chamber);
    # the cover walls of the electronics bay are thickened inwards so the lip is their continuation
    lo = CAV_HW - LIP_CLR
    li = lo - LIP_T
    x0, x1 = X_C1[0] + LIP_CLR, X_C1[1] - 1.0
    m -= box(x0 + LIP_T, X_C1[1], YC - li, YC + li, ZS - 1, ZR)
    for xs in (X_C2, X_C3):
        m -= chamber(*xs, ZS - 1, ZR)
    ring = box(x0, x1, YC - lo, YC + lo, ZS - LIP_H, ZS + 0.01) - box(x0 + LIP_T, x1 + 1, YC - li, YC + li, ZS - LIP_H - 1, ZS + 1)
    m += ring
    # sockets pressing the board down, bore for the pins
    for x, y in HOLES:
        m += cyl(x, y, SOCK_R, ZS, ZR + 0.5)
        m -= cyl(x, y, SOCK_BORE, ZS - 1, ZS + 2.2)
    # cable notch through the cable-end baffle and end wall
    w, r = NOTCH_W / 2, 2.0
    notch = CrossSection([np.array(ccw([(YC - w, ZS - 1), (YC + w, ZS - 1), (YC + w, ZS + NOTCH_H - r), (YC + w - r, ZS + NOTCH_H),
                                         (YC - w + r, ZS + NOTCH_H), (YC - w, ZS + NOTCH_H - r)]))])
    m -= prism_x(notch.to_polygons()[0], X_OUT0 - 1, X_C1[0] + LIP_CLR + LIP_T + 0.3)
    # fill ports + vents in the roof
    for xs in (X_C2, X_C3):
        xc = (xs[0] + xs[1]) / 2
        m -= cyl(xc, PORT_Y, PORT_R, ZR - 1, ZT + 1)
        m -= cyl(xc, VENT_Y, VENT_R, ZR - 1, ZT + 1)
    # pockets for the hook lips
    for s in (1, -1):
        for hx in HOOK_X:
            yw = YC + s * OUT_HW
            m -= prism_x([(yw + s, POCKET_Z), (yw - s * POCKET_D, POCKET_Z), (yw - s * POCKET_D, POCKET_Z + POCKET_H),
                          (yw + s, POCKET_Z + POCKET_H)], hx - HOOK_W / 2 - 0.3, hx + HOOK_W / 2 + 0.3)
            # lead-in chamfer at the bottom edge so the lips ride up
            m -= prism_x([(yw + s, ZS - 0.1), (yw - s * 0.6, ZS - 0.1), (yw + s, ZS + 1.5)], hx - HOOK_W / 2 - 0.3, hx + HOOK_W / 2 + 0.3)
    return m


# ----------------------------------------------------------------------------- plugs for the fill port + vent
def make_plug(xc=0.0):
    """one stopper per chamber, use orientation (head on the roof at z = ZT, pegs pointing down into port and vent)"""
    head = CrossSection.batch_hull([CrossSection.circle(PORT_R + PLUG_RIM).translate([xc, PORT_Y]),
                                    CrossSection.circle(VENT_R + PLUG_RIM).translate([xc, VENT_Y])])
    m = head.extrude(PLUG_HEAD_T - 0.4).translate([0, 0, ZT + 0.4])
    m += head.offset(-0.4, JoinType.Round).extrude(0.4).translate([0, 0, ZT + PLUG_HEAD_T - 0.4]) + head.extrude(0.4).translate([0, 0, ZT])
    for y, r in ((PORT_Y, PORT_R), (VENT_Y, VENT_R)):
        rp = r - PLUG_CLR
        m += cyl(xc, y, rp, ZT - PLUG_PEG_L + 0.4, ZT + 0.01)
        m += cyl(xc, y, rp - 0.3, ZT - PLUG_PEG_L, ZT - PLUG_PEG_L + 0.4, rp)      # lead-in chamfer
    return m


# ----------------------------------------------------------------------------- dummies for checks
def pcb():
    return box(0, 76.2, 0, PCB_W, 0, PCB_T) - sum((cyl(x, y, 1.27, -1, 3) for x, y in HOLES[1:]), cyl(*HOLES[0], 1.27, -1, 3))

def parts_dummy():
    return box(*JST) + box(*PLUG)


# ----------------------------------------------------------------------------- export
def write_stl(m, path):
    mesh = m.to_mesh()
    v = np.asarray(mesh.vert_properties, dtype=np.float32)[:, :3]
    t = np.asarray(mesh.tri_verts, dtype=np.uint32)
    tri = v[t]
    nrm = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
    nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-12)
    rec = np.zeros(len(t), dtype=[("n", "<f4", 3), ("v", "<f4", (3, 3)), ("a", "<u2")])
    rec["n"], rec["v"] = nrm, tri
    with open(path, "wb") as f:
        f.write(os.path.basename(path).encode().ljust(80, b" "))
        f.write(np.uint32(len(t)).tobytes())
        f.write(rec.tobytes())

def on_bed(m):
    return m.translate([0, 0, -m.bounding_box()[2]])

def islands(p, lh=0.1):
    """layer regions with nothing below them (what the slicer reports as floating regions)"""
    p = on_bed(p); top = p.bounding_box()[5]; out = []
    z, prev = lh / 2, None
    while z < top:
        cs = p.slice(z)
        if prev is not None:
            out += [(round(z, 2), c.bounds()) for c in cs.decompose() if (c ^ prev).area() < 1e-3]
        prev, z = cs, z + lh
    return out

def overhangs(p, max_deg=45.0):
    """downward faces flatter than max_deg from horizontal, not on the bed: (area mm2, max horizontal span)"""
    p = on_bed(p); mesh = p.to_mesh()
    v = np.asarray(mesh.vert_properties)[:, :3]; t = np.asarray(mesh.tri_verts)
    tri = v[t]; n = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
    a = np.linalg.norm(n, axis=1) / 2; n /= np.maximum(2 * a[:, None], 1e-12)
    m = (n[:, 2] < -math.cos(math.radians(max_deg))) & (tri[:, :, 2].min(1) > 0.05)
    return a[m].sum(), tri[m]


if __name__ == "__main__":
    base, cover = make_base(), make_cover()
    print(f"outer {X_OUT1 - X_OUT0:.1f} x {2 * OUT_HW:.1f} x {ZT - Z0:.1f} mm, sensing copper inside case: {X_OUT1 - SENSE_X0:.1f} mm of 50.8")
    print(f"overlap base/cover {(base ^ cover).volume():.3f} mm3, board/base {(base ^ pcb()).volume():.3f}, "
          f"board/cover {(cover ^ pcb()).volume():.3f}, connector+plug/cover {(cover ^ parts_dummy()).volume():.3f}, "
          f"connector/base {(base ^ parts_dummy()).volume():.3f}")
    # hook lips must sit inside the pockets: cover lifted by 0.2 must collide with base (= hooks hold)
    print(f"hooks hold: lifted 0.3 mm -> overlap {(base ^ cover.translate([0, 0, 0.3])).volume():.2f} mm3 (>0 means latched)")
    plugs = [make_plug((xs[0] + xs[1]) / 2) for xs in (X_C2, X_C3)]
    print(f"plugs in place: overlap with cover {sum(((cover ^ p).volume() for p in plugs)):.3f} mm3")
    plug_set = Manifold()
    for i in range(4):                                               # 2 needed + 2 spares, head down
        p = on_bed(make_plug().rotate([180, 0, 0]))
        plug_set += p.translate([i * 8.0, 0, 0])
    parts = {"soil_case_base.stl": on_bed(base), "soil_case_cover.stl": on_bed(cover.rotate([180, 0, 0])),
             "soil_case_plugs.stl": plug_set}
    os.makedirs(OUT, exist_ok=True)
    for name, p in parts.items():
        bb = p.bounding_box()
        oa, _ = overhangs(p)
        print(f"{name:20s} status={p.status()} genus={p.genus()} vol={p.volume() / 1000:.2f} cm3 "
              f"size={bb[3] - bb[0]:.1f} x {bb[4] - bb[1]:.1f} x {bb[5] - bb[2]:.1f} "
              f"floating={len(islands(p))} overhang>45deg={oa:.1f} mm2")
        write_stl(p, os.path.join(OUT, name))
    b, c = parts["soil_case_base.stl"], parts["soil_case_cover.stl"]
    bb, cb = b.bounding_box(), c.bounding_box()
    c = c.translate([(bb[0] + bb[3]) / 2 - (cb[0] + cb[3]) / 2, bb[4] - cb[1] + 6.0, 0])
    pl = parts["soil_case_plugs.stl"]; pb = pl.bounding_box(); cb = c.bounding_box()
    plate = b + c + pl.translate([cb[0] - pb[0], cb[4] - pb[1] + 6.0, 0])
    print(f"soil_case_plate.stl floating={len(islands(plate))}")
    write_stl(plate, os.path.join(OUT, "soil_case_plate.stl"))
