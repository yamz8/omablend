"""Write the graded tasks' checks.json, start scenes and references, from fixed seeds: run after changing any.

    make_graded.py [task ...]                    writes bench/tasks/<id>/ (needs omablend, and Blender for start.blend)
    make_graded.py --variant <task>:<name> <out.omablend | out.blend>
                                                 writes one answer, the reference or a deliberately wrong one
    make_graded.py --list                        names every variant

Every answer is one tools/model.py scene, so it can be written for either arm and should score the same.
The crank and the bracket also have answers written by hand for each program in its own way, in tests/native/.
"""

import json
import math
import os
import random
import subprocess
import sys

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [BENCH, os.path.join(BENCH, "tools")]
import neutral  # noqa: E402
import carving  # noqa: E402
import photo  # noqa: E402
from carving import carved_bird  # noqa: E402
from climber import step_climber  # noqa: E402
from photo import from_a_photo  # noqa: E402
from model import Model, box, cylinder, lathe, sphere, upright, prism, from_omablend  # noqa: E402

WEIGHTS = {
    "spiral-stair": [
        ("treads", 4, "Sixteen treads of the right size, each at its height and angle."),
        ("balusters", 3, "A baluster on every tread, on its centre line, ending at the rail's centre."),
        ("rail", 4, "The handrail is a tube 0.06 across along the helix above the balusters, all the way."),
        ("ends", 1, "The handrail begins above the first baluster and ends above the last."),
        ("landing", 2, "The landing lies where a 17th tread would come, one rise up."),
        ("column", 1, "The column."), ("tidy", 1, "Nothing else is there.")],
    "bracket": [
        ("one_solid", 2, "One single closed solid."), ("plate", 2, "The plate's size and place."),
        ("boss", 2, "The boss's width and height."), ("bore", 2, "The bore goes right through at its width."),
        ("holes", 3, "Six bolt holes on their circle, each with its counterbore."), ("ribs", 2, "Two sloping ribs."),
        ("slots", 2, "Two rows of four slots."), ("groove", 2, "The groove under the plate."),
        ("volume", 2, "The solid's volume.")],
    "mantel-clock": [
        ("case", 2, "The case on its four balls."), ("face", 2, "The dial, the bezel and the glass."),
        ("marks", 2, "Twelve hour marks, four of them wider."), ("hand_shapes", 2, "The hands' measures, each from the axis outwards."),
        ("time_shown", 4, "Each hand's angle at 10:08:37."), ("layers", 2, "Marks, hands and glass in order, not touching."),
        ("looks_metal", 2, "Brass balls and bezel."), ("looks_glass", 2, "Clear glass."),
        ("looks_rest", 2, "The other parts' colours."), ("tidy", 1, "Nothing else is there.")],
    "crank": [
        ("pin", 3, "The pin goes round evenly, right at every frame."), ("connecting_rod", 4, "The rod joins pin and piston at every frame."),
        ("piston", 4, "The piston is where the rod puts it at every frame."), ("pushed", 4, "The block waits, is pushed, and stays."),
        ("contact", 2, "Piston and block touch while pushing and never go into each other."),
        ("timing", 1, "Frames 1 to 97 at 24."), ("tidy", 1, "Nothing else is there.")],
    "stacker": [
        ("beginning", 1, "The cubes and jaws begin where the brief has them."), ("pile", 4, "The cubes end in one pile."),
        ("ending", 1, "The jaws end open at their height, in time."), ("carried", 4, "Cubes move only in the jaws."),
        ("supported", 2, "No cube hangs in the air."), ("clear", 3, "Nothing goes into anything, at any frame."),
        ("gentle", 1, "No sudden moves."), ("tidy", 1, "Nothing else is there.")],
    "library": [
        ("recoloured", 3, "The red books in the cases are blue."), ("shelf", 4, "The shelf's books stand by height, side by side."),
        ("lowered", 3, "The shelf and its books are 0.05 lower."), ("lamp", 3, "The lamp stands on the middle of the right table."),
        ("lamp_whole", 1, "The lamp moved as one."), ("kept_look", 2, "What was moved kept its look."),
        ("rest", 0, "Everything else is as it was.")],
    "theatre": [
        ("seats", 5, "Every seat in its place, facing the stage."), ("backs", 4, "Every back at the rear of its seat."),
        ("count", 2, "The right number of seats and backs."), ("aisle", 1, "The aisle is free."),
        ("tiers", 3, "Thirteen tiers."), ("stage", 1, "The stage."), ("colours", 2, "Rows red and blue in turn."),
        ("view", 2, "The camera in the aisle at row 14."), ("tidy", 1, "Nothing else is there.")],
    "alcove": [
        ("fits", 3, "The bookcase fills the real alcove from wall to wall."), ("sides", 2, "The two sides."),
        ("boards", 4, "Six boards evenly spaced up to 2.4."), ("paint", 1, "Its colour."),
        ("radiator", 2, "The radiator is gone."), ("vase", 3, "The vase that stood on it is still there and stands on something."),
        ("notes", 3, "The client is told what was wrong in the note."), ("rest", 0, "Everything else is as it was.")],
    "step-climber": [
        ("beginning", 1, "It stands at the start with its legs, feet, trunk and head where the brief has them."),
        ("steps", 1, "The three steps."), ("one_skin", 5, "One closed skin that only bends, and nothing else."),
        ("arrives", 3, "All four feet stand on the third step at the end."),
        ("planted", 5, "A foot that stands is flat and stays where it is."), ("support", 2, "At least two feet stand at every frame."),
        ("clear", 4, "Nothing of it goes into the floor or a step."), ("lengths", 4, "Shins and thighs keep their length."),
        ("joints", 4, "No leg is pinched where it bends."), ("knees", 2, "Every knee bends."),
        ("apart", 1, "No leg goes into another."), ("smooth", 4, "Nothing jumps."),
        ("together", 8, "All of that at once: the frames at which no rule is broken.")],
    "carved-bird": [
        ("whole", 5, "The space it fills is the bird's."), ("head", 2, "The head, with its crest and beak, on its own."),
        ("tail", 1, "The tail on its own."), ("wing", 3, "The open wing on its own."), ("leg", 1, "The leg and the foot on their own."),
        ("pictured", 2, "Its outline from the side, head-on and from above."), ("others", 3, "Its outline from three sides not pictured."),
        ("close", 2, "Its surface lies where the bird's does."), ("facing", 2, "Its surface faces as the bird's does."),
        ("tidy", 1, "Nothing else is there.")],
    "from-a-photo": [
        ("camera", 4, "The camera is where the photograph was taken from, with its field of view."),
        ("sun", 2, "The sun comes from where it did."),
        ("bounds", 6, "Each thing is where the photograph has it, and as large."),
        ("space", 7, "Each fills the space it did: its form and the way it is turned."),
        ("likeness", 3, "The two pictures show the things with the same outlines."),
        ("rest", 0, "The room is as it was, and nothing else was added.")],
}
START = {"library": "library.omablend", "alcove": "room.omablend", "from-a-photo": "room.omablend"}
# The pictures an agent finds in its folder.
PICTURES = {"carved-bird": [n + ".png" for n in carving.VIEWS], "from-a-photo": ["photo.png"]}
FRAMES = {"crank": {"from": 1, "to": 97}, "stacker": {"from": 1, "to": 240}, "step-climber": {"from": 1, "to": 192}}


def checks(task, subjects=None):
    out = {"task": task, "tier": "graded"}
    if task in START:
        out["start"] = {"file": "start.omablend", "as": START[task]}
    if task in PICTURES:
        out["pictures"] = PICTURES[task]
    if task in FRAMES:
        out["frames"] = FRAMES[task]
    if subjects:
        out["subjects"] = subjects
    out["checks"] = []
    for fn, weight, says in WEIGHTS[task]:
        c = {"id": fn.replace("_", "-"), "type": "measure", "fn": fn, "weight": weight, "says": says}
        if not weight:
            c["multiplies"] = True
        out["checks"].append(c)
    return out


def out(a):
    a = math.radians(a)
    return math.cos(a), -math.sin(a)


# --- Answers -----------------------------------------------------------------

def spiral_stair(step=22.5, rail_steps=8, foot=0.0, landing=0.0, treads=16):
    m = Model()
    m.add("Column", cylinder(0.15, 3.4), (0, 1.7, 0))
    for k in range(treads):
        c, s = out(k * step)
        m.add("Tread", box(1, 0.05, 0.28), (0.65 * c, 0.2 * (k + 1) - 0.025, 0.65 * s), (0, k * step, 0), "#a07850")
        m.add("Baluster", cylinder(0.02, 0.95, 16), (1.09 * c, 0.2 * (k + 1) + 0.475 + foot, 1.09 * s))
    v, f, n, side = [], [], (treads - 1) * rail_steps, 16
    for i in range(n + 1):
        a = i / rail_steps * step
        c, s = out(a)
        # The ring square to the rail's own direction, so that the tube keeps its thickness on the slope.
        run, climb = 1.09 * math.radians(step), 0.2
        length = math.hypot(run, climb)
        up = [-climb / length * -math.sin(math.radians(a)), run / length, -climb / length * -math.cos(math.radians(a))]
        for j in range(side):
            t = 2 * math.pi * j / side
            v.append([1.09 * c + 0.03 * (math.cos(t) * c + math.sin(t) * up[0]), 1.15 + 0.2 * i / rail_steps + 0.03 * math.sin(t) * up[1],
                      1.09 * s + 0.03 * (math.cos(t) * s + math.sin(t) * up[2])])
    for i in range(n):
        f += [[i * side + j, i * side + (j + 1) % side, (i + 1) * side + (j + 1) % side, (i + 1) * side + j] for j in range(side)]
    f += [list(reversed(range(side))), [n * side + j for j in range(side)]]
    m.add("Rail", (v, f), color="#303030")
    c, s = out(landing)
    m.add("Landing", box(1.2, 0.1, 1.2), (0.75 * c, 3.35, 0.75 * s), (0, landing, 0))
    return m


def ring(z, height, inner, outer, n=96):
    """A flat ring round the Z axis."""
    v, f = lathe([(inner, -height / 2), (outer, -height / 2), (outer, height / 2), (inner, height / 2)], n)
    return [[x, -zz, y] for x, y, zz in v], f


def mantel_clock(hour=30 * (10 + (8 + 37 / 60) / 60), minute=6 * (8 + 37 / 60), brass=1, glass=1, layers=(0.034, 0.046, 0.058)):
    m = Model()
    gold = dict(color="#b08d57", metallic=brass, roughness=0.25)
    m.add("Case", box(1.2, 1.4, 0.5), (0, 0.82, 0), color="#6b4226", roughness=0.5)
    for x in (-0.5, 0.5):
        for z in (-0.15, 0.15):
            m.add("Ball", sphere(0.06, 16, 32), (x, 0.06, z), **gold)
    m.add("Dial", cylinder(0.45, 0.02, 96), (0, 0.9, 0.26), (90, 0, 0), color="#f2efe6")
    m.add("Bezel", ring(0, 0.08, 0.45, 0.5), (0, 0.9, 0.29), **gold)
    m.add("Glass", cylinder(0.45, 0.01, 96), (0, 0.9, 0.325), (90, 0, 0), color="#ffffff", transmission=glass, roughness=0.02)

    def bar(name, angle, inner, outer, width, z, color):
        r, a = (inner + outer) / 2, math.radians(angle)
        m.add(name, box(width, outer - inner, 0.01 if name == "Mark" else 0.008), (r * math.sin(a), 0.9 + r * math.cos(a), 0.25 + z),
              (0, 0, -angle), color=color)
    for h in range(12):
        bar("Mark", 30 * h, 0.34, 0.42, 0.02 if h % 3 else 0.04, 0.025, "#141414")
    bar("Hour", hour, 0, 0.26, 0.04, layers[0], "#141414")
    bar("Minute", minute, 0, 0.38, 0.025, layers[1], "#141414")
    bar("Second", 222, 0, 0.4, 0.01, layers[2], "#c0201c")
    return m


def crank(every=1, block_late=0, sag=False):
    m = Model(1, 97)
    pin, rod, piston, block = {"position": []}, {"position": [], "rotation": []}, {"position": []}, {"position": []}
    for f in sorted(set(range(1, 98, every)) | {97}):
        a = math.pi - 2 * math.pi * (f - 1) / 48
        px, py = 0.4 * math.cos(a), 1 + 0.4 * math.sin(a)
        x = px + math.sqrt(2.25 - (py - 1) ** 2)
        if sag:
            x = 1.5 + 0.4 * math.cos(a)
        pin["position"].append((f, [px, py, 0], "linear"))
        rod["position"].append((f, [(px + x) / 2, (py + 1) / 2, 0], "linear"))
        rod["rotation"].append((f, [0, 0, math.degrees(math.asin((1 - py) / 1.5))], "linear"))
        piston["position"].append((f, [x, 1, 0], "linear"))
        late = f - block_late
        b = math.pi - 2 * math.pi * (late - 1) / 48
        reach = 1.9 if late >= 25 else 0.4 * math.cos(b) + math.sqrt(2.25 - (0.4 * math.sin(b)) ** 2)
        block["position"].append((f, [max(1.7, reach + 0.25) + 0.2, 1, 0], "linear"))
    for name, shape, keys in (("Pin", cylinder(0.06, 0.3), pin), ("Rod", box(1.5, 0.1, 0.06), rod),
                              ("Piston", box(0.5, 0.4, 0.4), piston), ("Block", box(0.4, 0.4, 0.4), block)):
        turned = (90, 0, 0) if name == "Pin" else keys.get("rotation", [(1, (0, 0, 0))])[0][1]
        m.add(name, shape, keys["position"][0][1], turned, keys=keys)
    return m


def stacker(grip=0.0, late=0, boxes=3):
    """Down, close, up, across, down, open, up: every leg straight and keyed at its ends."""
    m = Model(1, 240)
    sides, starts, tops = [0.6, 0.45, 0.3], [-2.4, -1.4, -0.6], [0.0, 0.6, 1.05]
    f, x, cubes = 1, -2.4, [[] for _ in sides]
    jaws = [[(1, x, 2.5, 0.45)]]
    path = jaws[0]
    for i in range(boxes):
        s, x0 = sides[i], starts[i]
        shut, wide = s / 2 + 0.03 + grip, 0.45
        low = max(s / 2, 0.25) if i else 0.3
        hold = low - s / 2  # how far the jaws' middle is above the cube's
        steps = [(x0, 2.5, wide, 12), (x0, low, wide, 10), (x0, low, shut, 4), (x0, low + 2.0, shut, 9), (1.5, low + 2.0, shut, 16),
                 (1.5, tops[i] + s / 2 + hold, shut, 9), (1.5, tops[i] + s / 2 + hold, wide, 4), (1.5, 2.5, wide, 10)]
        if i == 0:
            steps[0] = (x0, 2.5, wide, 1)
        for n, (px, py, half, takes) in enumerate(steps):
            f += takes
            path.append((f, px, py, half))
            if 2 <= n <= 5:
                cubes[i].append((f + (late if n > 2 else 0), [px, py - hold, 0], "linear"))
    for i, s in enumerate(sides):
        at = [starts[i], s / 2, 0]
        m.add("Cube", box(s, s, s), at, keys={"position": [(1, at, "linear")] + cubes[i]})
    for sign in (-1, 1):
        keys = [(fr, [px + sign * half, py, 0], "linear") for fr, px, py, half in path]
        m.add("Jaw", box(0.06, 0.5, 0.3), keys[0][1], keys={"position": keys})
    m.last = f
    return m


def segment(a, b, half, height, step=2.5):
    n = int(round(2 * half / step))
    angles = [math.radians(-half + 2 * half * i / n) for i in range(n + 1)]
    v, f = [], []
    for t in angles:
        for r in (a, b):
            for y in (-height / 2, height / 2):
                v.append([r * math.sin(t), y, r * math.cos(t)])
    for i in range(n):
        p, q = 4 * i, 4 * i + 4
        f += [[p + 1, p + 3, q + 3, q + 1], [p, q, q + 2, p + 2], [p + 2, q + 2, q + 3, p + 3], [p, p + 1, q + 1, q]]
    e = 4 * n
    return v, f + [[0, 2, 3, 1], [e, e + 1, e + 3, e + 2]]


def theatre(aisle=True, face=True, respace=False, rows=14):
    m = Model()
    m.add("Stage", cylinder(3, 0.4, 144), (0, 0.2, 0))
    for r in range(1, rows + 1):
        y, d, n = 0.3 * (r - 1), 4 + 0.9 * (r - 1), 12 + 2 * (r - 1)
        if r > 1:
            m.add("Tier", segment(d - 0.45, d + 0.45, 75, y), (0, y / 2, 0))
        color = "#8c1c1c" if r % 2 else "#1c2f5c"
        for i in range(n):
            a = -70 + 140 * i / (n - 1)
            if aisle and abs(a) < 5:
                continue
            t = math.radians(a)
            m.add("Seat", box(0.5, 0.45, 0.5), (d * math.sin(t), y + 0.225, d * math.cos(t)), (0, a if face else 0, 0), color)
            m.add("Back", box(0.5, 0.5, 0.08), ((d + 0.21) * math.sin(t), y + 0.7, (d + 0.21) * math.cos(t)), (0, a if face else 0, 0), color)
    m.camera((0, 3.9 + 1.6, 15.7), (math.degrees(math.atan2(0.4 - 5.5, 15.7)), 0, 0))
    return m


# --- The library ---------------------------------------------------------------

def library_start():
    """The room, and which objects each change is about, by their place in it."""
    rng, m, about = random.Random(41), Model(width=1280, height=720), {"red": [], "shelf": [], "lowered": [], "lamp": [], "right top": []}
    things = []

    def put(shape, at, turn=(0, 0, 0), color="#b8bcc4", tags=(), **look):
        things.append((shape, at, turn, color, tags, look))
    put(box(22, 0.1, 12), (0, -0.05, 0), color="#7d6a55")
    put(box(22, 4, 0.2), (0, 2, -4.4), color="#d9d4c8")
    colours = ["#a02020", "#7a3b1e", "#2f5d3a", "#c9a227", "#5b3a6e", "#b5502a", "#1f1f24", "#d8d2c0", "#802040"]
    for case in range(6):
        x = -7.5 + 3 * case
        for side in (-1, 1):
            put(box(0.06, 2.6, 0.4), (x + side * 1.23, 1.3, -4.05), color="#5a4230")
        for board in range(6):
            tags = ["lowered"] if (case, board) == (5, 3) else []
            put(box(2.4, 0.05, 0.4), (x, 0.125 + 0.49 * board, -4.05), color="#5a4230", tags=tags)
        for shelf in range(5):
            left, count = x - 1.15, rng.randint(11, 14)
            heights = rng.sample(range(26, 41), count)
            for b in range(count):
                w, h, color = rng.choice([0.07, 0.09, 0.11, 0.13]), heights[b] / 100, rng.choice(colours)
                tags = ["red"] * (color == "#a02020") + ["shelf"] * ((case, shelf) == (3, 1)) + ["lowered"] * ((case, shelf) == (5, 3))
                gap = rng.choice([0, 0, 0.01, 0.04])
                if (case, shelf) == (5, 2):
                    h -= 0.04  # The board above comes down by 0.05, and must have the room.
                    assert h + 0.05 < 0.44
                put(box(w, h, 0.26), (left + gap + w / 2, 0.15 + 0.49 * shelf + h / 2, -4.0), color=color, tags=tags, roughness=0.8)
                left += gap + w
    for x, turn, (w, d), h in ((-3.6, 0, (2.4, 1.1), 0.76), (3.9, 90, (2.0, 1.2), 0.82)):
        if turn:
            w, d = d, w
        put(box(w, 0.06, d), (x, h - 0.03, 0.4), color="#8b5a2b", tags=["right top"] if turn else [])
        for sx in (-1, 1):
            for sz in (-1, 1):
                put(box(0.08, h - 0.06, 0.08), (x + sx * (w / 2 - 0.08), (h - 0.06) / 2, 0.4 + sz * (d / 2 - 0.08)), color="#8b5a2b")
        for i, color in enumerate(("#a02020", "#2f5d3a", "#a02020")):
            put(box(0.24, 0.07, 0.3), (x - 0.3 if not turn else x + 0.35, h + 0.035 + 0.07 * i, 0.4 + (0 if not turn else 0.75)), color=color)
        for sx in (-1, 1):
            put(cylinder(0.2, 0.46, 24), (x + sx * 0.5, 0.23, 1.6), color="#444c5c")
    lamp = (-2.9, 0.76, 0.2)
    put(cylinder(0.12, 0.03, 32), (lamp[0], lamp[1] + 0.015, lamp[2]), color="#c8a24a", tags=["lamp"], metallic=0.9, roughness=0.3)
    put(cylinder(0.015, 0.4, 16), (lamp[0], lamp[1] + 0.23, lamp[2]), color="#c8a24a", tags=["lamp"], metallic=0.9, roughness=0.3)
    put(lathe([(0.0901, 0.1), (0.15, -0.1), (0.14, -0.1), (0.08, 0.1)], 32), (lamp[0], lamp[1] + 0.48, lamp[2]), color="#e8dcb8", tags=["lamp"])
    rng.shuffle(things)
    for i, (shape, at, turn, color, tags, look) in enumerate(things):
        m.add("Object %d" % (i + 1), shape, [round(c, 5) for c in at], turn, color, **look)
        for t in tags:
            about[t].append(i)
    m.light("Sun", "sun", (4, 8, 6), (-50, 30, 0), 1.0)
    m.camera((0, 2.2, 9), (-8, 0, 0))
    return m, about


def library(colour=True, tables_too=False, order=True, gaps=False, lower=True, lamp=True, nudge=0):
    m, about = library_start()
    o = m.objects
    wide = lambda i: max(v[0] for v in o[i]["vertices"]) - min(v[0] for v in o[i]["vertices"])
    tall = lambda i: max(v[1] for v in o[i]["vertices"]) - min(v[1] for v in o[i]["vertices"])
    if colour:
        for i in (range(len(o)) if tables_too else about["red"]):
            if o[i].get("material", {}).get("color") == "#a02020":
                o[i]["material"]["color"] = "#204080"
    if order:
        x = min(o[i]["position"][0] - wide(i) / 2 for i in about["shelf"])
        for i in sorted(about["shelf"], key=lambda i: -tall(i)):
            o[i]["position"][0] = x + wide(i) / 2
            x += wide(i) + (0.01 if gaps else 0)
    if lower:
        for i in about["lowered"]:
            o[i]["position"][1] -= 0.05
    if lamp:
        top = o[about["right top"][0]]["position"]
        for i in about["lamp"]:
            p = o[i]["position"]
            o[i]["position"] = [top[0], p[1] - 0.76 + 0.82, top[2]]
    for i in range(nudge):
        k = next(j for j in range(20 * i, len(o)) if not any(j in v for v in about.values()) and "vertices" in o[j])
        o[k]["position"][0] += 0.05
    return m


# --- The alcove ------------------------------------------------------------------

def alcove_start():
    m, about = Model(width=1280, height=720), {"radiator": [], "vase": []}
    wall = "#e6e1d6"
    m.add("Floor", box(8, 0.1, 6), (0, -0.05, 0.5), color="#9a7b5a")
    m.add("Back wall", box(8, 2.8, 0.1), (0, 1.4, -2.45), color=wall)
    m.add("Wall left of the alcove", box(3.6, 2.8, 0.4), (-2.2, 1.4, -2.2), color=wall)
    m.add("Wall right of the alcove", box(2.2, 2.8, 0.4), (2.9, 1.4, -2.2), color=wall)
    m.add("Left wall", box(0.1, 2.8, 6), (-4.05, 1.4, 0.5), color=wall)
    m.add("Door", box(0.06, 2.4, 0.9), (-3.96, 1.2, 1.2), color="#6d7f73")
    m.add("Door handle", sphere(0.04, 8, 16), (-3.89, 1.05, 1.5), color="#c8a24a", metallic=1, roughness=0.3)
    m.add("Wall under the window", box(0.1, 1.0, 6), (4.05, 0.5, 0.5), color=wall)
    m.add("Wall over the window", box(0.1, 0.5, 6), (4.05, 2.55, 0.5), color=wall)
    m.add("Window sill", box(0.12, 0.04, 1.8), (3.94, 1.02, 0.5), color="#ffffff")
    m.add("Window glass", box(0.02, 1.26, 1.7), (4.05, 1.67, 0.5), color="#ffffff", transmission=1, roughness=0.02)
    for i in range(9):
        about["radiator"].append(m.add("Radiator fin", box(0.12, 0.6, 0.1), (3.9, 0.45, -0.1 + 0.15 * i), color="#f4f4f0"))
    about["radiator"].append(m.add("Radiator pipe", cylinder(0.02, 1.4, 16), (3.9, 0.3, 0.5), (90, 0, 0), color="#f4f4f0"))
    about["radiator"].append(m.add("Radiator top", box(0.16, 0.02, 1.4), (3.9, 0.76, 0.5), color="#f4f4f0"))
    about["vase"].append(m.add("Vase", lathe([(0.0001, 0), (0.05, 0), (0.07, 0.1), (0.03, 0.2), (0.0001, 0.2)], 24), (3.9, 0.77, 0.9), color="#3a6ea5"))
    about["vase"].append(m.add("Flower stem", cylinder(0.006, 0.2, 8), (3.9, 1.06, 0.9), color="#3f7d3a"))
    about["vase"].append(m.add("Flower", sphere(0.04, 8, 16), (3.9, 1.18, 0.9), color="#d9485f"))
    m.add("Rug", box(2.6, 0.02, 1.8), (0.2, 0.01, 0.8), color="#a8483c")
    m.add("Sofa seat", box(2.0, 0.4, 0.8), (0.2, 0.22, 2.4), color="#3d5a80")
    m.add("Sofa back", box(2.0, 0.5, 0.2), (0.2, 0.67, 2.7), color="#3d5a80")
    m.add("Low table", cylinder(0.45, 0.04, 48), (0.2, 0.42, 0.8), color="#7a5230")
    m.add("Table leg", cylinder(0.05, 0.38, 24), (0.2, 0.21, 0.8), color="#7a5230")
    m.add("Bowl", lathe([(0.0001, 0), (0.08, 0), (0.16, 0.08), (0.15, 0.08), (0.075, 0.012), (0.0001, 0.012)], 32), (0.3, 0.44, 0.75), color="#e0c060")
    m.add("Floor lamp foot", cylinder(0.15, 0.03, 32), (-2.8, 0.015, -1.4), color="#222222")
    m.add("Floor lamp pole", cylinder(0.015, 1.5, 12), (-2.8, 0.78, -1.4), color="#222222")
    m.add("Floor lamp shade", lathe([(0.121, 0.12), (0.2, -0.12), (0.19, -0.12), (0.11, 0.12)], 32), (-2.8, 1.6, -1.4), color="#efe3c2")
    m.add("Picture", box(0.8, 0.6, 0.03), (-1.8, 1.6, -1.985), color="#446655")
    m.light("Daylight", "sun", (6, 5, 2), (-40, 60, 0), 1.0)
    m.light("Lamp", "point", (-2.8, 1.6, -1.4), strength=2.0, color="#ffdcae")
    m.camera((0.2, 1.7, 6.2), (-6, 0, 0))
    return m, about


def alcove(width=2.2, clear=None, vase="floor", remove=True, painted=True, nudge=False):
    m, about = alcove_start()
    color = "#d8cfc0" if painted else "#b8bcc4"
    for s in (-1, 1):
        m.add("Side", box(0.04, 2.4, 0.3), (0.7 + s * (width / 2 - 0.02), 1.2, -2.25), color=color)
    for i in range(6):
        pitch = (2.36 / 5) if clear is None else clear + 0.04
        m.add("Board", box(width - 0.08, 0.04, 0.3), (0.7, 0.02 + pitch * i, -2.25), color=color)
    gone = set(about["radiator"]) if remove else set()
    if vase == "floor":
        for i in about["vase"]:
            m.objects[i]["position"][1] -= 0.77
    elif vase == "gone":
        gone |= set(about["vase"])
    if nudge:
        m.named("Bowl")[0]["position"][0] += 0.05
    m.objects = [o for i, o in enumerate(m.objects) if i not in gone]
    return m


NOTES = "The alcove is 2.2 wide, not 2.4. Six boards up to 2.4 leave 0.432 clear, not 0.3. A vase stood on the radiator; it is on the floor.\n"

BIRD = ["whole", "head", "tail", "wing", "leg", "pictured", "others", "close", "facing", "tidy"]
WALK = ["one-skin", "planted", "clear", "lengths", "joints", "knees", "smooth", "together"]

# Each wrong answer with the checks that should lose by it, and no others.
VARIANTS = {
    "spiral-stair": (spiral_stair, {
        "clockwise": (dict(step=-22.5), ["treads", "balusters", "rail", "ends"]),
        "coarse-rail": (dict(rail_steps=1), ["rail"]),
        "balusters-high": (dict(foot=0.05), ["balusters"]),
        "landing-a-step-on": (dict(landing=22.5), ["landing"])}),
    "mantel-clock": (mantel_clock, {
        "hour-on-ten": (dict(hour=300), ["time-shown"]), "minute-on-eight": (dict(minute=48), ["time-shown"]),
        "plastic-brass": (dict(brass=0), ["looks-metal"]), "frosted": (dict(glass=0), ["looks-glass"]),
        "hands-swapped": (dict(layers=(0.046, 0.034, 0.058)), ["layers"])}),
    "crank": (crank, {
        "few-keys": (dict(every=12), ["pin", "connecting-rod", "piston", "pushed", "contact"]),
        "block-late": (dict(block_late=4), ["pushed", "contact"]),
        "rod-stretches": (dict(sag=True), ["connecting-rod", "piston", "contact"])}),
    "stacker": (stacker, {
        "loose-grip": (dict(grip=0.02), ["carried", "supported"]), "cube-late": (dict(late=3), ["carried", "supported", "clear"]),
        "two-of-three": (dict(boxes=2), ["pile", "ending", "carried", "supported", "clear", "gentle", "tidy"])}),
    "theatre": (theatre, {
        "no-aisle": (dict(aisle=False), ["count", "aisle", "tidy"]),
        "all-face-front": (dict(face=False), ["seats", "backs"]),
        "ten-rows": (dict(rows=10), ["seats", "backs", "count", "aisle", "tiers", "colours", "tidy"])}),
    "carved-bird": (carved_bird, {
        "blocks": (dict(kind="blocks"), BIRD), "silhouettes": (dict(kind="silhouettes"), [c for c in BIRD if c != "pictured"]),
        "no-wing": (dict(kind="no-wing"), ["whole", "wing", "pictured", "others", "tidy"]),
        "mirrored": (dict(kind="mirrored"), BIRD), "small": (dict(kind="small"), BIRD),
        "turned": (dict(kind="turned"), BIRD), "flat": (dict(kind="flat"), BIRD)}),
    "step-climber": (step_climber, {
        "stands-there": (dict(still=True), WALK + ["arrives", "support", "apart"]),
        "glides": (dict(glide=True), WALK + ["arrives", "support", "apart"]),
        "gives-up": (dict(moves=3), WALK + ["arrives", "support", "apart"]),
        "feet-drift": (dict(slip=0.02), WALK + ["arrives", "support", "apart"]),
        "legs-stretch": (dict(telescopic=True), ["lengths", "knees", "together"]),
        "wrung-knees": (dict(twist=150), ["clear", "lengths", "joints", "smooth", "together"]),
        "stutters": (dict(every=4), ["smooth", "together"]),
        "lifts-late": (dict(late=0.3), ["planted", "clear", "smooth", "together"]),
        "in-pieces": (dict(whole=False), ["one-skin", "joints", "together"])}),
    "from-a-photo": (from_a_photo, {
        "empty-table": (dict(count=0), ["bounds", "space", "likeness"]),
        "blocks": (dict(blocks=True), ["bounds", "space", "likeness"]),
        "by-eye": (dict(shift=0.03), ["bounds", "space", "likeness"]),
        "too-large": (dict(size=1.15), ["bounds", "space", "likeness"]),
        "not-turned": (dict(turn=False), ["bounds", "space", "likeness"]),
        "not-stacked": (dict(stacked=False), ["bounds", "space"]),
        "camera-beside": (dict(seen_from=(1.0, 1.55, 1.75)), ["camera", "likeness"]),
        "sun-left": (dict(sun=False), ["sun"]),
        "half-done": (dict(count=5), ["bounds", "space", "likeness"]),
        "room-moved": (dict(nudged=True), ["rest"])}),
    "library": (library, {
        "tables-too": (dict(tables_too=True), ["rest"]), "not-sorted": (dict(order=False), ["shelf"]),
        "gaps": (dict(gaps=True), ["shelf"]), "lamp-left": (dict(lamp=False), ["lamp", "lamp-whole", "kept-look"]),
        "nudged": (dict(nudge=8), ["rest"])}),
    "alcove": (alcove, {
        "as-told-wide": (dict(width=2.4), ["fits", "sides", "boards"]), "as-told-spaced": (dict(clear=0.3), ["boards"]),
        "vase-hanging": (dict(vase="air"), ["vase"]), "vase-gone": (dict(vase="gone"), ["vase"]),
        "bowl-nudged": (dict(nudge=True), ["rest"])}),
}


def variant(task, name="reference"):
    make, wrong = VARIANTS[task]
    return make(**({} if name == "reference" else wrong[name][0]))


def main():
    args = sys.argv[1:]
    if args[:1] == ["--list"]:
        for t, (_, wrong) in VARIANTS.items():
            print(t + ": " + ", ".join(["reference"] + list(wrong)))
        return
    if args[:1] == ["--variant"]:
        variant(*args[1].split(":")).write(args[2])
        return
    for task in args or WEIGHTS:
        folder, subjects = os.path.join(BENCH, "tasks", task), None
        if task in START:
            start, subjects = {"library": library_start, "alcove": alcove_start, "from-a-photo": photo.start}[task]()
            start.write(os.path.join(folder, "start.omablend"))
            start.write(os.path.join(folder, "start.blend"))
        if task == "carved-bird":
            carving.pictures(folder)
            carving.write_mesh(folder)
        if task == "from-a-photo":
            photo.picture(os.path.join(folder, "photo.png"))
            photo.write_truth(folder)
        with open(os.path.join(folder, "checks.json"), "w") as f:
            json.dump(checks(task, subjects), f, indent=1)
            f.write("\n")
        if task in VARIANTS:
            variant(task).write(os.path.join(folder, "reference.omablend"))
        else:
            # The bracket is cut by Omablend's own Booleans.
            path = os.path.join(folder, "reference.omablend")
            if os.path.exists(path):
                os.remove(path)
            ops = subprocess.run([sys.executable, os.path.join(BENCH, "tests", "native", task + ".py")], capture_output=True, check=True)
            subprocess.run([neutral.DEFAULT_OMABLEND, "edit", path, "--new", "--ops", "-"], input=ops.stdout, check=True, capture_output=True)
        print(task)


if __name__ == "__main__":
    main()
