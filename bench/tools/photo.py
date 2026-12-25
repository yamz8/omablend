"""The table of from-a-photo: the scene an agent starts from, the photograph, and answers right and wrong.
make_graded.py writes them."""

import json
import math
import os
import sys

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [BENCH]
import draw  # noqa: E402
import solid  # noqa: E402
from model import Model, box, lathe, prism, sphere  # noqa: E402

TOP = 0.75
CAMERA = {"position": (1.18, 1.47, 1.52), "aim": (-0.05, 0.79, -0.06), "fov": 34.0}
# The way to the sun.
SUN = (-0.62, 0.85, 0.42)
SIZE = (1280, 960)


def tube(path, radius, n=16):
    """A closed bar along places in the plane z = 0."""
    v, f = [], []
    for i, (x, y) in enumerate(path):
        (ax, ay), (bx, by) = path[max(0, i - 1)], path[min(len(path) - 1, i + 1)]
        k = math.hypot(bx - ax, by - ay)
        nx, ny = -(by - ay) / k, (bx - ax) / k
        for j in range(n):
            c, s = radius * math.cos(2 * math.pi * j / n), radius * math.sin(2 * math.pi * j / n)
            v.append([x + c * nx, y + c * ny, s])
    for i in range(len(path) - 1):
        f += [[i * n + j, i * n + (j + 1) % n, (i + 1) * n + (j + 1) % n, (i + 1) * n + j] for j in range(n)]
    return v, f + [list(range(n))[::-1], [(len(path) - 1) * n + j for j in range(n)]]


def both(a, b):
    """Two shapes in one object."""
    return a[0] + b[0], a[1] + [[i + len(a[0]) for i in face] for face in b[1]]


def mug():
    body = turned([(0, 0), (0.036, 0), (0.041, 0.004), (0.042, 0.012), (0.042, 0.094), (0.04, 0.096), (0.037, 0.094), (0.0365, 0.012),
                   (0.033, 0.008), (0, 0.008)], 64)
    turn = [math.pi * (0.5 - i / 24) for i in range(25)]
    return both(body, tube([(0.04 + 0.03 * max(0.0, math.cos(a)), 0.05 + 0.029 * math.sin(a)) for a in turn], 0.0065))


def lying(shape, radius):
    """A thing that stood on y = 0 laid on its side, its foot toward -X, its middle over the origin."""
    v, f = shape
    half = max(p[1] for p in v) / 2
    return [[y - half, radius - x, z] for x, y, z in v], f


def teapot():
    def f(p):
        d = solid.ball(p, (0, 0, 0), (0.085, 0.066, 0.085))
        d = max(d, -0.055 - p[1])
        d = solid.join(d, solid.capsule(p, (0.06, -0.015, 0), (0.135, 0.045, 0), 0.02, 0.009), 0.015)
        d = solid.join(d, math.hypot(math.hypot(p[0] + 0.085, (p[1] - 0.004) * 0.9) - 0.036, p[2]) - 0.008, 0.008)
        return solid.join(d, solid.ball(p, (0, 0.072, 0), (0.014, 0.014, 0.014)), 0.008)
    return solid.mesh(f, (-0.14, -0.07, -0.1), (0.155, 0.1, 0.1), 0.0087)


def turned(profile, n=48):
    """A lathe whose ends lie on the axis, or so near it that nobody sees."""
    return lathe([(max(r, 0.0004), y) for r, y in profile], n)


# Each thing: its name, shape, colour, and in the photograph where its middle's foot is and which way it is turned.
# The last says what it stands on, the table if nothing.
def things():
    bottle = turned([(0, 0), (0.036, 0), (0.038, 0.01), (0.038, 0.17), (0.03, 0.2), (0.014, 0.23), (0.013, 0.29), (0.016, 0.292),
                     (0.016, 0.3), (0, 0.3)])
    bowl = turned([(0, 0), (0.045, 0), (0.05, 0.008), (0.085, 0.03), (0.105, 0.065), (0.1, 0.066), (0.08, 0.034), (0.045, 0.013), (0, 0.012)], 64)
    stick = turned([(0, 0), (0.05, 0), (0.05, 0.008), (0.02, 0.02), (0.01, 0.04), (0.01, 0.13), (0.022, 0.145), (0.022, 0.16), (0.012, 0.162),
                    (0.012, 0.25), (0, 0.25)])
    pear = turned([(0.032 * math.sin(math.pi * i / 14) * (1 - 0.32 * (1 - math.cos(math.pi * i / 14)) / 2), 0.044 * (1 - math.cos(math.pi * i / 14)))
                   for i in range(15)], 32)
    return [
        ("red book", box(0.25, 0.042, 0.175), "#a03028", (-0.42, -0.12), 24, None),
        ("yellow book", box(0.2, 0.03, 0.135), "#d2a63a", (-0.4, -0.125), -17, "red book"),
        ("teapot", teapot(), "#3f7f86", (0.0, -0.2), 148, None),
        ("mug", mug(), "#34569a", (0.27, 0.1), -62, None),
        ("bowl", bowl, "#e9e4d8", (-0.09, 0.17), 0, None),
        ("pear", pear, "#8fae3c", (-0.09, 0.17), 0, "bowl"),
        ("bottle", lying(bottle, 0.038), "#2f6b3c", (0.38, -0.2), 32, None),
        ("candlestick", stick, "#b08d57", (-0.2, -0.33), 0, None),
        ("wedge", prism([(-0.07, 0), (0.07, 0), (-0.07, 0.075)], 0.06), "#7b4a86", (0.49, 0.02), 38, None)]


INSIDE = 0.012  # the bowl's bottom


def room(m):
    wall, wood = "#dcd6c8", "#9b7650"
    m.add("Floor", box(5, 0.1, 5), (0, -0.05, 0.6), color="#8d8a84")
    m.add("Back wall", box(5, 2.6, 0.1), (0, 1.3, -1.25), color=wall)
    m.add("Table top", box(1.6, 0.04, 0.9), (0, TOP - 0.02, 0), color=wood)
    for x in (-0.74, 0.74):
        for z in (-0.39, 0.39):
            m.add("Table leg", box(0.06, TOP - 0.04, 0.06), (x, (TOP - 0.04) / 2, z), color=wood)
    m.add("Picture", box(0.7, 0.5, 0.03), (-0.75, 1.32, -1.185), color="#5a7486")
    m.add("Skirting", box(5, 0.09, 0.02), (0, 0.045, -1.19), color="#f0ece2")
    m.add("Chest", box(0.8, 0.62, 0.4), (-1.75, 0.31, -0.98), color="#6f7f6a")


def lowest(shape):
    return min(v[1] for v in shape[0])


def highest(shape):
    return max(v[1] for v in shape[0])


def aim(way):
    """The rotation of a light or a camera whose back is this way: it looks along its own -Z, about Y after X."""
    x, y, z = draw.unit(way)
    return [-math.degrees(math.asin(y)), math.degrees(math.atan2(x, z)), 0]


def start():
    """The room with nothing on the table, the camera and the sun anywhere."""
    m = Model(width=SIZE[0], height=SIZE[1])
    room(m)
    m.light("Sun", "sun", (2, 4, -0.5), aim((0.55, 0.8, -0.35)), 1.0)
    m.camera((0, 1.2, 3.6), (-4, 0, 0), 50)
    return m, {}


def from_a_photo(camera=True, sun=True, shift=0.0, turn=True, stacked=True, count=9, nudged=False, seen_from=None, size=1.0, blocks=False):
    m, _ = start()
    tops = {}
    for n, (name, shape, color, (x, z), yaw, on) in enumerate(things()):
        base = TOP if on is None else TOP + INSIDE if on == "bowl" else tops[on]
        low = lowest(shape)
        tops[name] = base + highest(shape) - low
        if n >= count:
            continue
        if not stacked:
            base = TOP
        if blocks:
            lo, hi = ([side(p[k] for p in shape[0]) for k in range(3)] for side in (min, max))
            v, f = box(*[b - a for a, b in zip(lo, hi)])
            shape = [[c + (a + b) / 2 for c, a, b in zip(p, lo, hi)] for p in v], f
        # Off by some way, each in another direction, as when places are judged by eye.
        a = 2.4 * n
        m.add(name.capitalize(), shape, (round(x + shift * math.cos(a), 5), round(base - low * size, 6), round(z + shift * math.sin(a), 5)),
              (0, yaw if turn else 0, 0), color, (size,) * 3)
    light, cam = m.named("Sun")[0], m.named("Camera")[0]
    if sun:
        light["rotation"] = aim(SUN)
    if camera:
        place = list(seen_from or CAMERA["position"])
        cam.update(position=place, rotation=aim([a - b for a, b in zip(place, CAMERA["aim"])]), fov=CAMERA["fov"])
    if nudged:
        m.named("Picture")[0]["position"][0] += 0.1
        m.named("Chest")[0]["position"][2] += 0.1
    return m


def placed(o):
    """An object's points in the world. All here are turned about the upright alone."""
    a = math.radians(o["rotation"][1])
    c, s = math.cos(a), math.sin(a)
    return [[c * x + s * z + o["position"][0], y + o["position"][1], -s * x + c * z + o["position"][2]] for x, y, z in o["vertices"]]


def triangles_of(o):
    """An object's triangles in the world with their normals: smooth, but where a shape has an edge."""
    points = placed(o)
    cut = []
    for f in o["faces"]:
        for t in draw_cut(points, f):
            n = draw.cross([q - p for p, q in zip(points[t[0]], points[t[1]])], [q - p for p, q in zip(points[t[0]], points[t[2]])])
            if draw.dot(n, n) > 1e-24:
                cut.append((t, n, draw.unit(n)))
    at = {}
    for k, (t, _, _) in enumerate(cut):
        for v in t:
            at.setdefault(v, []).append(k)
    out = []
    for t, _, flat in cut:
        normals = []
        for v in t:
            near = [cut[k][1] for k in at[v] if draw.dot(cut[k][2], flat) > 0.75]
            normals.append(draw.unit([sum(n[k] for n in near) for k in range(3)]))
        out.append(([points[v] for v in t], normals, o["material"]["color"]))
    return out


def draw_cut(points, face):
    import geometry
    return [tuple(face[i] for i in t) for t in geometry.ear_clip([points[v] for v in face])]


def outward(m):
    """Every shape faces out, whichever way its faces were written."""
    for o in m.objects:
        if "vertices" not in o:
            continue
        v = o["vertices"]
        bulk = sum(draw.dot(v[f[0]], draw.cross(v[f[i]], v[f[i + 1]])) for f in o["faces"] for i in range(1, len(f) - 1))
        if bulk < 0:
            o["faces"] = [f[::-1] for f in o["faces"]]


def picture(path):
    m = from_a_photo()
    outward(m)
    cam = m.named("Camera")[0]
    view = dict(draw.looking([a - b for a, b in zip(CAMERA["position"], CAMERA["aim"])]), position=cam["position"], fovY=cam["fov"])
    draw.draw(path, [t for o in m.objects if "vertices" in o for t in triangles_of(o)], view, SIZE, SUN, light=0.66, gain=1.35)


def truth():
    """What the photograph shows, for the scorer: the camera, the way to the sun, and each thing's faces in the world."""
    m = from_a_photo()
    outward(m)
    cam, shapes = m.named("Camera")[0], []
    for name, *_ in things():
        o = m.named(name.capitalize())[0]
        shapes.append({"name": name, "vertices": [[round(c, 5) for c in p] for p in placed(o)], "faces": o["faces"]})
    return {"camera": dict(draw.looking([a - b for a, b in zip(CAMERA["position"], CAMERA["aim"])]), position=cam["position"], fovY=cam["fov"]),
            "sun": draw.unit(SUN), "things": shapes}


def write_truth(folder):
    with open(os.path.join(folder, "truth.json"), "w") as f:
        json.dump(truth(), f, separators=(",", ":"))
        f.write("\n")
