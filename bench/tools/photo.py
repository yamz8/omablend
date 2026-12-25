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


def mug():
    def f(p):
        r = math.hypot(p[0], p[2])
        wall = max(r - 0.042, abs(p[1]) - 0.048)
        hollow = max(r - 0.036, -0.040 - p[1])
        ring = math.hypot(math.hypot((p[0] - 0.044) / 0.85, p[1]) - 0.029, p[2]) - 0.0065
        return max(solid.join(wall, ring, 0.006), -hollow)
    return solid.mesh(f, (-0.05, -0.055, -0.05), (0.09, 0.055, 0.05), 0.0048)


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
# What it stands on is worked out from the names: the table unless another is told.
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
        ("bottle", bottle, "#2f6b3c", (0.33, -0.24), 0, None),
        ("candlestick", stick, "#b08d57", (-0.2, -0.33), 0, None),
        ("ball", sphere(0.036, 16, 32), "#d9702e", (0.17, -0.33), 0, None),
        ("wedge", prism([(-0.07, 0), (0.07, 0), (-0.07, 0.075)], 0.06), "#7b4a86", (0.49, 0.02), 38, None),
        ("box", box(0.13, 0.08, 0.09), "#5b3d28", (-0.6, 0.2), -52, None),
        ("eraser", box(0.07, 0.022, 0.035), "#e58fa6", (0.12, 0.31), 71, None)]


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
    """The room with everything in a row on the floor, the camera and the sun anywhere. Also which objects are the things."""
    m, about = Model(width=SIZE[0], height=SIZE[1]), {"things": []}
    room(m)
    for i, (_, shape, color, _, _, _) in enumerate(things()):
        about["things"].append(m.add("Thing %d" % (i + 1), shape, (round(-1.4 + 0.25 * i, 3), round(-lowest(shape), 6), 1.3), color=color))
    m.light("Sun", "sun", (2, 4, -0.5), aim((0.55, 0.8, -0.35)), 1.0)
    m.camera((0, 1.2, 3.6), (-4, 0, 0), 50)
    return m, about


def from_a_photo(camera=True, sun=True, shift=0.0, turn=True, stacked=True, count=12, off=None, nudged=False, seen_from=None):
    m, about = start()
    names, tops = [t[0] for t in things()], {}
    for i, (name, shape, _, (x, z), yaw, on) in zip(about["things"], things()):
        n = names.index(name)
        base = TOP if on is None else TOP + INSIDE if on == "bowl" else tops[on]
        tops[name] = base + highest(shape) - lowest(shape)
        if n >= count:
            continue
        if not stacked:
            base = TOP
        # Off by some way, each in another direction, as when places are judged by eye.
        a = 2.4 * n
        m.objects[i]["position"] = [round(x + shift * math.cos(a), 5), round(base - lowest(shape), 6), round(z + shift * math.sin(a), 5)]
        m.objects[i]["rotation"] = [0, yaw if turn else 0, 0]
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


def triangles_of(o):
    """An object's triangles in the world with their normals: smooth, but where a shape has an edge."""
    a = math.radians(o["rotation"][1])
    c, s = math.cos(a), math.sin(a)
    points = [[c * x + s * z + o["position"][0], y + o["position"][1], -s * x + c * z + o["position"][2]] for x, y, z in o["vertices"]]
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
    """What the photograph shows, for the scorer."""
    m = from_a_photo()
    outward(m)
    cam = m.named("Camera")[0]
    return {"camera": dict(draw.looking([a - b for a, b in zip(CAMERA["position"], CAMERA["aim"])]), position=cam["position"], fovY=cam["fov"]),
            "sun": draw.unit(SUN),
            "things": [{"name": t[0], "position": m.objects[i]["position"], "turn": m.objects[i]["rotation"][1],
                        "round": t[4] == 0} for i, t in zip(start()[1]["things"], things())]}


def write_truth(folder):
    with open(os.path.join(folder, "truth.json"), "w") as f:
        json.dump(truth(), f, indent=1)
        f.write("\n")
