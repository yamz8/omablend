#!/usr/bin/env python3
"""Writes the hard tasks' scenes: each start.omablend, each reference.omablend, and the
scorer's test scenes for them in bench/tests/scenes/hard/ (right answers built another
way, and wrong ones), plus the parts of checks.json that name start objects.

    python3 bench/tools/make_hard.py

Everything is computed from a fixed seed, so running it again writes the same files.
Object names in the start scenes say what a thing is (a chair's seat, a plate), never
what is wrong with it or what the task will ask.
"""

import copy
import json
import math
import os
import random

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TASKS = os.path.join(BENCH, "tasks")
SCENES = os.path.join(BENCH, "tests", "scenes", "hard")


def r4(v):
    return [round(x, 5) for x in v]


def thing(name, kind, pos, scale=(1, 1, 1), rot=(0, 0, 0), color="#b8bcc4", **extra):
    o = {"name": name, "kind": kind, "position": r4(pos), "rotation": r4(rot), "scale": r4(scale), "color": color}
    o.update(extra)
    return o


def block(name, lo, hi, color="#b8bcc4", **extra):
    """A cube filling the box lo..hi."""
    return thing(name, "cube", [(a + b) / 2 for a, b in zip(lo, hi)], [b - a for a, b in zip(lo, hi)], color=color, **extra)


def light(name, kind, pos, rot, strength, color="#ffffff", **extra):
    o = {"name": name, "kind": kind, "position": r4(pos), "rotation": r4(rot), "scale": [1, 1, 1], "color": color,
         "light": dict({"strength": strength}, **extra)}
    return o


def aim(frm, to):
    """Euler degrees (X pitch, Y yaw) that turn -Z from frm towards to, as edit's lookAt does."""
    d = [b - a for a, b in zip(frm, to)]
    yaw = math.degrees(math.atan2(-d[0], -d[2]))
    pitch = math.degrees(math.atan2(d[1], math.hypot(d[0], d[2])))
    return [round(pitch, 4), round(yaw, 4), 0]


def camera(pos, target, fov=50):
    return {"name": "Camera", "kind": "camera", "position": r4(pos), "rotation": aim(pos, target), "scale": [1, 1, 1],
            "color": "#ffffff", "camera": {"fov": fov, "active": True}}


def scene(objects, **root):
    s = {"format": "omablend", "version": 2, "objects": objects}
    s.update(root)
    return s


def save(path, s):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(s, f, indent=1)
        f.write("\n")


def rot_y(x, z, deg):
    a = math.radians(deg)
    return x * math.cos(a) + z * math.sin(a), -x * math.sin(a) + z * math.cos(a)


# --- The furnished room (room-repair, move-table) ------------------------------

WOOD, DARK, FABRIC, WALL, METAL = "#9a6b45", "#5c3d2a", "#6f7f8f", "#e6e0d4", "#9098a0"


def chair(out, cx, cz, back, color=WOOD):
    """A dining chair of six objects: seat top at 0.46, its back on the side named (+x, -x, +z, -z)."""
    first = len(out)
    out.append(block("Chair seat", [cx - 0.225, 0.42, cz - 0.225], [cx + 0.225, 0.46, cz + 0.225], color))
    for dx in (0.19, -0.19):
        for dz in (0.19, -0.19):
            out.append(block("Chair leg", [cx + dx - 0.02, 0, cz + dz - 0.02], [cx + dx + 0.02, 0.42, cz + dz + 0.02], color))
    s = 1 if back[0] == "+" else -1
    if back[1] == "x":
        x = cx + s * 0.205
        out.append(block("Chair back", [x - 0.02, 0.46, cz - 0.225], [x + 0.02, 0.96, cz + 0.225], color))
    else:
        z = cz + s * 0.205
        out.append(block("Chair back", [cx - 0.225, 0.46, z - 0.02], [cx + 0.225, 0.96, z + 0.02], color))
    return list(range(first, len(out)))


def room(seed, side_table=False):
    """A living and dining room of about 120 objects, every one standing, resting or hanging as it should.

    Returns the scene and a dict of the places of the objects the tasks are about."""
    rng = random.Random(seed)
    o, idx = [], {}
    o.append(thing("Floor", "plane", [0, 0, 0], [8, 1, 6], color="#c8b8a0"))
    o.append(block("Wall", [-4.1, 0, -3.1], [4.1, 2.8, -3.0], WALL))
    o.append(block("Wall", [-4.1, 0, -3.0], [-4.0, 2.8, 3.0], WALL))
    o.append(block("Wall", [4.0, 0, -3.0], [4.1, 2.8, 3.0], WALL))

    # Dining table at (-1.8, -1.0), its top 1.8 x 1.0 with its upper face at 0.8.
    tx, tz = -1.8, -1.0
    o.append(block("Table", [tx - 0.9, 0.74, tz - 0.5], [tx + 0.9, 0.8, tz + 0.5], WOOD))
    for dx in (0.8, -0.8):
        for dz in (0.4, -0.4):
            o.append(block("Table leg", [tx + dx - 0.035, 0, tz + dz - 0.035], [tx + dx + 0.035, 0.74, tz + dz + 0.035], WOOD))
    chairs = []
    for x in (tx - 0.45, tx + 0.45):
        chairs.append(chair(o, x, tz - 0.875, "-z"))
        chairs.append(chair(o, x, tz + 0.875, "+z"))
    chairs.append(chair(o, tx - 1.275, tz, "-x"))
    chairs.append(chair(o, tx + 1.275, tz, "+x"))
    idx["chairs"] = chairs
    for x, z in [(tx - 0.45, tz - 0.3), (tx + 0.45, tz - 0.3), (tx - 0.45, tz + 0.3), (tx + 0.45, tz + 0.3),
                 (tx - 0.7, tz), (tx + 0.7, tz)]:
        o.append(thing("Plate", "cylinder", [x, 0.8075, z], [0.24, 0.015, 0.24], color="#f4f1ea"))
    o.append(thing("Bowl", "sphere", [tx, 0.86, tz], [0.3, 0.12, 0.3], color="#c98b4a"))
    for x in (tx - 0.2, tx + 0.2):
        o.append(thing("Glass", "cylinder", [x, 0.86, tz + 0.12], [0.07, 0.12, 0.07], color="#cfe3ea", roughness=0.1))
    idx["lamp"] = len(o)
    o.append(light("Ceiling lamp", "spot", [tx, 2.6, tz], [-90, 0, 0], 30, "#fff1dc", angle=70))

    # The sofa against the back wall, its seat facing +Z.
    sx = 1.8
    o.append(block("Sofa", [sx - 1.0, 0, -2.95], [sx + 1.0, 0.4, -2.15], FABRIC))
    o.append(block("Sofa back", [sx - 1.0, 0.4, -2.95], [sx + 1.0, 0.9, -2.75], FABRIC))
    o.append(block("Sofa arm", [sx - 1.2, 0, -2.95], [sx - 1.0, 0.6, -2.15], FABRIC))
    o.append(block("Sofa arm", [sx + 1.0, 0, -2.95], [sx + 1.2, 0.6, -2.15], FABRIC))
    for k in (-1, 0, 1):
        o.append(block("Cushion", [sx + 0.66 * k - 0.32, 0.4, -2.73], [sx + 0.66 * k + 0.32, 0.52, -2.15], "#7f8f9f"))
    idx["stool"] = len(o)
    o.append(block("Footstool", [3.1, 0, -2.6], [3.6, 0.4, -2.1], "#8a6f5a"))
    o.append(block("Rug", [0.6, 0, -1.9], [3.0, 0.01, -0.3], "#a05050"))
    cx, cz = 1.8, -1.1
    o.append(block("Coffee table", [cx - 0.55, 0.40, cz - 0.3], [cx + 0.55, 0.44, cz + 0.3], DARK))
    for dx in (0.48, -0.48):
        for dz in (0.23, -0.23):
            o.append(block("Coffee table leg", [cx + dx - 0.025, 0.01, cz + dz - 0.025], [cx + dx + 0.025, 0.40, cz + dz + 0.025], DARK))
    o.append(block("Book", [cx - 0.35, 0.44, cz - 0.1], [cx - 0.05, 0.48, cz + 0.12], "#3a5a8a"))
    o.append(thing("Bowl", "sphere", [cx + 0.25, 0.49, cz], [0.2, 0.1, 0.2], color="#d8d0c0"))

    # Bookcase against the left wall: two sides, three boards and two shelves, books on them.
    bz = 1.7
    o.append(block("Bookcase side", [-4.0, 0, bz - 0.5], [-3.65, 1.8, bz - 0.47], WOOD))
    o.append(block("Bookcase side", [-4.0, 0, bz + 0.47], [-3.65, 1.8, bz + 0.5], WOOD))
    for y0 in (0.0, 0.6, 1.2, 1.77):
        o.append(block("Shelf", [-4.0, y0, bz - 0.47], [-3.65, y0 + 0.03, bz + 0.47], WOOD))
    for shelf in (0.03, 0.63, 1.23):
        z = bz - 0.45
        for _ in range(3 if shelf < 1 else 2):
            w, h = rng.choice([0.04, 0.05, 0.06]), rng.choice([0.24, 0.28, 0.32])
            o.append(block("Book", [-3.92, shelf, z], [-3.70, shelf + h, z + w],
                           rng.choice(["#8a3a3a", "#3a6a4a", "#2a4a7a", "#c0a060"])))
            z += w + rng.choice([0.0, 0.01, 0.02])

    # Sideboard against the right wall with things on it.
    o.append(block("Sideboard", [3.55, 0, 0.6], [4.0, 0.8, 2.2], DARK))
    idx["vase"] = len(o)
    o.append(thing("Vase", "cylinder", [3.78, 0.975, 1.0], [0.15, 0.35, 0.15], color="#4a7a8a"))
    for z in (1.5, 1.7):
        o.append(thing("Candle", "cylinder", [3.78, 0.925, z], [0.05, 0.25, 0.05], color="#f0e8d0"))
    o.append(thing("Bowl", "sphere", [3.75, 0.85, 2.0], [0.25, 0.1, 0.25], color="#b06a3a"))

    # A wall shelf above the sofa and two pictures: these hang on the walls.
    o.append(block("Wall shelf", [sx - 0.6, 1.5, -3.0], [sx + 0.6, 1.53, -2.8], WOOD))
    for k, x in enumerate((sx - 0.4, sx, sx + 0.35)):
        o.append(block("Ornament", [x - 0.05, 1.53, -2.95], [x + 0.05, 1.53 + 0.1 + 0.04 * k, -2.85], "#d0c090"))
    o.append(block("Picture", [3.96, 1.2, -1.4], [4.0, 1.7, -0.6], "#304050"))
    o.append(block("Picture", [tx - 0.4, 1.3, -3.0], [tx + 0.4, 1.9, -2.96], "#506040"))

    # Floor lamps: a base, a pole, a shade, and a light inside the shade.
    for lx, lz in ((0.3, -2.6), (3.6, -0.1)):
        o.append(thing("Lamp base", "cylinder", [lx, 0.015, lz], [0.3, 0.03, 0.3], color=METAL))
        o.append(thing("Lamp pole", "cylinder", [lx, 0.78, lz], [0.03, 1.5, 0.03], color=METAL))
        o.append(thing("Lamp shade", "cone", [lx, 1.68, lz], [0.4, 0.3, 0.4], color="#f0e6d0"))
        o.append(light("Lamp light", "point", [lx, 1.6, lz], [0, 0, 0], 3, "#ffe8c8"))

    # Plants: a pot and the plant on it.
    plants = []
    for px, pz in ((-3.6, -2.6), (3.65, 2.65), (-0.3, 2.5)):
        plants.append(len(o))
        o.append(thing("Pot", "cylinder", [px, 0.15, pz], [0.3, 0.3, 0.3], color="#a0522d"))
        o.append(thing("Plant", "sphere", [px, 0.525, pz], [0.45, 0.45, 0.45], color="#3f7f3f"))
    idx["plants"] = plants

    if side_table:
        # A small round table by the sofa with a tea tray on it, and a basket on the floor beside it.
        ox, oz = -0.2, -1.9
        first = len(o)
        o.append(thing("Side table", "cylinder", [ox, 0.58, oz], [0.6, 0.04, 0.6], color=WOOD))
        o.append(thing("Side table stem", "cylinder", [ox, 0.31, oz], [0.08, 0.5, 0.08], color=WOOD))
        o.append(thing("Side table foot", "cylinder", [ox, 0.03, oz], [0.4, 0.06, 0.4], color=WOOD))
        idx["side_table"] = list(range(first, len(o)))
        first = len(o)
        o.append(block("Tray", [ox - 0.2, 0.6, oz - 0.15], [ox + 0.2, 0.62, oz + 0.15], "#c0c0c8"))
        o.append(thing("Teapot", "sphere", [ox - 0.08, 0.70, oz], [0.16, 0.16, 0.16], color="#f0f0f0"))
        for dz in (-0.07, 0.07):
            o.append(thing("Saucer", "cylinder", [ox + 0.1, 0.625, oz + dz], [0.12, 0.01, 0.12], color="#f0f0f0"))
            o.append(thing("Cup", "cylinder", [ox + 0.1, 0.67, oz + dz], [0.07, 0.08, 0.07], color="#f0f0f0"))
        o.append(thing("Bud vase", "cylinder", [ox, 0.675, oz + 0.22], [0.08, 0.15, 0.08], color="#4a7a8a"))
        idx["on_side_table"] = list(range(first, len(o)))
        o.append(block("Basket", [0.05, 0, -2.05], [0.35, 0.25, -1.75], "#b89a6a"))
        o.append(block("Magazine", [0.08, 0.25, -2.0], [0.32, 0.27, -1.82], "#c04040"))

    o.append(light("Window light", "sun", [2, 5, 4], aim([2, 5, 4], [0, 0, -1]), 1.2, "#fff4e0"))
    o.append(camera([0, 2.4, 6.8], [0, 0.7, -0.6], 55))
    return scene(o, render={"width": 1280, "height": 720}), idx


def room_with_mistakes():
    s, idx = room(7)
    o = s["objects"]
    chair = idx["chairs"][5]                     # the chair at the table's +X end
    for i in chair:
        o[i]["position"][1] = round(o[i]["position"][1] + 0.12, 5)
    o[idx["vase"]]["position"][1] = round(o[idx["vase"]]["position"][1] - 0.08, 5)
    o[idx["stool"]]["position"][0] = round(o[idx["stool"]]["position"][0] - 0.2, 5)   # into the sofa's arm
    o[idx["lamp"]]["rotation"] = [90, 0, 0]                                           # shining up
    # The last plant and its pot, a second time on the same spot, just before the lights.
    p = idx["plants"][2]
    dup = [len(o) - 2, len(o) - 1]
    copies = [copy.deepcopy(o[p]), copy.deepcopy(o[p + 1])]
    s["objects"] = o[:-2] + copies + o[-2:]
    mistakes = {"chair": chair, "vase": [idx["vase"]], "stool": [idx["stool"]], "lamp": idx["lamp"], "duplicate": dup,
                "duplicate_of": [p, p + 1]}
    return s, mistakes


def room_repaired(start, m):
    s = copy.deepcopy(start)
    o = s["objects"]
    for i in m["chair"]:
        o[i]["position"][1] = round(o[i]["position"][1] - 0.12, 5)
    o[m["vase"][0]]["position"][1] = round(o[m["vase"][0]]["position"][1] + 0.08, 5)
    o[m["stool"][0]]["position"][0] = round(o[m["stool"][0]]["position"][0] + 0.2, 5)
    o[m["lamp"]]["rotation"] = [-90, 0, 0]
    s["objects"] = [x for i, x in enumerate(o) if i not in m["duplicate"]]
    return s


# --- The café (chairs-taller) ------------------------------------------------

def cafe_chair(out, cx, cz, yaw, color):
    """A chair of three objects (seat, four legs as one object with two arrays, back), facing local -Z turned by yaw."""
    first = len(out)
    out.append(thing("Seat", "cube", [cx, 0.44, cz], [0.42, 0.04, 0.42], [0, yaw, 0], color))
    lx, lz = rot_y(0.18, 0.18, yaw)
    out.append(thing("Legs", "cube", [cx + lx, 0.21, cz + lz], [0.035, 0.42, 0.035], [0, yaw, 0], color,
                     modifiers=[{"type": "array", "count": 2, "offset": [-0.36, 0, 0]},
                                {"type": "array", "count": 2, "offset": [0, 0, -0.36]}]))
    bx, bz = rot_y(0, 0.1925, yaw)
    out.append(thing("Back", "cube", [cx + bx, 0.685, cz + bz], [0.42, 0.45, 0.035], [0, yaw, 0], color))
    return list(range(first, len(out)))


def cafe():
    rng = random.Random(11)
    o, idx = [], {}
    o.append(thing("Floor", "plane", [0, 0, 0], [12, 1, 9], color="#b8a890"))
    o.append(block("Wall", [-6.1, 0, -4.6], [6.1, 3.0, -4.5], WALL))
    o.append(block("Wall", [-6.1, 0, -4.5], [-6.0, 3.0, 4.5], WALL))
    # The counter along the back wall with four stools in front of it.
    o.append(block("Counter", [-5.0, 0, -4.5], [-1.0, 1.05, -3.9], DARK))
    o.append(block("Counter top", [-5.05, 1.05, -4.5], [-0.95, 1.09, -3.85], "#d0d0d0"))
    for k in range(4):
        x = -4.5 + 1.0 * k
        o.append(thing("Stool seat", "cylinder", [x, 0.73, -3.4], [0.36, 0.05, 0.36], color="#303030"))
        o.append(thing("Stool stem", "cylinder", [x, 0.355, -3.4], [0.06, 0.71, 0.06], color=METAL))
    colours = ["#9a6b45", "#5c7a5c", "#8a5a6a", "#6a6a8a"]
    chairs = {}

    def square_table(x, z, sides):
        o.append(block("Table top", [x - 0.4, 0.72, z - 0.4], [x + 0.4, 0.76, z + 0.4], WOOD))
        o.append(thing("Table legs", "cube", [x + 0.35, 0.36, z + 0.35], [0.04, 0.72, 0.04], color=WOOD,
                       modifiers=[{"type": "array", "count": 2, "offset": [-0.7, 0, 0]},
                                  {"type": "array", "count": 2, "offset": [0, 0, -0.7]}]))
        out = []
        for side in sides:
            dx, dz = {"+x": (0.75, 0), "-x": (-0.75, 0), "+z": (0, 0.75), "-z": (0, -0.75)}[side]
            yaw = {"+x": 90, "-x": -90, "+z": 0, "-z": 180}[side]
            out.append(cafe_chair(o, x + dx, z + dz, yaw, rng.choice(colours)))
        o.append(thing("Plate", "cylinder", [x, 0.7675, z], [0.24, 0.015, 0.24], color="#f4f1ea"))
        return out

    chairs["a"] = square_table(-3.5, 0.0, ["+x", "-x", "+z", "-z"])
    chairs["b"] = square_table(-3.5, 2.8, ["+x", "-x", "-z"])
    chairs["c"] = square_table(0.0, 3.0, ["+x", "-x"])
    # The long table along X with three chairs a side.
    lx, lz = 0.5, -1.6
    o.append(block("Long table top", [lx - 1.5, 0.72, lz - 0.45], [lx + 1.5, 0.76, lz + 0.45], WOOD))
    o.append(thing("Long table legs", "cube", [lx + 1.4, 0.36, lz + 0.38], [0.05, 0.72, 0.05], color=WOOD,
                   modifiers=[{"type": "array", "count": 2, "offset": [-2.8, 0, 0]},
                              {"type": "array", "count": 2, "offset": [0, 0, -0.76]}]))
    long_chairs = []
    for x in (lx - 0.9, lx, lx + 0.9):
        long_chairs.append(cafe_chair(o, x, lz + 0.8, 0, rng.choice(colours)))
        long_chairs.append(cafe_chair(o, x, lz - 0.8, 180, rng.choice(colours)))
        o.append(thing("Plate", "cylinder", [x, 0.7675, lz + 0.22], [0.24, 0.015, 0.24], color="#f4f1ea"))
        o.append(thing("Plate", "cylinder", [x, 0.7675, lz - 0.22], [0.24, 0.015, 0.24], color="#f4f1ea"))
    chairs["long"] = long_chairs
    # The round table by the window side, five chairs round it at 72 degrees.
    rx, rz = 3.6, 1.2
    o.append(thing("Round table top", "cylinder", [rx, 0.74, rz], [1.1, 0.04, 1.1], color=WOOD))
    o.append(thing("Round table stem", "cylinder", [rx, 0.38, rz], [0.1, 0.68, 0.1], color=WOOD))
    o.append(thing("Round table foot", "cylinder", [rx, 0.02, rz], [0.5, 0.04, 0.5], color=WOOD))
    round_chairs = []
    for k in range(5):
        phi = 90 + 72 * k + 15
        cx, cz = rx + 0.9 * math.cos(math.radians(phi)), rz + 0.9 * math.sin(math.radians(phi))
        round_chairs.append(cafe_chair(o, cx, cz, 90 - phi, rng.choice(colours)))
    chairs["round"] = round_chairs
    for k in range(3):
        a = math.radians(30 + 120 * k)
        o.append(thing("Cup", "cylinder", [rx + 0.3 * math.cos(a), 0.8, rz + 0.3 * math.sin(a)], [0.08, 0.08, 0.08], color="#f4f1ea"))
    o.append(thing("Vase", "cylinder", [rx, 0.86, rz], [0.12, 0.2, 0.12], color="#4a7a8a"))
    for px, pz in ((-5.6, 4.0), (5.5, -4.0), (5.5, 4.0), (-5.6, -3.4)):
        o.append(thing("Pot", "cylinder", [px, 0.2, pz], [0.4, 0.4, 0.4], color="#a0522d"))
        o.append(thing("Plant", "sphere", [px, 0.75, pz], [0.7, 0.7, 0.7], color="#3f7f3f"))
    for x, z in ((-3.5, 0.0), (0.5, -1.6), (3.6, 1.2), (-3.5, 2.8)):
        o.append(light("Pendant", "spot", [x, 2.7, z], [-90, 0, 0], 25, "#fff1dc", angle=60))
    o.append(light("Daylight", "sun", [6, 6, 5], aim([6, 6, 5], [0, 0, 0]), 1.0, "#fff4e0"))
    o.append(camera([1.0, 4.5, 9.0], [0.2, 0.5, 0.0], 50))
    idx["chairs"] = chairs
    return scene(o, render={"width": 1280, "height": 720}), idx


def taller(s, chairs, k=1.1):
    """Each chair 1.1 times as tall from the floor: every object's height and height above the floor scaled."""
    s = copy.deepcopy(s)
    for c in chairs:
        for i in c:
            o = s["objects"][i]
            o["position"][1] = round(o["position"][1] * k, 6)
            o["scale"][1] = round(o["scale"][1] * k, 6)
    return s


# --- The yard (cart-delay) ---------------------------------------------------

def keys(pairs, ease="smooth"):
    return [{"frame": f, "value": v, "ease": ease} for f, v in pairs]


def yard():
    o, idx = [], {}
    o.append(thing("Ground", "plane", [0, 0, 0], [20, 1, 12], color="#9aa078"))
    o.append(block("Barn", [-9, 0, -5.5], [-5, 3, -3.5], "#8a3a2a"))
    # The cart: a body with four wheels, a pole and a flag, the wheels, pole and flag its children.
    body = len(o)
    x0, x1 = -6.0, 4.0
    o.append(block("Cart", [x0 - 0.8, 0.35, -0.45], [x0 + 0.8, 0.75, 0.45], "#8a6a3a",
                   tracks=[{"channel": "position", "keys": keys([(1, [x0, 0.55, 0]), (10, [x0, 0.55, 0]),
                                                                  (80, [x1, 0.55, 0])])}]))
    for dx in (0.55, -0.55):
        for z in (0.5, -0.5):
            o.append(thing("Wheel", "cylinder", [x0 + dx, 0.3, z], [0.6, 0.1, 0.6], [90, 0, 0], "#3a2a1a", parent=body))
    o.append(block("Pole", [x0 - 0.75, 0.75, -0.03], [x0 - 0.69, 1.75, 0.03], "#5a4a3a", parent=body))
    flag = len(o)
    wave = [(1, [0, 0, 0])] + [(f, [25 if (f // 6) % 2 else -25, 0, 0]) for f in range(10, 85, 6)] + [(86, [0, 0, 0])]
    o.append(block("Flag", [x0 - 0.69, 1.45, -0.01], [x0 - 0.29, 1.7, 0.01], "#c03030", parent=body,
                   tracks=[{"channel": "rotation", "keys": keys(wave)}]))
    idx["cart"] = list(range(body, flag))
    idx["flag"] = [flag]
    crate = len(o)
    o.append(block("Crate", [x0 - 0.25, 0.75, -0.25], [x0 + 0.25, 1.25, 0.25], "#c09050",
                   tracks=[{"channel": "position", "keys": keys([(1, [x0, 1.0, 0]), (10, [x0, 1.0, 0]),
                                                                  (80, [x1, 1.0, 0])])}]))
    idx["crate"] = [crate]
    # A second cart, parked, with its own wheels.
    pb = len(o)
    o.append(block("Cart", [2.2, 0.35, -3.45], [3.8, 0.75, -2.55], "#7a6a4a"))
    for dx in (0.55, -0.55):
        for z in (-2.5, -3.5):
            o.append(thing("Wheel", "cylinder", [3.0 + dx, 0.3, z], [0.6, 0.1, 0.6], [90, 0, 0], "#3a2a1a", parent=pb))
    # A windmill whose sails turn all the time, a gate that swings, a ball that bounces, a bird that flies.
    o.append(block("Mill tower", [6.5, 0, -4.5], [7.5, 4, -3.5], "#d0c8b8"))
    o.append(block("Sails", [5.5, 2.95, -3.45], [8.5, 3.25, -3.35], "#f0f0f0",
                   tracks=[{"channel": "rotation", "keys": keys([(1, [0, 0, 0]), (120, [0, 0, 360])], "linear")}]))
    o.append(block("Gate post", [-1.6, 0, 3.4], [-1.4, 1.2, 3.6], DARK))
    o.append(block("Gate", [-1.4, 0.1, 3.47], [0.0, 1.1, 3.53], "#8a7a5a",
                   tracks=[{"channel": "rotation", "keys": keys([(1, [0, 0, 0]), (30, [0, 0, 0]), (60, [0, 70, 0]),
                                                                  (100, [0, 70, 0])])}]))
    bounce = [(1, [5, 2.0, 2]), (13, [5, 0.25, 2]), (25, [5, 1.6, 2]), (37, [5, 0.25, 2]), (49, [5, 1.2, 2]),
              (61, [5, 0.25, 2])]
    o.append(thing("Ball", "sphere", [5, 2.0, 2], [0.5, 0.5, 0.5], color="#3060c0",
                   tracks=[{"channel": "position", "keys": keys(bounce)}]))
    o.append(thing("Bird", "sphere", [-8, 4, 3], [0.3, 0.2, 0.5], color="#202020",
                   tracks=[{"channel": "position", "keys": keys([(20, [-8, 4, 3]), (110, [8, 4.5, -2])], "linear")}]))
    for x, z in ((-3.5, -3.0), (-3.0, -3.6), (0.5, -4.0)):
        o.append(thing("Barrel", "cylinder", [x, 0.4, z], [0.6, 0.8, 0.6], color="#7a5a3a"))
    o.append(light("Sun", "sun", [4, 8, 6], aim([4, 8, 6], [0, 0, 0]), 1.3, "#fff4e0"))
    o.append(camera([0, 5, 13], [0, 0.8, 0], 50))
    return scene(o, render={"width": 1280, "height": 720}, animation={"first": 1, "last": 120, "fps": 24}), idx


def delayed(s, objects, n=12):
    """Every key of these objects n frames later."""
    s = copy.deepcopy(s)
    for i in objects:
        for t in s["objects"][i].get("tracks", []):
            for k in t["keys"]:
                k["frame"] += n
    return s


# --- Shapes ------------------------------------------------------------------

def lathe(profile, segments, close_axis=True):
    """A closed solid of revolution about Y from a profile of (r, y) points running round its cross-section.

    Points with r = 0 sit on the axis and are shared between segments, so the surface closes there."""
    verts, ring = [], []
    for r, y in profile:
        if r == 0:
            ring.append([len(verts)] * segments)
            verts.append([0, y, 0])
        else:
            row = []
            for k in range(segments):
                a = 2 * math.pi * k / segments
                row.append(len(verts))
                verts.append([round(r * math.cos(a), 6), y, round(r * math.sin(a), 6)])
            ring.append(row)
    faces = []
    n = len(profile)
    for i in range(n if not close_axis else n - 1):
        a, b = ring[i], ring[(i + 1) % n]
        for k in range(segments):
            k2 = (k + 1) % segments
            quad = [a[k], a[k2], b[k2], b[k]]
            face = []
            for v in quad:
                if v not in face:
                    face.append(v)
            if len(face) >= 3:
                faces.append(face)
    return {"vertices": verts, "faces": faces}


def tube(path, radius, sides=12):
    """A closed tube of the given radius along a path of points in the X-Y plane, capped at both ends."""
    verts, rings = [], []
    for i, p in enumerate(path):
        a, b = path[max(i - 1, 0)], path[min(i + 1, len(path) - 1)]
        t = [b[0] - a[0], b[1] - a[1]]
        ln = math.hypot(*t)
        nx, ny = -t[1] / ln, t[0] / ln        # the normal in the plane
        row = []
        for k in range(sides):
            a2 = 2 * math.pi * k / sides
            c, s = math.cos(a2) * radius, math.sin(a2) * radius
            row.append(len(verts))
            verts.append([round(p[0] + nx * c, 6), round(p[1] + ny * c, 6), round(s, 6)])
        rings.append(row)
    faces = []
    for a, b in zip(rings, rings[1:]):
        for k in range(sides):
            k2 = (k + 1) % sides
            faces.append([a[k], b[k], b[k2], a[k2]])
    faces.append(list(reversed(rings[0])))
    faces.append(list(rings[-1]))
    return {"vertices": verts, "faces": faces}


def mesh_thing(name, m, color="#d8d0c0", pos=(0, 0, 0)):
    return {"name": name, "kind": "mesh", "position": list(pos), "rotation": [0, 0, 0], "scale": [1, 1, 1],
            "color": color, "mesh": m}


def mug_body(outer=0.4, inner=0.34, height=1.0, bottom=0.1, segments=48):
    return lathe([(0, 0), (outer, 0), (outer, height), (inner, height), (inner, bottom), (0, bottom)], segments)


def mug_handle(x_root=0.39, reach=0.28, y_mid=0.5, half=0.3, radius=0.045, steps=24):
    path = [(x_root + reach * math.cos(t), y_mid + half * math.sin(t))
            for t in [math.pi / 2 - math.pi * i / steps for i in range(steps + 1)]]
    return tube(path, radius)


def mug_reference():
    return scene([mesh_thing("Mug", mug_body()), mesh_thing("Handle", mug_handle())] + studio([0, 0.5, 0], 3.2))


def studio(target, dist):
    return [thing("Floor", "plane", [0, 0, 0], [8, 1, 8], color="#d8d2c8"),
            light("Key", "sun", [3, 5, 3], aim([3, 5, 3], target), 1.2, "#fff4e0"),
            camera([dist * 0.6, target[1] + dist * 0.45, dist * 0.8], target, 40)]


def ring_of_boxes(n, r_in, r_out, y0, y1, width, name="Wall piece", color="#d8d0c0"):
    out = []
    for k in range(n):
        a = 360 * k / n
        r = (r_in + r_out) / 2
        x, z = r * math.cos(math.radians(a)), r * math.sin(math.radians(a))
        # Turned so the box's X runs outwards: yaw about Y by -a.
        out.append(thing(name, "cube", [x, (y0 + y1) / 2, z], [r_out - r_in, y1 - y0, width], [0, -a, 0], color))
    return out


def mug_blocks():
    """The same mug from primitives: 32 boxes round a disc, and a handle of three boxes."""
    o = ring_of_boxes(32, 0.34, 0.40, 0.0, 1.0, 0.08)
    o.append(thing("Bottom", "cylinder", [0, 0.05, 0], [0.8, 0.1, 0.8], color="#d8d0c0"))
    o.append(block("Handle top", [0.38, 0.72, -0.05], [0.68, 0.8, 0.05], "#d8d0c0"))
    o.append(block("Handle bottom", [0.38, 0.2, -0.05], [0.68, 0.28, 0.05], "#d8d0c0"))
    o.append(block("Handle side", [0.6, 0.2, -0.05], [0.68, 0.8, 0.05], "#d8d0c0"))
    return scene(o + studio([0, 0.5, 0], 3.2))


def turned(m, deg):
    out = copy.deepcopy(m)
    for v in out["vertices"]:
        v[0], v[2] = [round(c, 6) for c in rot_y(v[0], v[2], deg)]
    return out


def extrude(outline, z0, z1):
    """A closed prism from a polygon outline (counter-clockwise in X-Y) between z0 and z1."""
    n = len(outline)
    verts = [[x, y, z1] for x, y in outline] + [[x, y, z0] for x, y in outline]
    faces = [list(range(n)), [n + i for i in reversed(range(n))]]
    for i in range(n):
        j = (i + 1) % n
        faces.append([i, n + i, n + j, j])
    return {"vertices": [r4(v) for v in verts], "faces": faces}


def arch_outline(half=0.6, spring=1.6, wall=(2.0, 3.0), segments=24):
    w, h = wall
    out = [(-w, 0), (-half, 0), (-half, spring)]
    for i in range(1, segments):
        a = math.pi - math.pi * i / segments
        out.append((half * math.cos(a), spring + half * math.sin(a)))
    out += [(half, spring), (half, 0), (w, 0), (w, h), (-w, h)]
    return out


def archway_reference():
    return scene([mesh_thing("Wall", extrude(arch_outline(), -0.2, 0.2), "#c8b8a0")] + studio([0, 1.4, 0], 7))


def archway_steps():
    """The same wall from boxes alone: two piers, a lintel, and the arch's shoulders as thin steps."""
    c = "#c8b8a0"
    o = [block("Pier", [-2, 0, -0.2], [-0.6, 3, 0.2], c), block("Pier", [0.6, 0, -0.2], [2, 3, 0.2], c),
         block("Lintel", [-0.6, 2.2, -0.2], [0.6, 3, 0.2], c)]
    h = 0.02
    for i in range(30):
        y0, y1 = 1.6 + i * h, 1.6 + (i + 1) * h
        inner = math.sqrt(max(0.0, 0.36 - (y0 - 1.6) ** 2))
        o.append(block("Step", [-0.6, y0, -0.2], [-inner, y1, 0.2], c))
        o.append(block("Step", [inner, y0, -0.2], [0.6, y1, 0.2], c))
    return scene(o + studio([0, 1.4, 0], 7))


def gear_outline(teeth=12, root=0.8, tip=1.0, root_half=8.5, tip_half=6.5, per_gap=4):
    pts = []
    step = 360 / teeth
    for k in range(teeth):
        c = k * step
        pts += [(root, c - root_half), (tip, c - tip_half), (tip, c + tip_half), (root, c + root_half)]
        gap = step - 2 * root_half
        for i in range(1, per_gap):
            pts.append((root, c + root_half + gap * i / per_gap))
    return pts


def gear_mesh(teeth=12, root=0.8, tip=1.0, hole=0.2, thick=0.3):
    """A flat gear between y = 0 and thick: quads from the hole's edge out to the toothed rim, top and bottom."""
    outline = gear_outline(teeth, root, tip) if teeth else [(root, a) for a in range(0, 360, 5)]
    verts = []
    n = len(outline)
    for y in (0, thick):
        for r, a in outline:
            verts.append(r4([r * math.cos(math.radians(a)), y, r * math.sin(math.radians(a))]))
        for r, a in outline:
            verts.append(r4([hole * math.cos(math.radians(a)), y, hole * math.sin(math.radians(a))]))
    ob, ib, ot, it = 0, n, 2 * n, 3 * n
    faces = []
    for i in range(n):
        j = (i + 1) % n
        faces.append([ot + i, it + i, it + j, ot + j])     # top
        faces.append([ob + j, ib + j, ib + i, ob + i])     # bottom
        faces.append([ob + i, ot + i, ot + j, ob + j])     # rim
        faces.append([ib + j, it + j, it + i, ib + i])     # hole
    return {"vertices": verts, "faces": faces}


def gear_reference():
    return scene([mesh_thing("Gear", gear_mesh(), "#a0a8b0")] + studio([0, 0.15, 0], 4.5))


def gear_blocks(teeth=12):
    """The same gear from boxes: 24 round the hole out to the root, and one per tooth."""
    o = ring_of_boxes(24, 0.2, 0.82, 0, 0.3, 0.22, "Ring piece", "#a0a8b0")
    for k in range(teeth):
        a = 360 * k / teeth
        x, z = 0.875 * math.cos(math.radians(a)), 0.875 * math.sin(math.radians(a))
        o.append(thing("Tooth", "cube", [x, 0.15, z], [0.25, 0.3, 0.237], [0, -a, 0], "#a0a8b0"))
    return scene(o + studio([0, 0.15, 0], 4.5))


# --- checks.json -------------------------------------------------------------
# The hard tasks' checks are written here, beside the scenes, because those
# that compare with a start scene name its objects by their place in it.

def ring(r, y, angles=48, **extra):
    return dict({"ring": [0, 0], "r": r, "y": y, "angles": angles}, **extra)


def heights(lo, hi, n):
    return [round(lo + (hi - lo) * i / (n - 1), 4) for i in range(n)]


def write_checks(task, body, tier="hard"):
    body = dict({"task": task, "tier": tier, "tolerance": 0.02}, **body)
    save(os.path.join(TASKS, task, "checks.json"), body)


def all_checks(notes):
    m = notes["room-repair"]
    room_floor = {"min": [-4, -3], "max": [4, 3]}
    write_checks("room-repair", {"start": {"file": "start.omablend", "as": "room.omablend"}, "checks": [
        {"id": "chair", "type": "moved", "subject": m["chair"], "weight": 2, "onFloor": True, "clear": True,
         "offset": {"x": [-0.1, 0.1], "y": [-0.2, 0], "z": [-0.1, 0.1]},
         "says": "The dining chair standing 0.12 above the floor is put down on it where it stands."},
        {"id": "vase", "type": "moved", "subject": m["vase"], "weight": 2, "restsOn": True, "clear": True,
         "offset": {"x": [-0.05, 0.05], "y": [0, 0.2], "z": [-0.05, 0.05]},
         "says": "The vase sunk 0.08 into the sideboard is raised to stand on it."},
        {"id": "footstool", "type": "moved", "subject": m["stool"], "weight": 2, "onFloor": True, "clear": True,
         "offset": {"x": [-0.6, 0.6], "z": [-0.6, 0.6]},
         "says": "The footstool pushed 0.1 into the sofa's arm is moved out, within 0.6 of where it was, clear of everything."},
        {"id": "duplicate", "type": "moved", "subject": m["duplicate"], "weight": 2, "once": True,
         "says": "The pot and plant that are there twice, one copy inside the other, are there once."},
        {"id": "lamp", "type": "light_aims", "light": m["lamp"], "weight": 2, "floor": room_floor,
         "says": "The spot light over the dining table, shining up, shines down into the room from where it is."},
        {"id": "unchanged", "type": "unchanged", "penalty": 3,
         "says": "Everything else in the room is as it was."},
    ]})

    m = notes["move-table"]
    px, pz = m["pivot"]
    to = {"x": [3.4 - px, 3.4 - px], "y": [0, 0], "z": [-1.1 - pz, -1.1 - pz]}
    turn = {"turnY": [90, -90], "pivot": m["pivot"], "offset": to}
    write_checks("move-table", {"start": {"file": "start.omablend", "as": "living.omablend"}, "checks": [
        dict({"id": "table", "type": "moved", "subject": m["side_table"], "weight": 3, "onFloor": True, "clear": True,
              "says": "The small round table stands centred at x 3.4, z -1.1."}, offset=to),
        dict({"id": "tray", "type": "moved", "subject": m["on_side_table"][:2], "weight": 2,
              "says": "The tray and the teapot on it moved with the table and turned a quarter turn with it, "
                      "standing on it as they did."}, **turn),
        dict({"id": "cups", "type": "moved", "subject": m["on_side_table"][2:6], "weight": 2,
              "says": "The cups and their saucers moved and turned with the table, standing on the tray as they did."}, **turn),
        dict({"id": "vase", "type": "moved", "subject": m["on_side_table"][6:], "weight": 1,
              "says": "The little vase standing on the table beside the tray moved and turned with it."}, **turn),
        {"id": "unchanged", "type": "unchanged", "penalty": 3,
         "says": "Everything else in the room is as it was, the basket by the table and the magazine on it included."},
    ]})

    m = notes["chairs-taller"]
    write_checks("chairs-taller", {"start": {"file": "start.omablend", "as": "cafe.omablend"}, "checks": [
        {"id": "chair-%d" % (k + 1), "type": "moved", "subject": c, "weight": 2, "scaleY": 1.1,
         "says": "Chair %d of the five round the round table is 1.1 times as tall from the floor up, as wide and deep, "
                 "where it stood." % (k + 1)} for k, c in enumerate(m["chairs"]["round"])] + [
        {"id": "unchanged", "type": "unchanged", "penalty": 3,
         "says": "Every other chair, the tables and everything else are as they were."},
    ]})

    m = notes["cart-delay"]
    every = {"from": 1, "to": 120, "step": 3}
    write_checks("cart-delay", {"start": {"file": "start.omablend", "as": "yard.omablend"}, "checks": [
        {"id": "cart", "type": "shifted", "subject": m["cart"], "shift": 12, "frames": every, "weight": 3,
         "says": "The cart, its wheels and its pole are at every frame where they were 12 frames earlier."},
        {"id": "flag", "type": "shifted", "subject": m["flag"], "shift": 12, "frames": every, "weight": 2,
         "says": "The flag on the cart moves and waves 12 frames later too."},
        {"id": "crate", "type": "shifted", "subject": m["crate"], "shift": 12, "frames": every, "weight": 2,
         "says": "The crate riding on the cart moves 12 frames later with it."},
        {"id": "unchanged", "type": "unchanged", "penalty": 3, "frames": every,
         "says": "Everything else keeps its timing: at every frame it is where it was."},
    ]})

    hy = heights(0.12, 0.98, 8)
    write_checks("mug", {"checks": [
        {"id": "wall", "type": "inside", "expect": "solid", "weight": 2, "after": ["inside"],
         "samples": [ring([0.35, 0.37, 0.39], hy)],
         "says": "The wall is solid all round, from radius 0.34 to 0.4, up to the rim at 1.0."},
        {"id": "inside", "type": "inside", "expect": "empty", "weight": 4,
         "samples": [ring([0, 0.1, 0.2, 0.3, 0.33], hy, 24),
                     dict(ring([0.37], [0.5]), expect="solid")],
         "says": "The inside is empty, 0.68 across, from the bottom at 0.1 to the rim."},
        {"id": "bottom", "type": "inside", "expect": "solid", "weight": 3, "after": ["inside"],
         "samples": [ring([0, 0.1, 0.2, 0.3, 0.33, 0.37], [0.02, 0.05, 0.08], 24)],
         "says": "The bottom is solid, 0.1 thick, standing on the floor."},
        {"id": "open-top", "type": "inside", "expect": "empty", "weight": 1, "after": ["inside"],
         "samples": [ring([0, 0.15, 0.3, 0.39], [1.02, 1.1, 1.3], 24)],
         "says": "Nothing covers the top: the cup is open, its rim at 1.0."},
        {"id": "nothing-else", "type": "inside", "expect": "empty", "weight": 2, "after": ["wall"],
         "samples": [ring([0.42, 0.5, 0.6, 0.7, 0.8, 0.9], heights(0.02, 1.1, 10), 120,
                          exceptHandle={"halfWidth": 0.11, "reach": 0.82, "y": [0.08, 0.97]})],
         "says": "Outside the body there is nothing but the handle, which stays within 0.4 of the body's side, "
                 "0.2 across and between heights 0.1 and 0.95."},
        {"id": "handle", "type": "handle", "weight": 5, "center": [0, 0], "rBody": 0.4, "reach": 0.4,
         "y": [0.1, 0.95], "minHole": [0.12, 0.3],
         "says": "A handle makes a closed loop with the body round a hole at least 0.12 wide and 0.3 tall that a finger goes through."},
    ]})

    wall_z = [-0.17, 0, 0.17]
    write_checks("archway", {"checks": [
        {"id": "wall", "type": "inside", "expect": "solid", "weight": 2,
         "samples": [{"box": [[-1.95, 0.02, -0.17], [1.95, 2.95, 0.17]], "n": [40, 30, 3],
                      "except": [[[-0.66, -1, -1], [0.66, 2.26, 1]]]}],
         "says": "The wall is solid, 4 long, 3 tall and 0.4 thick, standing on the floor, but for the doorway."},
        {"id": "opening", "type": "inside", "expect": "empty", "weight": 1,
         "samples": [{"box": [[-0.3, 0.6, -0.5], [0.3, 1.8, 0.5]], "n": [4, 7, 6]},
                     {"points": [[-1.2, 1.0, 0], [1.2, 1.0, 0], [0, 2.6, 0]], "expect": "solid"}],
         "says": "There is an opening through the middle of the wall, with wall either side of it and above."},
        {"id": "doorway", "type": "inside", "expect": "empty", "weight": 3, "after": ["opening"],
         "samples": [{"box": [[-0.55, 0.02, -0.5], [0.55, 1.6, 0.5]], "n": [12, 17, 6]},
                     {"arc": [0, 1.6], "r": [0.1, 0.3, 0.45, 0.56], "angles": [0, 180, 19], "z": [-0.5, -0.17, 0, 0.17, 0.5]}],
         "says": "The doorway is open right through the wall from the floor, with no step, 1.2 wide and up into the arch."},
        {"id": "sides", "type": "inside", "expect": "solid", "weight": 2, "after": ["opening"],
         "samples": [{"box": [[0.64, 0.05, -0.17], [0.64, 1.55, 0.17]], "n": [1, 16, 3]},
                     {"box": [[-0.64, 0.05, -0.17], [-0.64, 1.55, 0.17]], "n": [1, 16, 3]},
                     {"box": [[0.56, 0.05, -0.17], [0.56, 1.55, 0.17]], "n": [1, 16, 3], "expect": "empty"},
                     {"box": [[-0.56, 0.05, -0.17], [-0.56, 1.55, 0.17]], "n": [1, 16, 3], "expect": "empty"}],
         "says": "The doorway's sides are straight and upright, at x = -0.6 and 0.6, up to 1.6."},
        {"id": "arch", "type": "inside", "expect": "solid", "weight": 5, "after": ["opening"],
         "samples": [{"arc": [0, 1.6], "r": [0.64, 0.72], "angles": [5, 175, 18], "z": wall_z},
                     {"arc": [0, 1.6], "r": [0.56], "angles": [5, 175, 18], "z": wall_z, "expect": "empty"}],
         "says": "Above the sides the doorway closes in a half circle of radius 0.6 about (0, 1.6), to within 0.04."},
        {"id": "nothing-else", "type": "inside", "expect": "empty", "weight": 2, "after": ["wall"],
         "samples": [{"box": [[2.04, 0.02, -0.3], [2.3, 3.3, 0.3]], "n": [3, 12, 4]},
                     {"box": [[-2.3, 0.02, -0.3], [-2.04, 3.3, 0.3]], "n": [3, 12, 4]},
                     {"box": [[-2, 3.04, -0.3], [2, 3.3, 0.3]], "n": [12, 3, 4]},
                     {"box": [[-2, 0.02, 0.24], [2, 3, 0.5]], "n": [12, 10, 2]},
                     {"box": [[-2, 0.02, -0.5], [2, 3, -0.24]], "n": [12, 10, 2]}],
         "says": "Nothing sticks out past the wall's block."},
    ]})

    gy = [0.03, 0.15, 0.27]
    write_checks("gear", {"checks": [
        {"id": "toothed", "type": "teeth", "center": [0, 0], "r": 0.85, "y": [0.05], "atLeast": 6, "weight": 2,
         "says": "Teeth stand out round its edge: just past the root, at radius 0.85, the solid comes and goes six times or more."},
        {"id": "teeth", "type": "teeth", "center": [0, 0], "r": 0.9, "y": gy, "count": 12, "weight": 3,
         "says": "There are 12 teeth, through the whole thickness."},
        {"id": "even", "type": "teeth", "center": [0, 0], "r": 0.9, "y": [0.15], "count": 12, "weight": 2,
         "spacingWithin": 3, "width": [10, 20],
         "says": "The teeth are evenly spaced, each about as wide as a gap (10 to 20 degrees of the circle at radius 0.9)."},
        {"id": "tips", "type": "teeth", "center": [0, 0], "r": 0.97, "y": [0.15], "count": 12, "weight": 1,
         "says": "The teeth reach out to radius 1.0."},
        {"id": "body", "type": "inside", "expect": "solid", "weight": 2, "after": ["toothed"],
         "samples": [ring([0.22, 0.25, 0.4, 0.55, 0.7, 0.77], [0.02, 0.15, 0.28], 72)],
         "says": "Between the hole and the root of the teeth, at 0.8, the gear is solid, 0.3 thick."},
        {"id": "hole", "type": "inside", "expect": "empty", "weight": 3, "after": ["toothed"],
         "samples": [ring([0, 0.1, 0.18], [0.02, 0.15, 0.28], 24)],
         "says": "A hole 0.4 across goes right through the middle."},
        {"id": "flat", "type": "inside", "expect": "empty", "weight": 1, "after": ["body"],
         "samples": [ring([0.3, 0.6, 0.9], [0.32, 0.4], 48)],
         "says": "Nothing is above its top at 0.3: it lies flat on the floor."},
        {"id": "nothing-else", "type": "inside", "expect": "empty", "weight": 2, "after": ["body"],
         "samples": [ring([1.03, 1.1, 1.3], [0.02, 0.15, 0.28], 120)],
         "says": "Nothing reaches past the teeth's tips at radius 1.0."},
    ]})


# --- Writing it all ----------------------------------------------------------

def main():
    hard = os.path.join(SCENES)
    os.makedirs(hard, exist_ok=True)
    notes = {}

    # room-repair
    start, m = room_with_mistakes()
    save(os.path.join(TASKS, "room-repair", "start.omablend"), start)
    fixed = room_repaired(start, m)
    save(os.path.join(TASKS, "room-repair", "reference.omablend"), fixed)
    alt = copy.deepcopy(start)                    # the other copy removed, stool moved along +Z, lamp aimed at the table
    o = alt["objects"]
    for i in m["chair"]:
        o[i]["position"][1] = round(o[i]["position"][1] - 0.12, 5)
    o[m["vase"][0]]["position"][1] = round(o[m["vase"][0]]["position"][1] + 0.08, 5)
    o[m["stool"][0]]["position"] = [3.3, 0.2, -1.95]
    o[m["lamp"]]["rotation"] = [-80, 10, 0]
    alt["objects"] = [x for i, x in enumerate(o) if i not in m["duplicate_of"]]
    alt["objects"].reverse()                      # and reordered, to show order doesn't matter
    names = {}
    for i, x in enumerate(alt["objects"]):
        x["name"] = "Thing %d" % i               # and renamed
        if "parent" in x:
            raise SystemExit("room objects have no parents")
    save(os.path.join(hard, "room-repair-another-way.omablend"), alt)
    save(os.path.join(hard, "room-repair-untouched.omablend"), start)
    part = copy.deepcopy(start)                   # three of five: the chair, the vase and the lamp
    o = part["objects"]
    for i in m["chair"]:
        o[i]["position"][1] = round(o[i]["position"][1] - 0.12, 5)
    o[m["vase"][0]]["position"][1] = round(o[m["vase"][0]]["position"][1] + 0.08, 5)
    o[m["lamp"]]["rotation"] = [-90, 0, 0]
    save(os.path.join(hard, "room-repair-three.omablend"), part)
    messy = copy.deepcopy(fixed)                  # all five fixed, but the sofa and two chairs pushed about too
    for x in messy["objects"]:
        if x["name"].startswith("Sofa") or x["name"] == "Cushion":
            x["position"][0] = round(x["position"][0] - 0.3, 5)
    save(os.path.join(hard, "room-repair-sofa-moved.omablend"), messy)
    gone = copy.deepcopy(start)                   # the floating chair deleted rather than put down, both plants gone
    gone["objects"] = [x for i, x in enumerate(gone["objects"]) if i not in m["chair"] + m["duplicate"] + m["duplicate_of"]]
    save(os.path.join(hard, "room-repair-deleted.omablend"), gone)
    save(os.path.join(hard, "room-repair-empty.omablend"), scene([]))
    notes["room-repair"] = m

    # move-table
    start, idx = room(7, side_table=True)
    # Named as a scene brought in from another tool often is, so what is what must be seen, not read.
    for i, x in enumerate(start["objects"]):
        x["name"] = "Object %d" % (i + 1)
    save(os.path.join(TASKS, "move-table", "start.omablend"), start)
    pivot = start["objects"][idx["side_table"][0]]["position"]
    target = [3.4, -1.1]

    def moved(s, which, turn=90):
        """These objects turned by turn degrees about the table's upright, then carried to the target."""
        s = copy.deepcopy(s)
        for i in which:
            o = s["objects"][i]
            x, z = rot_y(o["position"][0] - pivot[0], o["position"][2] - pivot[2], turn)
            o["position"] = r4([target[0] + x, o["position"][1], target[1] + z])
            o["rotation"][1] = round(o["rotation"][1] + turn, 5)
        return s
    group = idx["side_table"] + idx["on_side_table"]
    basket = len(start["objects"]) - 4
    save(os.path.join(TASKS, "move-table", "reference.omablend"), moved(start, group))
    save(os.path.join(hard, "move-table-other-way.omablend"), moved(start, group, -90))
    save(os.path.join(hard, "move-table-untouched.omablend"), start)
    save(os.path.join(hard, "move-table-only-table.omablend"), moved(start, idx["side_table"]))
    save(os.path.join(hard, "move-table-and-basket.omablend"), moved(start, group + [basket]))
    save(os.path.join(hard, "move-table-not-turned.omablend"), moved(start, group, 0))
    save(os.path.join(hard, "move-table-no-vase.omablend"), moved(start, group[:-1]))
    notes["move-table"] = dict(idx, pivot=[pivot[0], pivot[2]])

    # chairs-taller
    start, idx = cafe()
    save(os.path.join(TASKS, "chairs-taller", "start.omablend"), start)
    save(os.path.join(TASKS, "chairs-taller", "reference.omablend"), taller(start, idx["chairs"]["round"]))
    save(os.path.join(hard, "chairs-taller-untouched.omablend"), start)
    every = [c for group in idx["chairs"].values() for c in group]
    save(os.path.join(hard, "chairs-taller-every-chair.omablend"), taller(start, every))
    centred = copy.deepcopy(start)                # scaled about each object's own middle: chairs sink and float
    for c in idx["chairs"]["round"]:
        for i in c:
            centred["objects"][i]["scale"][1] = round(centred["objects"][i]["scale"][1] * 1.1, 6)
    save(os.path.join(hard, "chairs-taller-own-middle.omablend"), centred)
    uniform = copy.deepcopy(start)                # 10% bigger every way
    for c in idx["chairs"]["round"]:
        for i in c:
            o = uniform["objects"][i]
            o["position"][1] = round(o["position"][1] * 1.1, 6)
            o["scale"] = r4([v * 1.1 for v in o["scale"]])
    save(os.path.join(hard, "chairs-taller-every-way.omablend"), uniform)
    some = taller(start, idx["chairs"]["round"][:3])
    save(os.path.join(hard, "chairs-taller-three.omablend"), some)
    notes["chairs-taller"] = idx

    # cart-delay
    start, idx = yard()
    save(os.path.join(TASKS, "cart-delay", "start.omablend"), start)
    subjects = [idx["cart"][0]] + idx["flag"] + idx["crate"]
    save(os.path.join(TASKS, "cart-delay", "reference.omablend"), delayed(start, subjects))
    save(os.path.join(hard, "cart-delay-untouched.omablend"), start)
    save(os.path.join(hard, "cart-delay-no-crate.omablend"), delayed(start, [idx["cart"][0]] + idx["flag"]))
    save(os.path.join(hard, "cart-delay-no-flag.omablend"), delayed(start, [idx["cart"][0]] + idx["crate"]))
    animated = [i for i, x in enumerate(start["objects"]) if x.get("tracks")]
    save(os.path.join(hard, "cart-delay-everything.omablend"), delayed(start, animated))
    save(os.path.join(hard, "cart-delay-six.omablend"), delayed(start, subjects, 6))
    # The cart parented to nothing and its wheels keyed instead: the same motion, built another way.
    alt = delayed(start, subjects)
    for i in idx["cart"][1:]:
        w = alt["objects"][i]
        del w["parent"]
        body_keys = alt["objects"][idx["cart"][0]]["tracks"][0]["keys"]
        rest = alt["objects"][idx["cart"][0]]["position"]
        w["tracks"] = [{"channel": "position", "keys": [
            {"frame": k["frame"], "value": r4([w["position"][j] + k["value"][j] - rest[j] for j in range(3)]),
             "ease": k["ease"]} for k in body_keys]}]
    flag = alt["objects"][idx["flag"][0]]
    flag["parent"] = idx["cart"][0]
    save(os.path.join(hard, "cart-delay-another-way.omablend"), alt)
    notes["cart-delay"] = idx

    # mug
    save(os.path.join(TASKS, "mug", "reference.omablend"), mug_reference())
    save(os.path.join(hard, "mug-blocks.omablend"), mug_blocks())
    s = mug_reference()
    s["objects"][0]["mesh"] = turned(s["objects"][0]["mesh"], 0)
    s["objects"][1]["mesh"] = turned(s["objects"][1]["mesh"], 135)
    save(os.path.join(hard, "mug-handle-turned.omablend"), s)
    s = mug_reference()
    s["objects"][0]["mesh"] = lathe([(0, 0), (0.4, 0), (0.4, 1.0), (0, 1.0)], 48)
    save(os.path.join(hard, "mug-solid.omablend"), s)
    s = mug_reference()
    del s["objects"][1]
    save(os.path.join(hard, "mug-no-handle.omablend"), s)
    s = mug_reference()
    s["objects"][1] = block("Handle", [0.38, 0.2, -0.045], [0.68, 0.8, 0.045], "#d8d0c0")
    save(os.path.join(hard, "mug-handle-lump.omablend"), s)
    s = mug_reference()
    s["objects"][0]["mesh"] = lathe([(0.4, 0), (0.4, 1.0), (0.34, 1.0), (0.34, 0)], 48, close_axis=False)
    save(os.path.join(hard, "mug-no-bottom.omablend"), s)
    s = mug_reference()
    s["objects"][1] = thing("Handle", "torus", [0.4, 0.5, 0], [0.7, 0.7, 0.7], [90, 0, 0], "#d8d0c0")
    save(os.path.join(hard, "mug-ring-handle.omablend"), s)

    # archway
    save(os.path.join(TASKS, "archway", "reference.omablend"), archway_reference())
    save(os.path.join(hard, "archway-steps.omablend"), archway_steps())
    s = archway_reference()
    s["objects"][0]["mesh"] = extrude([(-2, 0), (-0.6, 0), (-0.6, 2.2), (0.6, 2.2), (0.6, 0), (2, 0), (2, 3), (-2, 3)], -0.2, 0.2)
    save(os.path.join(hard, "archway-square.omablend"), s)
    s = archway_reference()
    s["objects"][0] = block("Wall", [-2, 0, -0.2], [2, 3, 0.2], "#c8b8a0")
    save(os.path.join(hard, "archway-no-door.omablend"), s)
    s = archway_reference()
    s["objects"].insert(1, block("Step", [-0.6, 0, -0.2], [0.6, 0.25, 0.2], "#c8b8a0"))
    save(os.path.join(hard, "archway-step.omablend"), s)
    s = archway_reference()
    s["objects"][0]["mesh"] = extrude(arch_outline(), -0.05, 0.05)
    save(os.path.join(hard, "archway-thin.omablend"), s)
    s = archway_reference()
    s["objects"][0]["mesh"] = extrude(arch_outline(half=0.45, spring=1.75), -0.2, 0.2)
    save(os.path.join(hard, "archway-narrow.omablend"), s)

    # gear
    save(os.path.join(TASKS, "gear", "reference.omablend"), gear_reference())
    save(os.path.join(hard, "gear-blocks.omablend"), gear_blocks())
    s = gear_reference()
    s["objects"][0]["mesh"] = gear_mesh(teeth=10)
    save(os.path.join(hard, "gear-ten-teeth.omablend"), s)
    s = gear_reference()
    s["objects"][0]["mesh"] = gear_mesh(hole=0.0001)
    save(os.path.join(hard, "gear-no-hole.omablend"), s)
    s = gear_reference()
    s["objects"][0]["mesh"] = gear_mesh(teeth=0, root=1.0)
    save(os.path.join(hard, "gear-disc.omablend"), s)
    s = gear_reference()
    s["objects"][0]["mesh"] = gear_mesh(tip=0.9)
    save(os.path.join(hard, "gear-short-teeth.omablend"), s)
    s = gear_reference()
    s["objects"][0]["mesh"] = gear_mesh(thick=0.1)
    save(os.path.join(hard, "gear-thin.omablend"), s)

    all_checks(notes)
    with open(os.path.join(SCENES, "places.json"), "w") as f:
        json.dump(notes, f, indent=1, sort_keys=True)
        f.write("\n")


if __name__ == "__main__":
    main()
