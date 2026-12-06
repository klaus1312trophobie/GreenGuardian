#!/usr/bin/env python3
"""Green Guardian - louvered housing ("mini radiation shield") for the Adafruit SHT45 breakout (#5665),
connected with Dupont jumpers on the 5-pin header, mounted with the existing 19 mm pole clip
(cam/case/pole_clip_19mm.stl, M3x16 screw + M3 nut), same hinge tongue as the camera case.

Board data from the official Adafruit EagleCAD file (github.com/adafruit/Adafruit-SHT40-PCB, "Adafruit SHT45.brd"):
  outline 25.4 x 17.78 mm, corner radius 2.54
  4 plated mounting holes, drill 2.5 mm, pad 3.2 mm, at 2.54 mm from each edge -> spacing 20.32 x 12.7 mm
  5-pin header (VIN 3Vo GND SCL SDA), 2.54 pitch, centred on the long edge, row 2.54 mm from that edge
  STEMMA QT sockets on the top side at both short edges, SHT45 in the middle of the top side
  board thickness 1.6 mm (1.5 mm core + copper, layer setup in the .brd)

Use orientation: roof on top, board horizontal under the roof (sensor side up, 5 mm gap),
header pins pointing down, Dupont plugs hang down, wires leave through the open bottom.
Air enters at the bottom and leaves through 45 deg louvers on all four sides; the louvers and the
solid roof shade the sensor from the grow light. A cross bar at the bottom takes a zip tie as strain relief.
Print orientation: roof on the bed, no supports. All dimensions in mm.
"""
import os, sys, math
import numpy as np
from manifold3d import Manifold, CrossSection, JoinType, set_circular_segments

set_circular_segments(96)
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))

# ----------------------------------------------------------------------------- parameters
PCB_X, PCB_Y, PCB_T = 25.4, 17.78, 1.6
HOLE_DX, HOLE_DY = 20.32 / 2, 12.7 / 2     # mounting holes relative to the board centre
HEADER_Y = 2.54 - PCB_Y / 2                # header row (towards -y)

CLEAR = 1.0                                 # board to inner wall, each side
CAV_X, CAV_Y = PCB_X + 2 * CLEAR, PCB_Y + 2 * CLEAR
WALL = 3.0                                  # louver depth
OUT_X, OUT_Y = CAV_X + 2 * WALL, CAV_Y + 2 * WALL
ROOF_T, EAVE = 2.0, 1.5                     # solid roof, overhang beyond the walls
H = 31.0                                    # total height
RIM = 4.0                                   # closed ring at the bottom

STANDOFF_L, STANDOFF_R = 5.0, 2.3           # roof underside -> board top (clears STEMMA sockets ~3 mm)
PILOT_R = 1.05                              # 2.1 mm pilot hole for M2.5 x 6 screws (self-tapping or machine)

SLOT_G, SLOT_P = 2.0, 3.6                   # louver opening (vertical) and pitch, slats 1.6 thick, 45 deg
                                            # WALL + slat >= pitch -> no straight horizontal view onto the sensor
BAR_Y0, BAR_Y1, BAR_H = -4.3, -1.3, 2.5     # zip-tie cross bar at the bottom, wires pass between bar and -y wall

TONGUE_T, TONGUE_H = 6.0, 10.0              # hinge tongue: identical to the camera case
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

def cyl_x(r, x0, x1, y, z):
    return prism_x([(y + r * math.cos(a), z + r * math.sin(a)) for a in np.linspace(0, 2 * math.pi, 48, endpoint=False)], x0, x1)


# ----------------------------------------------------------------------------- housing (use orientation)
def slot_levels():
    """inner-face lower edge of each louver slot, from just under the roof downwards"""
    z, out = H - ROOF_T - SLOT_G, []
    while z - WALL >= RIM:
        out.append(z)
        z -= SLOT_P
    return out

def louver(c_in, c_out, zi):
    """slot profile (u, z) through a wall: inner face at c_in, outer face at c_out, falling 45 deg outwards"""
    s = 1 if c_out > c_in else -1
    a, b = c_in - s * 0.6, c_out + s * 0.6
    return [(a, zi + 0.6), (a, zi + SLOT_G + 0.6), (b, zi + SLOT_G - (WALL + 0.6)), (b, zi - (WALL + 0.6))]

def make_housing():
    m = rrect(OUT_X, OUT_Y, 2.5).extrude(H - ROOF_T + 0.01)
    m -= rrect(CAV_X, CAV_Y, 1.0).extrude(H - ROOF_T).translate([0, 0, -0.01])
    # roof with eave, chamfered upper edge
    roof = rrect(OUT_X + 2 * EAVE, OUT_Y + 2 * EAVE, 2.5 + EAVE).extrude(ROOF_T - 0.6)
    roof += rrect(OUT_X + 2 * EAVE, OUT_Y + 2 * EAVE, 2.5 + EAVE).extrude(
        0.6, scale_top=((OUT_X + 2 * EAVE - 1.2) / (OUT_X + 2 * EAVE), (OUT_Y + 2 * EAVE - 1.2) / (OUT_Y + 2 * EAVE))
    ).translate([0, 0, ROOF_T - 0.6])
    m += roof.translate([0, 0, H - ROOF_T])
    # louvers on all four walls (corner posts stay solid)
    lx, ly = CAV_X / 2 - 1.5, CAV_Y / 2 - 1.5
    for zi in slot_levels():
        for s in (1, -1):
            m -= prism_x(louver(s * CAV_Y / 2, s * OUT_Y / 2, zi), -lx, lx)
            m -= prism_y(louver(s * CAV_X / 2, s * OUT_X / 2, zi), -ly, ly)
    # standoffs hanging from the roof, pilot holes for M2.5 screws
    z_board = H - ROOF_T - STANDOFF_L
    for sx in (1, -1):
        for sy in (1, -1):
            p = Manifold.cylinder(STANDOFF_L + 0.5, STANDOFF_R).translate([sx * HOLE_DX, sy * HOLE_DY, z_board])
            m += p
            m -= Manifold.cylinder(STANDOFF_L + 0.8, PILOT_R).translate([sx * HOLE_DX, sy * HOLE_DY, z_board - 0.01])
    # zip-tie cross bar across the open bottom
    m += box(-CAV_X / 2 - 0.5, CAV_X / 2 + 0.5, BAR_Y0, BAR_Y1, 0, BAR_H)
    # hinge tongue on the +y wall, flush with the roof top (prints flat on the bed)
    y_wall = OUT_Y / 2
    y_h = y_wall + HINGE_TO_WALL
    t = box(-TONGUE_T / 2, TONGUE_T / 2, y_wall - 0.5, y_h + TONGUE_END, H - TONGUE_H, H)
    for s in (1, -1):
        t += CrossSection([np.array(ccw([(s * TONGUE_T / 2, y_wall - 0.5), (s * (TONGUE_T / 2 + 2), y_wall - 0.5),
                                          (s * TONGUE_T / 2, y_wall + 2 + EAVE)]))]).extrude(TONGUE_H).translate([0, 0, H - TONGUE_H])
    m += t
    m -= cyl_x(M3_HOLE_R, -TONGUE_T / 2 - 6, TONGUE_T / 2 + 6, y_h, H - TONGUE_H / 2)
    return m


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

if __name__ == "__main__":
    use = make_housing()
    printable = use.rotate([180, 0, 0])
    printable = printable.translate([0, 0, -printable.bounding_box()[2]])
    bb = printable.bounding_box()
    print(f"status={printable.status()} genus={printable.genus()} tris={printable.num_tri()} vol={printable.volume() / 1000:.2f} cm3 "
          f"size={bb[3] - bb[0]:.1f} x {bb[4] - bb[1]:.1f} x {bb[5] - bb[2]:.1f} louvers/side={len(slot_levels())}")
    os.makedirs(OUT, exist_ok=True)
    write_stl(printable, os.path.join(OUT, "sht45_case.stl"))
