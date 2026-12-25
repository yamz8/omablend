"""Pictures for the tasks that give some, drawn by neither program: triangles on a plain ground in soft daylight,
with the standard library alone. Slow (a minute or so for a picture) and the same to the last bit every time.

A picture is given a list of (three corners, their three normals, colour as #rrggbb) and a view: either from far
away, {"right", "up", "back", "center", "scale" in pixels to the unit}, or a camera's, {"position", "right", "up",
"back", "fovY"}, both Y up as the neutral form is.
"""

import math
import struct
import zlib
from array import array

FINE = 2  # samples to a pixel each way
NEAR = 0.05


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(v):
    n = math.sqrt(dot(v, v)) or 1.0
    return (v[0] / n, v[1] / n, v[2] / n)


def looking(back, up=(0, 1, 0)):
    """The right, up and back of a view, from which way its back is."""
    back = unit(back)
    if abs(dot(back, up)) > 0.999:
        up = (0, 0, -1)
    right = unit(cross(up, back))
    return {"right": right, "up": cross(back, right), "back": back}


def smooth_normals(points, triangles):
    """At each point, the mean of its triangles' normals by their area."""
    out = [[0.0, 0.0, 0.0] for _ in points]
    for t in triangles:
        a, b, c = (points[v] for v in t)
        n = cross([q - p for p, q in zip(a, b)], [q - p for p, q in zip(a, c)])
        for v in t:
            for k in range(3):
                out[v][k] += n[k]
    return [unit(n) for n in out]


def raster(corners, width, height):
    """Which triangle is nearest at each sample, and how near: corners are (x, y, w), larger w nearer and even
    across a triangle on the picture (for a camera, one over the distance)."""
    depth, owner = array("d", [-1e30]) * (width * height), array("i", [-1]) * (width * height)
    for n, tri in enumerate(corners):
        (ax, ay, aw), (bx, by, bw), (cx, cy, cw) = tri
        area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
        if abs(area) < 1e-12:
            continue
        wx = ((bw - aw) * (cy - ay) - (cw - aw) * (by - ay)) / area
        wy = ((cw - aw) * (bx - ax) - (bw - aw) * (cx - ax)) / area
        lo, hi = max(0, math.ceil(min(ay, by, cy) - 0.5)), min(height - 1, math.floor(max(ay, by, cy) - 0.5))
        edges = ((ax, ay, bx, by), (bx, by, cx, cy), (cx, cy, ax, ay))
        for row in range(lo, hi + 1):
            y, left, right = row + 0.5, 1e30, -1e30
            for x0, y0, x1, y1 in edges:
                if (y0 <= y) != (y1 <= y):
                    x = x0 + (y - y0) * (x1 - x0) / (y1 - y0)
                    left, right = min(left, x), max(right, x)
            first, last = max(0, math.ceil(left - 0.5)), min(width - 1, math.floor(right - 0.5))
            if first > last:
                continue
            w = aw + (first + 0.5 - ax) * wx + (y - ay) * wy
            for i in range(row * width + first, row * width + last + 1):
                if w > depth[i]:
                    depth[i], owner[i] = w, n
                w += wx
    return depth, owner


def seen(view, p):
    """Where a point falls on the picture, from its middle in halves of its height (or in units), and its w."""
    if "fovY" in view:
        d = [a - b for a, b in zip(p, view["position"])]
        far = -dot(d, view["back"])
        if far < NEAR:
            return None
        k = 1 / (far * math.tan(math.radians(view["fovY"]) / 2))
        return dot(d, view["right"]) * k, dot(d, view["up"]) * k, 1 / far
    d = [a - b for a, b in zip(p, view["center"])]
    return dot(d, view["right"]), dot(d, view["up"]), dot(d, view["back"])


def in_front(view, triangles):
    """The triangles cut off at a camera's near plane: a floor that runs on under the camera is seen up to there."""
    if "fovY" not in view:
        return triangles
    out = []
    for points, normals, color in triangles:
        far = [-dot([a - b for a, b in zip(p, view["position"])], view["back"]) - 2 * NEAR for p in points]
        if min(far) >= 0:
            out.append((points, normals, color))
            continue
        kept = []
        for i in range(3):
            j = (i + 1) % 3
            if far[i] >= 0:
                kept.append((points[i], normals[i]))
            if (far[i] >= 0) != (far[j] >= 0):
                k = far[i] / (far[i] - far[j])
                kept.append(tuple([a + k * (b - a) for a, b in zip(of[i], of[j])] for of in (points, normals)))
        for i in range(1, len(kept) - 1):
            three = (kept[0], kept[i], kept[i + 1])
            out.append(([q[0] for q in three], [q[1] for q in three], color))
    return out


def linear(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def coded(c):
    c = max(0.0, min(1.0, c))
    return int(round(255 * (12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055)))


def draw(path, triangles, view, size, sun, ground="#ffffff", shadows=True, light=0.62, gain=1.0):
    """sun is the way to it; light is how much of the brightest comes from it, the rest from the sky all round; gain
    is the exposure."""
    width, height = size[0] * FINE, size[1] * FINE
    scale = height / 2 if "fovY" in view else view["scale"] * FINE

    def placed(p):
        s = seen(view, p)
        return s and (width / 2 + s[0] * scale, height / 2 - s[1] * scale, s[2])
    everything, triangles = triangles, in_front(view, triangles)
    corners = [[placed(p) for p in points] for points, _, _ in triangles]
    depth, owner = raster(corners, width, height)
    sun = unit(sun)
    if shadows:
        # The same again as the sun sees it: what is nearest to it is lit.
        side = 5000
        eye = looking(sun)
        flat = [[(dot(p, eye["right"]), dot(p, eye["up"]), dot(p, sun)) for p in t[0]] for t in everything]
        us, vs = [q[0] for t in flat for q in t], [q[1] for t in flat for q in t]
        u0, v0, per = min(us), min(vs), (side - 4) / max(max(us) - min(us), max(vs) - min(vs))
        lit, _ = raster([[((u - u0) * per + 2, (v - v0) * per + 2, w) for u, v, w in t] for t in flat], side, side)
        texel = 1 / per
    colors = [[linear(int(c[i:i + 2], 16) / 255) for i in (1, 3, 5)] for _, _, c in triangles]
    empty = tuple(linear(int(ground[i:i + 2], 16) / 255) for i in (1, 3, 5))
    rows, blank = [], bytes([int(ground[i:i + 2], 16) for i in (1, 3, 5)])
    camera = "fovY" in view
    for y in range(size[1]):
        line = bytearray()
        for x in range(size[0]):
            total, drawn = [0.0, 0.0, 0.0], False
            for sy in range(FINE):
                base = (y * FINE + sy) * width + x * FINE
                for sx in range(FINE):
                    n = owner[base + sx]
                    if n < 0:
                        total = [a + b for a, b in zip(total, empty)]
                        continue
                    drawn = True
                    (ax, ay, aw), (bx, by, bw), (cx, cy, cw) = corners[n]
                    px, py = x * FINE + sx + 0.5, y * FINE + sy + 0.5
                    area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
                    u = ((px - ax) * (cy - ay) - (py - ay) * (cx - ax)) / area
                    v = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / area
                    a, b, c = 1 - u - v, u, v
                    if camera:
                        a, b, c = a * aw, b * bw, c * cw
                        k = a + b + c
                        a, b, c = a / k, b / k, c / k
                    (p, q, r), (l, m, o), _ = triangles[n]
                    normal = unit([a * l[k] + b * m[k] + c * o[k] for k in range(3)])
                    sky = 0.62 + 0.38 * normal[1]
                    direct = max(0.0, dot(normal, sun))
                    if shadows and direct > 0:
                        spot = [a * p[k] + b * q[k] + c * r[k] for k in range(3)]
                        su, sv, sw = (dot(spot, eye["right"]) - u0) * per + 2, (dot(spot, eye["up"]) - v0) * per + 2, dot(spot, sun)
                        # A steep surface is let off more, or its own texels would shade it.
                        slack = texel * (2 + 2 * math.sqrt(max(0.0, 1 - direct * direct)) / max(direct, 0.05))
                        if lit[int(sv) * side + int(su)] > sw + slack:
                            direct = 0.0
                    bright = gain * ((1 - light) * sky + light * direct)
                    total = [t + bright * k for t, k in zip(total, colors[n])]
            line += bytes(coded(t / FINE / FINE) for t in total) if drawn else blank
        rows.append(bytes(line))
    write_png(path, size, rows)


def write_png(path, size, rows):
    packed, before = bytearray(), bytes(size[0] * 3)
    for row in rows:
        # Each byte less the mean of the one before and the one above: smooth shades pack well.
        packed.append(3)
        packed += bytes((v - ((row[i - 3] if i > 2 else 0) + before[i]) // 2) & 255 for i, v in enumerate(row))
        before = row

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", *size, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(packed), 9)) + chunk(b"IEND", b""))
