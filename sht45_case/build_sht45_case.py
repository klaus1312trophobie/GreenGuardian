#!/usr/bin/env python3
"""Green Guardian - louvered housing ("mini radiation shield") for the Adafruit SHT45 breakout (#5665),
connected with Dupont jumpers on the 5-pin header. Two printed parts, no screws, no glue:

  sht45_case_body.stl  louvered body with roof, board snaps in under the roof, hinge tongue for the pole clip
  sht45_case_lid.stl   bottom lid with air slots, snap-on hinge knuckles and snap latch

The lid hinges on the -x side (snap hinge: two open C-knuckles on the lid click onto a pin on the body from below), and closes with a spring tab on the +x side that clicks over a ridge on the body.
Cables leave through a notch in the bottom edge of the -y wall (directly below the header); the closed lid
closes the notch from below. Pole mount: existing cam/case/pole_clip_19mm.stl + M3x16 + M3 nut.

Board data from the official Adafruit EagleCAD file (github.com/adafruit/Adafruit-SHT40-PCB, "Adafruit SHT45.brd"):
  outline 25.4 x 17.78 mm, 4 plated holes drill 2.5 mm at 2.54 mm from the edges (spacing 20.32 x 12.7 mm),
  header row 2.54 mm from one long edge, thickness 1.6 mm (1.5 mm core + copper).

Use orientation: roof on top (z = H), body bottom edge at z = 0, lid below. Board horizontal, sensor side up,
held by two snap hooks on the long edges against four standoffs, located by two pins in diagonal holes.
Print: body roof down, lid outer face down, both without supports. All dimensions in mm.
"""
import os, sys, math
import numpy as np
from manifold3d import Manifold, CrossSection, JoinType, set_circular_segments

set_circular_segments(96)
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))

# ----------------------------------------------------------------------------- parameters
PCB_X, PCB_Y, PCB_T = 25.4, 17.78, 1.6
HOLE_DX, HOLE_DY = 20.32 / 2, 12.7 / 2      # mounting holes relative to the board centre
HEADER_Y = 2.54 - PCB_Y / 2                 # header row (towards -y)

CAV_X = PCB_X + 2 * 1.0                     # 1 mm play at the short edges
CAV_Y = 22.8                                # room for the snap hooks and their travel at the long edges
WALL = 3.0                                  # louver depth
OUT_X, OUT_Y = CAV_X + 2 * WALL, CAV_Y + 2 * WALL
ROOF_T, EAVE = 2.0, 1.5

Z_BB = 24.0                                 # board underside: header (2.5) + Dupont housing (14) + 7.5 for the wire bend
STANDOFF_L, STANDOFF_R = 4.5, 1.9           # board top -> roof; r 1.9 stays on the hole keep-out (LED D1 nearby)
PIN_R = 1.1                                 # locating pins (2.2 in 2.5 holes)
Z_BT = Z_BB + PCB_T
Z_RT = Z_BT + STANDOFF_L                    # roof underside
H = Z_RT + ROOF_T

ARM_W, ARM_T, ARM_GAP, LIP = 5.0, 1.2, 0.1, 0.6   # board snap hooks

RIM = 9.0                                   # solid band at the bottom (notch, latch, hinge), louvers above
SLOT_G, SLOT_P = 2.0, 3.6                   # louver opening / pitch, 45 deg

NOTCH_W, NOTCH_H = 9.0, 4.5                 # cable exit in the -y wall, centred under the header

LID_T, LIP_H, LIP_T, LIP_CLR = 2.0, 2.5, 1.2, 0.25
LID_SLOT_W, LID_SLOT_P = 1.6, 3.2

# snap hinge (axis along y, outside the -x wall): pin on the body between three cheeks,
# two open C-knuckles on the lid snap onto it from below (mouth facing up, so both C arms grow upwards in print)
X_W = -OUT_X / 2
HC_RI, HC_RO = 1.55, 2.75                   # C-knuckles on the lid, bottom resting on the print bed
X_A, Z_A = X_W - 3.0, HC_RO - LID_T         # hinge axis
HP_R, HP_FLAT = 1.4, 1.26                   # pin, flat on its upper side (= bridge underside when the body prints upside down)
H_MOUTH = 1.2                               # half width of the knuckle mouth (pin dia 2.8 -> 2.4 mouth)
EAR_R = 2.4                                 # body cheeks holding the pin
H_G = 0.3
EAR_W, KN_W = 3.0, 6.0
# y bands: cheek (body) | knuckle (lid) | cheek | knuckle | cheek
_b, _y = [], -(3 * EAR_W + 2 * KN_W + 4 * H_G) / 2
for kind, w in (("e", EAR_W), ("k", KN_W), ("e", EAR_W), ("k", KN_W), ("e", EAR_W)):
    _b.append((kind, _y, _y + w)); _y += w + H_G
EARS = [(a, b) for k, a, b in _b if k == "e"]
KNUCKLES = [(a, b) for k, a, b in _b if k == "k"]
PIN_Y0, PIN_Y1 = _b[0][1], _b[-1][2]

# snap latch (+x side)
X_E = OUT_X / 2
LATCH_W = 8.0
RIDGE_P, RIDGE_Z0, RIDGE_Z1 = 0.8, 4.0, 6.0  # ridge on the wall: ramp below, flat catch on top
TAB_T, TAB_CLR, TAB_LIP = 1.2, 0.15, 0.6     # tab stands clear of the ridge, lip reaches 0.45 over it

TONGUE_T, TONGUE_H = 6.0, 10.0              # hinge tongue for the pole clip, identical to the camera case
HINGE_TO_WALL, TONGUE_END = 12.5, 5.0
M3_HOLE_R = 1.7


# ----------------------------------------------------------------------------- helpers
def rrect(w, h, r):
    return CrossSection.square([w - 2 * r, h - 2 * r], center=True).offset(r, JoinType.Round)

def box(x0, x1, y0, y1, z0, z1):
    return Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])

def ccw(pts):
    a = sum(pts[i][0] * pts[(i + 1) % len(pts)][1] - pts[(i + 1) % len(pts)][0] * pts[i][1] for i in range(len(pts)))
    return pts if a > 0 else pts[::-1]

def prism_x(poly_yz, x0, x1):
    m = CrossSection([np.array(ccw(list(poly_yz)), dtype=np.float64)]).extrude(x1 - x0)
    return m.transform(np.array([[0, 0, 1, x0], [1, 0, 0, 0], [0, 1, 0, 0]], dtype=np.float64))

def prism_y(poly_xz, y0, y1):
    pts = np.array(ccw([(z, x) for x, z in poly_xz]), dtype=np.float64)
    m = CrossSection([pts]).extrude(y1 - y0)
    return m.transform(np.array([[0, 1, 0, 0], [0, 0, 1, y0], [1, 0, 0, 0]], dtype=np.float64))

def circ(cx, cz, r, n=64):
    return [(cx + r * math.cos(a), cz + r * math.sin(a)) for a in np.linspace(0, 2 * math.pi, n, endpoint=False)]

def cyl_x(r, x0, x1, y, z):
    return prism_x(circ(y, z, r, 48), x0, x1)

def cyl_y(r, y0, y1, x, z):
    return prism_y(circ(x, z, r), y0, y1)


# ----------------------------------------------------------------------------- body (use orientation)
def slot_levels():
    z, out = Z_RT - SLOT_G, []
    while z - WALL >= RIM:
        out.append(z)
        z -= SLOT_P
    return out

def louver(c_in, c_out, zi):
    s = 1 if c_out > c_in else -1
    a, b = c_in - s * 0.6, c_out + s * 0.6
    return [(a, zi + 0.6), (a, zi + SLOT_G + 0.6), (b, zi + SLOT_G - (WALL + 0.6)), (b, zi - (WALL + 0.6))]

def make_body():
    m = rrect(OUT_X, OUT_Y, 2.5).extrude(Z_RT + 0.01)
    m -= rrect(CAV_X, CAV_Y, 1.0).extrude(Z_RT).translate([0, 0, -0.01])
    roof = rrect(OUT_X + 2 * EAVE, OUT_Y + 2 * EAVE, 2.5 + EAVE).extrude(ROOF_T - 0.6)
    roof += rrect(OUT_X + 2 * EAVE, OUT_Y + 2 * EAVE, 2.5 + EAVE).extrude(
        0.6, scale_top=((OUT_X + 2 * EAVE - 1.2) / (OUT_X + 2 * EAVE), (OUT_Y + 2 * EAVE - 1.2) / (OUT_Y + 2 * EAVE))
    ).translate([0, 0, ROOF_T - 0.6])
    m += roof.translate([0, 0, Z_RT])
    # louvers on all four walls
    lx, ly = CAV_X / 2 - 1.5, CAV_Y / 2 - 1.5
    for zi in slot_levels():
        for s in (1, -1):
            m -= prism_x(louver(s * CAV_Y / 2, s * OUT_Y / 2, zi), -lx, lx)
            m -= prism_y(louver(s * CAV_X / 2, s * OUT_X / 2, zi), -ly, ly)
    # standoffs, two of them with locating pins (diagonal)
    for sx in (1, -1):
        for sy in (1, -1):
            x, y = sx * HOLE_DX, sy * HOLE_DY
            m += Manifold.cylinder(STANDOFF_L + 0.5, STANDOFF_R).translate([x, y, Z_BT])
            if sx == sy:
                m += Manifold.cylinder(PCB_T + 0.1, PIN_R).translate([x, y, Z_BB - 0.1])
                m += Manifold.cylinder(0.6, PIN_R * 0.55, PIN_R).translate([x, y, Z_BB - 0.7])
    # snap hooks on both long board edges (x = 0)
    for s in (1, -1):
        yi = s * (PCB_Y / 2 + ARM_GAP)
        yo = s * (PCB_Y / 2 + ARM_GAP + ARM_T)
        yl = s * (PCB_Y / 2 - LIP)
        prof = [(yo, Z_RT + 0.5), (yi, Z_RT + 0.5), (yi, Z_BB - 0.1), (yl, Z_BB - 0.1), (yl, Z_BB - 0.5),
                (yi, Z_BB - 1.6), (yo, Z_BB - 1.6)]
        m += prism_x(prof, -ARM_W / 2, ARM_W / 2)
    # cable notch in the bottom edge of the -y wall
    w, r = NOTCH_W / 2, 2.0
    notch = CrossSection([np.array(ccw([(-w, -1), (w, -1), (w, NOTCH_H - r), (w - r, NOTCH_H), (-w + r, NOTCH_H), (-w, NOTCH_H - r)]))])
    m -= notch.extrude(WALL + 2).transform(np.array([[1, 0, 0, 0], [0, 0, 1, -OUT_Y / 2 - 1], [0, 1, 0, 0]], dtype=np.float64))
    # hinge: three cheeks on the -x wall carrying the pin
    for y0, y1 in EARS:
        m += prism_y(circ(X_A, Z_A, EAR_R), y0, y1)
        gx, gz = X_A - 1.7, Z_A + 1.7                               # gusset, 45 deg top face (support-free upside down)
        m += prism_y([(gx, gz), (X_A, Z_A), (X_A + 2.0, 0.05), (X_W + 0.6, 0.05),
                      (X_W + 0.6, gz + (X_W + 0.6 - gx))], y0, y1)
    m += prism_y(circ(X_A, Z_A, HP_R), PIN_Y0 + 0.3, PIN_Y1 - 0.3) ^ box(-100, 100, -100, 100, -100, Z_A + HP_FLAT)
    # latch ridge on the +x wall
    m += prism_y([(X_E - 0.2, RIDGE_Z0), (X_E + RIDGE_P, RIDGE_Z1), (X_E - 0.2, RIDGE_Z1)], -LATCH_W / 2, LATCH_W / 2)
    # hinge tongue for the pole clip on the +y wall, flush with the roof top
    y_wall = OUT_Y / 2
    y_h = y_wall + HINGE_TO_WALL
    t = box(-TONGUE_T / 2, TONGUE_T / 2, y_wall - 0.5, y_h + TONGUE_END, H - TONGUE_H, H)
    for s in (1, -1):
        t += CrossSection([np.array(ccw([(s * TONGUE_T / 2, y_wall - 0.5), (s * (TONGUE_T / 2 + 2), y_wall - 0.5),
                                          (s * TONGUE_T / 2, y_wall + 2 + EAVE)]))]).extrude(TONGUE_H).translate([0, 0, H - TONGUE_H])
    m += t
    m -= cyl_x(M3_HOLE_R, -TONGUE_T / 2 - 6, TONGUE_T / 2 + 6, y_h, H - TONGUE_H / 2)
    return m


# ----------------------------------------------------------------------------- lid (use orientation, closed)
def make_lid():
    m = rrect(OUT_X, OUT_Y, 2.5).extrude(LID_T).translate([0, 0, -LID_T])
    # air slots
    sx, sy = CAV_X / 2 - LIP_CLR - LIP_T - 0.8, CAV_Y / 2 - LIP_CLR - LIP_T - 0.8
    n = int((2 * sx - LID_SLOT_W) // LID_SLOT_P) + 1
    x0 = -(n - 1) * LID_SLOT_P / 2
    for i in range(n):
        x = x0 + i * LID_SLOT_P
        m -= box(x - LID_SLOT_W / 2, x + LID_SLOT_W / 2, -sy, sy, -LID_T - 1, 1)
    # locating lip inside the body, open at the cable notch
    lw, lh = CAV_X - 2 * LIP_CLR, CAV_Y - 2 * LIP_CLR
    lip = (rrect(lw, lh, 0.8) - rrect(lw - 2 * LIP_T, lh - 2 * LIP_T, 0.3)).extrude(LIP_H)
    lip -= box(-NOTCH_W / 2 - 0.5, NOTCH_W / 2 + 0.5, -OUT_Y, 0, -1, LIP_H + 1)
    top_ch = prism_x([(lh / 2 - LIP_T - 0.1, LIP_H + 0.1), (lh / 2 + 0.1, LIP_H + 0.1), (lh / 2 + 0.1, LIP_H - 0.6)], -OUT_X, OUT_X)
    lip -= top_ch + top_ch.mirror([0, 1, 0])
    m += lip
    # hinge: two open C-knuckles (mouth up) joined to the plate, clearance around the body cheeks
    for y0, y1 in EARS:
        m -= prism_y(circ(X_A, Z_A, EAR_R + 0.35), y0 - H_G, y1 + H_G)
    for y0, y1 in KNUCKLES:
        k = prism_y(circ(X_A, Z_A, HC_RO), y0, y1) + box(X_A, X_W + 1.0, y0, y1, -LID_T, 0)
        k -= prism_y(circ(X_A, Z_A, HC_RI), y0 - 1, y1 + 1)
        k -= prism_y([(X_A - H_MOUTH, Z_A), (X_A + H_MOUTH, Z_A), (X_A + H_MOUTH, Z_A + 1.3), (X_A + 2.4, Z_A + 3.2),
                      (X_A - 2.4, Z_A + 3.2), (X_A - H_MOUTH, Z_A + 1.3)], y0 - 1, y1 + 1)
        m += k
    m ^= box(-100, 100, -100, 100, -LID_T, 100)                     # flat on the bed
    # latch: spring tab with hook lip and finger grip
    xi = X_E + RIDGE_P + TAB_CLR
    xo = xi + TAB_T
    m += box(X_E - 1.0, xo, -LATCH_W / 2, LATCH_W / 2, -LID_T, 0)
    zl = RIDGE_Z1 + 0.1
    tab = [(xi, 0), (xo, 0), (xo, 7.6), (xo + 1.3, 8.9), (xo + 1.3, 9.6), (xi, 9.6),
           (xi, zl + 1.1), (xi - TAB_LIP, zl + 0.4), (xi - TAB_LIP, zl), (xi, zl)]
    m += prism_y(tab, -LATCH_W / 2, LATCH_W / 2)
    return m


# ----------------------------------------------------------------------------- checks
def lid_open(lid, deg):
    """rotate the lid about the hinge axis; positive = far end goes down"""
    return lid.translate([-X_A, 0, -Z_A]).rotate([0, deg, 0]).translate([X_A, 0, Z_A])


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

if __name__ == "__main__":
    body, lid = make_body(), make_lid()
    print(f"H={H:.1f}  louvers/side={len(slot_levels())}")
    for deg in (0, 10, 30, 60, 90, 120):
        v = (body ^ lid_open(lid, deg)).volume()
        print(f"lid open {deg:3d} deg: overlap with body {v:.3f} mm3")
    print(f"hinge: pin dia {2 * HP_R}, mouth {2 * H_MOUTH}, knuckle bore {2 * HC_RI}")
    parts = {"sht45_case_body.stl": on_bed(body.rotate([180, 0, 0])),
             "sht45_case_lid.stl": on_bed(lid)}
    os.makedirs(OUT, exist_ok=True)
    for name, p in parts.items():
        bb = p.bounding_box()
        print(f"{name:22s} status={p.status()} genus={p.genus()} vol={p.volume() / 1000:.2f} cm3 "
              f"size={bb[3] - bb[0]:.1f} x {bb[4] - bb[1]:.1f} x {bb[5] - bb[2]:.1f} floating regions={len(islands(p))}")
        write_stl(p, os.path.join(OUT, name))
    # both parts on one plate, side by side, each in its print orientation (one print job)
    b, l = parts["sht45_case_body.stl"], parts["sht45_case_lid.stl"]
    bb, lb = b.bounding_box(), l.bounding_box()
    l = l.translate([bb[3] - lb[0] + 6.0, (bb[1] + bb[4]) / 2 - (lb[1] + lb[4]) / 2, 0])
    plate = b + l
    print(f"sht45_case_plate.stl   floating regions={len(islands(plate))}")
    write_stl(plate, os.path.join(OUT, "sht45_case_plate.stl"))
