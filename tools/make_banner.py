"""Draw docs/banner.svg: an original illustration (no game art) of what the 2000 Breakout plays
like: a 3D corridor seen from behind the bat, chunky bricks down the far end, the ball in flight.

Usage: python -I tools/make_banner.py docs/banner.svg
"""
import sys

W, H = 1280, 320
VX, VY, F = 640, 118, 430          # vanishing point and focal length (pixels)


def P(x, y, z):
    """world (x right, y down, z forward) -> screen"""
    return VX + F * x / z, VY + F * y / z


def poly(pts, fill, extra=""):
    s = " ".join(f"{x:.1f},{y:.1f}" for x, y in pts)
    return f'<polygon points="{s}" fill="{fill}" {extra}/>'


def shade(hexc, k):
    c = [int(hexc[i:i + 2], 16) for i in (1, 3, 5)]
    c = [max(0, min(255, round(v * k))) for v in c]
    return "#%02x%02x%02x" % tuple(c)


HW, FLOOR, TOP, ZN, ZF = 1.0, 0.5, -1.2, 0.45, 4.2
out = []

# walls, floor, end wall (with depth fog: colours darken with distance)
out.append(poly([P(-HW, TOP, ZN), P(-HW, TOP, ZF), P(-HW, FLOOR, ZF), P(-HW, FLOOR, ZN)], "url(#wallL)"))
out.append(poly([P(HW, TOP, ZN), P(HW, TOP, ZF), P(HW, FLOOR, ZF), P(HW, FLOOR, ZN)], "url(#wallR)"))
out.append(poly([P(-HW, FLOOR, ZN), P(-HW, FLOOR, ZF), P(HW, FLOOR, ZF), P(HW, FLOOR, ZN)], "url(#floor)"))
out.append(poly([P(-HW, TOP, ZF), P(HW, TOP, ZF), P(HW, FLOOR, ZF), P(-HW, FLOOR, ZF)], "#1b1450"))

# floor tiles: lines across at depths, lines along converging on the vanishing point
lines = []
z = ZN
while z < ZF:
    a, b = P(-HW, FLOOR, z), P(HW, FLOOR, z)
    lines.append(f'<line x1="{a[0]:.1f}" y1="{a[1]:.1f}" x2="{b[0]:.1f}" y2="{b[1]:.1f}"/>')
    z *= 1.18
for i in range(-4, 5):
    x = HW * i / 4
    a, b = P(x, FLOOR, ZN), P(x, FLOOR, ZF)
    lines.append(f'<line x1="{a[0]:.1f}" y1="{a[1]:.1f}" x2="{b[0]:.1f}" y2="{b[1]:.1f}"/>')
# wall courses (stone blocks)
for side in (-1, 1):
    y = TOP
    while y < FLOOR:
        a, b = P(side * HW, y, ZN), P(side * HW, y, ZF)
        lines.append(f'<line x1="{a[0]:.1f}" y1="{a[1]:.1f}" x2="{b[0]:.1f}" y2="{b[1]:.1f}"/>')
        y += 0.17
    z, k = ZN, 0
    while z < ZF:
        y0 = TOP
        r = 0
        while y0 < FLOOR - 0.01:
            zz = z * (1.09 if (r % 2) else 1.0)
            if zz < ZF:
                a, b = P(side * HW, y0, zz), P(side * HW, min(FLOOR, y0 + 0.17), zz)
                lines.append(f'<line x1="{a[0]:.1f}" y1="{a[1]:.1f}" x2="{b[0]:.1f}" y2="{b[1]:.1f}"/>')
            y0 += 0.17
            r += 1
        z *= 1.18
        k += 1
out.append('<g stroke="#000" stroke-opacity=".28" stroke-width="1.6">' + "".join(lines) + "</g>")

# bricks: 3D boxes, drawn far to near
COLS = ["#ff4d6d", "#ff8c42", "#ffd23f", "#3ddc97", "#38b6ff", "#b67cff"]
bricks = []
for r in range(4):                                   # a wall of bricks down the far end
    for c in range(6):
        if (r, c) in {(3, 1), (3, 4), (2, 4)}:
            continue
        bricks.append((-0.9 + c * 0.3, -0.62 + r * 0.17, 3.7, COLS[(r + c) % 6]))
for x, y, z, col in [(-0.62, 0.2, 2.4, "#3ddc97"), (0.5, 0.05, 2.9, "#ff8c42"), (0.2, 0.33, 3.2, "#38b6ff"),
                     (-0.35, -0.1, 3.0, "#ffd23f")]:
    bricks.append((x, y, z, col))
bricks.sort(key=lambda b: -b[2])
BW, BH, BD = 0.27, 0.14, 0.18
for x, y, z, col in bricks:
    fog = max(0.55, 1.15 - z * 0.14)
    front = [P(x, y, z), P(x + BW, y, z), P(x + BW, y + BH, z), P(x, y + BH, z)]
    top = [P(x, y, z), P(x + BW, y, z), P(x + BW, y, z + BD), P(x, y, z + BD)]
    # the side facing the corridor's centre line is the visible one
    sx = x if x > 0 else x + BW
    side = [P(sx, y, z), P(sx, y, z + BD), P(sx, y + BH, z + BD), P(sx, y + BH, z)]
    out.append(poly(side, shade(col, 0.55 * fog)))
    if y > -0.02 or True:
        out.append(poly(top, shade(col, 1.25 * fog)))
    out.append(poly(front, shade(col, fog), 'stroke="#000" stroke-opacity=".25" stroke-width="1"'))
    hx0, hy0 = P(x + 0.02, y + 0.02, z)
    hx1, hy1 = P(x + BW - 0.02, y + 0.045, z)
    out.append(f'<rect x="{hx0:.1f}" y="{hy0:.1f}" width="{hx1 - hx0:.1f}" height="{hy1 - hy0:.1f}" rx="2" fill="#fff" opacity=".35"/>')

# the ball, its trail back toward the bat, and its shadow on the floor
bx, by, bz, br = 0.22, 0.08, 1.75, 0.075
trail = []
for i in range(1, 9):
    t = i / 9
    x, y, z = bx - 0.22 * t, by + 0.24 * t, bz - 0.38 * t
    sx_, sy_ = P(x, y, z)
    trail.append(f'<circle cx="{sx_:.1f}" cy="{sy_:.1f}" r="{F * br / z * (1 - 0.6 * t):.1f}" fill="#dff3ff" opacity="{0.4 * (1 - t):.2f}"/>')
out.append("".join(reversed(trail)))
shx, shy = P(bx, FLOOR, bz)
out.append(f'<ellipse cx="{shx:.1f}" cy="{shy:.1f}" rx="{F * br / bz * 1.1:.1f}" ry="{F * br / bz * 0.35:.1f}" fill="#000" opacity=".35"/>')
cx, cy = P(bx, by, bz)
rr = F * br / bz
out.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="{rr * 2.6:.1f}" fill="url(#glow)"/>')
out.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="{rr:.1f}" fill="url(#ball)"/>')

# the bat, near and low: a rounded red block
x0, x1, y0, y1, z0, z1 = -0.24, 0.24, 0.37, 0.5, 1.32, 1.47
top = [P(x0, y0, z0), P(x1, y0, z0), P(x1, y0, z1), P(x0, y0, z1)]
front = [P(x0, y0, z0), P(x1, y0, z0), P(x1, y1, z0), P(x0, y1, z0)]
out.append(poly(top, "#ff7a7a"))
fx0, fy0 = front[0]
fx1, fy1 = front[2]
out.append(f'<rect x="{fx0:.1f}" y="{fy0:.1f}" width="{fx1 - fx0:.1f}" height="{fy1 - fy0:.1f}" rx="9" fill="url(#bat)"/>')
out.append(f'<rect x="{fx0 + 10:.1f}" y="{fy0 + 6:.1f}" width="{fx1 - fx0 - 20:.1f}" height="7" rx="3.5" fill="#fff" opacity=".45"/>')

svg = f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}">
  <defs>
    <clipPath id="frame"><rect width="{W}" height="{H}" rx="18"/></clipPath>
    <linearGradient id="wallL" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#5a3fd0"/><stop offset="1" stop-color="#21186a"/></linearGradient>
    <linearGradient id="wallR" x1="1" y1="0" x2="0" y2="0"><stop offset="0" stop-color="#4a33b8"/><stop offset="1" stop-color="#21186a"/></linearGradient>
    <linearGradient id="floor" x1="0" y1="1" x2="0" y2="0"><stop offset="0" stop-color="#1fb5a0"/><stop offset="1" stop-color="#123c5c"/></linearGradient>
    <radialGradient id="ball" cx=".35" cy=".3" r=".75"><stop offset="0" stop-color="#ffffff"/><stop offset=".55" stop-color="#c9d3e6"/><stop offset="1" stop-color="#6b7591"/></radialGradient>
    <radialGradient id="glow"><stop offset="0" stop-color="#bfe8ff" stop-opacity=".75"/><stop offset="1" stop-color="#bfe8ff" stop-opacity="0"/></radialGradient>
    <linearGradient id="bat" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ff4b4b"/><stop offset="1" stop-color="#a01226"/></linearGradient>
    <pattern id="scan" width="4" height="4" patternUnits="userSpaceOnUse"><rect width="4" height="2" fill="#000" opacity=".16"/></pattern>
    <radialGradient id="vig" cx=".5" cy=".45" r=".8"><stop offset=".55" stop-color="#000" stop-opacity="0"/><stop offset="1" stop-color="#000" stop-opacity=".6"/></radialGradient>
  </defs>
  <g clip-path="url(#frame)">
    <rect width="{W}" height="{H}" fill="#0e0a2c"/>
    {chr(10).join("    " + s for s in out)}
    <rect width="{W}" height="{H}" fill="url(#scan)"/>
    <rect width="{W}" height="{H}" fill="url(#vig)"/>
  </g>
</svg>
'''
open(sys.argv[1], "w", encoding="utf-8").write(svg)
print("ok")
