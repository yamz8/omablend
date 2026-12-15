#!/usr/bin/env python3
"""Writes every task's reference.omablend and the scorer's test scenes in bench/tests/scenes.

The references are the hand-written answers, kept as code so the turntable's
and the bouncing ball's keys can be computed. After changing a test scene,
run bench/tests/make_fixtures.py.
"""
import json, math, os, sys

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def box(name, pos, scale, color="#b8bcc4", kind="cube", **extra):
    o = {"name": name, "kind": kind, "position": [round(v, 4) for v in pos], "rotation": [0, 0, 0],
         "scale": [round(v, 4) for v in scale], "color": color}
    o.update(extra)
    return o


def light(name, kind, pos, rot, strength, color="#ffffff"):
    return {"name": name, "kind": kind, "position": pos, "rotation": rot, "scale": [1, 1, 1], "color": color,
            "light": {"strength": strength}}


def camera(pos, rot, fov=40):
    return {"name": "Camera", "kind": "camera", "position": pos, "rotation": rot, "scale": [1, 1, 1],
            "color": "#ffffff", "camera": {"fov": fov, "active": True}}


def floor(w=8, d=8, color="#d8d2c8"):
    return box("Floor", [0, 0, 0], [w, 1, d], color, kind="plane")


def scene(objects, **root):
    s = {"format": "omablend", "version": 2, "objects": objects}
    s.update(root)
    return s


def save(path, s):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(s, f, indent=1)
        f.write("\n")


WOOD, SEAT = "#9a6b45", "#7d5536"


def table_arrayed(color=WOOD):
    return [box("Top", [0, 0.96, 0], [2.4, 0.08, 1.4], color),
            box("Leg", [1.1, 0.46, 0.6], [0.1, 0.92, 0.1], color,
                modifiers=[{"type": "array", "count": 2, "offset": [-2.2, 0, 0]},
                           {"type": "array", "count": 2, "offset": [0, 0, -1.2]}])]


def table_separate(color=WOOD):
    out = [box("Top", [0, 0.96, 0], [2.4, 0.08, 1.4], color)]
    for x in (1.1, -1.1):
        for z in (0.6, -0.6):
            out.append(box("Leg", [x, 0.46, z], [0.1, 0.92, 0.1], color))
    return out


def chair(cx, cz, facing, arrayed=True):
    """facing: the side of the seat the back stands on: '+x', '-x', '+z', '-z'."""
    out = [box("Seat", [cx, 0.475, cz], [0.5, 0.05, 0.5], SEAT)]
    if arrayed:
        out.append(box("Chair leg", [cx + 0.2, 0.225, cz + 0.2], [0.05, 0.45, 0.05], SEAT,
                       modifiers=[{"type": "array", "count": 2, "offset": [-0.4, 0, 0]},
                                  {"type": "array", "count": 2, "offset": [0, 0, -0.4]}]))
    else:
        for dx in (0.2, -0.2):
            for dz in (0.2, -0.2):
                out.append(box("Chair leg", [cx + dx, 0.225, cz + dz], [0.05, 0.45, 0.05], SEAT))
    sign = 1 if facing[0] == "+" else -1
    if facing[1] == "x":
        out.append(box("Back", [cx + sign * 0.225, 0.8, cz], [0.05, 0.6, 0.5], SEAT))
    else:
        out.append(box("Back", [cx, 0.8, cz + sign * 0.225], [0.5, 0.6, 0.05], SEAT))
    return out


def studio(target=(0, 0.6, 0), cam=(4.5, 3.2, 5.5), fov=40):
    """Three lights and a camera aimed at target."""
    dx, dy, dz = (cam[i] - target[i] for i in range(3))
    yaw = math.degrees(math.atan2(dx, dz))
    pitch = -math.degrees(math.atan2(dy, math.hypot(dx, dz)))
    return [light("Key", "sun", [3, 5, 3], [-50, 35, 0], 1.6, "#fff4e0"),
            light("Fill", "point", [-4, 3, 2], [0, 0, 0], 12, "#dce6ff"),
            light("Rim", "spot", [0, 4, -4], [-135, 0, 0], 25),
            camera([round(v, 4) for v in cam], [round(pitch, 3), round(yaw, 3), 0], fov)]


def main():
    T = BENCH + "/tasks/"
    S = BENCH + "/tests/scenes/"

    # table
    save(T + "table/reference.omablend", scene(table_arrayed() + [floor()] + studio((0, 0.5, 0), (3.2, 2.6, 4.2))))
    save(S + "table-separate.omablend", scene(table_separate()))
    save(S + "table-arrayed.omablend", scene(table_arrayed()))
    t = table_separate()  # one leg shortened and lifted off the floor
    t[1]["scale"][1] = 0.72
    t[1]["position"][1] = 0.56
    save(S + "table-leg-floating.omablend", scene(t))
    t = table_arrayed(); t[0]["scale"] = [2.0, 0.08, 1.0]
    save(S + "table-wrong-top.omablend", scene(t))
    t = table_arrayed(); t[1]["position"] = [1.15, 0.46, 0.65]
    save(S + "table-legs-outside.omablend", scene(t))
    t = table_arrayed(); t[0]["position"][1] = 1.06
    save(S + "table-top-floating.omablend", scene(t))
    t = table_separate(); t[0]["position"][1] = 0.9  # top sunk into the legs
    save(S + "table-top-sunk.omablend", scene(t))

    save(S + "table-in-a-box.omablend", scene(table_arrayed() + [box("Crate", [0, 0.6, 0], [3, 1.2, 2], "#808080")]))

    # table-chair
    save(T + "table-chair/reference.omablend",
         scene(table_arrayed() + chair(1.6, 0, "+x") + [floor()] + studio((0.4, 0.5, 0), (3.6, 2.8, 4.6))))

    # dining-set
    chairs = chair(1.6, 0, "+x") + chair(-1.6, 0, "-x") + chair(0, 1.1, "+z") + chair(0, -1.1, "-z")
    save(T + "dining-set/reference.omablend", scene(table_arrayed() + chairs + [floor()] + studio((0, 0.5, 0), (4.2, 3.6, 5.2))))
    sep = chair(1.6, 0, "+x", False) + chair(-1.6, 0, "-x", False) + chair(0, 1.1, "+z", False) + chair(0, -1.1, "-z", False)
    save(S + "dining-separate.omablend", scene(table_separate() + sep))
    save(S + "dining-arrayed.omablend", scene(table_arrayed() + chairs))
    save(S + "dining-missing-chair.omablend", scene(table_arrayed() + chairs[:9]))
    wrong = chair(1.6, 0, "+x") + chair(-1.6, 0, "-x") + chair(0, 1.1, "-z") + chair(0, -1.1, "-z")
    save(S + "dining-chair-backwards.omablend", scene(table_arrayed() + wrong))
    over = chair(1.3, 0, "+x") + chair(-1.6, 0, "-x") + chair(0, 1.1, "+z") + chair(0, -1.1, "-z")
    save(S + "dining-chair-in-table.omablend", scene(table_arrayed() + over))

    # bookshelf: faces +X here, to use the quarter turn.
    ys = [0.115 + i * 0.4175 for i in range(5)]
    shelf = [box("Side", [0, 0.9, 0.48], [0.3, 1.8, 0.04], WOOD,
                 modifiers=[{"type": "array", "count": 2, "offset": [0, 0, -0.96]}]),
             box("Shelf", [0, 0.115, 0], [0.3, 0.03, 0.92], "#c49a6c",
                 modifiers=[{"type": "array", "count": 5, "offset": [0, 0.4175, 0]}]),
             box("Back", [-0.16, 0.9, 0], [0.02, 1.8, 1.0], WOOD)]
    save(T + "bookshelf/reference.omablend", scene(shelf + [floor()] + studio((0, 0.9, 0), (4.2, 2.2, 1.5), 40)))

    # staircase: stacked blocks from the floor, one per step.
    steps = [box("Step %d" % n, [0, 0.09 * n, -0.28 * n + 0.14], [1.0, 0.18 * n, 0.28], "#a8a39a") for n in range(1, 11)]
    save(T + "staircase/reference.omablend", scene(steps + [floor()] + studio((0, 0.9, -1.4), (4.5, 3.2, 3.0), 40)))
    # A variant: one slab per step arrayed up and back, with a solid wedge-shaped support made of stacked slabs.
    slabs = []
    for n in range(1, 11):
        slabs.append(box("Riser %d" % n, [0, 0.09, -0.28 * n + 0.14], [1.0, 0.18, 0.28], "#a8a39a",
                         modifiers=[{"type": "array", "count": n, "offset": [0, 0.18, 0]}]))
    save(S + "staircase-stacked.omablend", scene(slabs))
    floating = [box("Tread %d" % n, [0, 0.18 * n - 0.025, -0.28 * n + 0.14], [1.0, 0.05, 0.28], "#a8a39a") for n in range(1, 11)]
    save(S + "staircase-floating-treads.omablend", scene(floating))

    # snowman
    snow = "#f4f6fa"
    man = [box("Bottom", [0, 0.5, 0], [1, 1, 1], snow, kind="sphere"),
           box("Middle", [0, 1.35, 0], [0.7, 0.7, 0.7], snow, kind="sphere"),
           box("Head", [0, 1.95, 0], [0.5, 0.5, 0.5], snow, kind="sphere"),
           box("Brim", [0, 2.22, 0], [0.5, 0.04, 0.5], "#202020", kind="cylinder"),
           box("Crown", [0, 2.39, 0], [0.3, 0.3, 0.3], "#202020", kind="cylinder"),
           box("Nose", [0, 1.97, 0.3], [0.08, 0.08, 0.2], "#e07020", kind="cone", rotation=[90, 0, 0])]
    save(T + "snowman/reference.omablend", scene(man + [floor(6, 6, "#e8eef4")] + studio((0, 1.2, 0), (3.2, 2.4, 4.4), 40)))
    boxes = [dict(o, kind="cube") if o["kind"] == "sphere" else o for o in man]
    save(S + "snowman-cubes.omablend", scene(boxes))
    sub = [dict(o, kind="cube", scale=[round(v / 0.8492, 4) for v in o["scale"]], modifiers=[{"type": "subdivision", "levels": 3}]) if o["kind"] == "sphere" else o for o in man]
    save(S + "snowman-subdivided.omablend", scene(sub))

    # house: solid block walls and a roof that is a mesh, a triangular prism with a 0.2 overhang.
    ov = 0.2
    hw, hd = 2 + ov, 1.5 + ov
    slope = 1.5 / 1.5
    eave = 2.5 - ov * slope
    verts = [[-hw, eave, hd], [hw, eave, hd], [hw, 4.0, 0], [-hw, 4.0, 0], [-hw, eave, -hd], [hw, eave, -hd]]
    faces = [[0, 1, 2, 3], [5, 4, 3, 2], [4, 5, 1, 0], [0, 3, 4], [1, 5, 2]]
    roof = {"name": "Roof", "kind": "mesh", "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1],
            "color": "#8a3b2e", "mesh": {"vertices": verts, "faces": faces}}
    house = [box("Walls", [0, 1.25, 0], [4, 2.5, 3], "#e8dcc4"), roof,
             box("Door", [0, 1.0, 1.52], [0.9, 2.0, 0.06], "#5a3a22")]
    save(T + "house/reference.omablend", scene(house + [floor(10, 10, "#7a9a5a")] + studio((0, 1.8, 0), (6.5, 4.2, 8.5), 40)))
    flat = [house[0], box("Roof", [0, 3.25, 0], [4.4, 1.5, 3.4], "#8a3b2e"), house[2]]
    save(S + "house-flat-roof.omablend", scene(flat))
    same = [house[0], roof, dict(house[2], color="#e8dcc4")]
    save(S + "house-door-same-colour.omablend", scene(same))

    # product shot
    ball = box("Ball", [0, 0.5, 0], [1, 1, 1], "#3a7bd5", kind="sphere", metallic=0.2, roughness=0.3)
    shot = [floor(8, 8, "#ececec"), ball] + studio((0, 0.5, 0), (2.2, 1.6, 2.8), 40)
    save(T + "product-shot/reference.omablend", scene(shot))
    miss = [floor(8, 8, "#ececec"), ball] + studio((0, 0.5, 0), (2.2, 1.6, 2.8), 40)
    miss[-1]["rotation"][1] += 35  # looks away
    save(S + "product-missed.omablend", scene(miss))
    far = [floor(8, 8, "#ececec"), ball] + studio((0, 0.5, 0), (9, 6, 11), 40)
    save(S + "product-too-far.omablend", scene(far))
    dim = [floor(8, 8, "#ececec"), ball] + studio((0, 0.5, 0), (2.2, 1.6, 2.8), 40)
    del dim[2]
    save(S + "product-two-lights.omablend", scene(dim))

    # bouncing ball: a position key on every frame, linear, on parabolic arcs.
    def xb(f):
        return -3 + 6 * (f - 1) / 47

    def yb(f):
        # Parabolic arcs: 1-12 fall from 2.0, 12-36 arc with apex 1.0 at 24, 36-48 rise to 0.5 at 48.
        if f <= 12:
            return 2.0 * (1 - ((f - 1) / 11) ** 2)
        if f <= 36:
            return 1.0 * (1 - ((f - 24) / 12) ** 2)
        return 0.5 * (1 - ((48 - f) / 12) ** 2)

    keys = [{"frame": f, "value": [round(xb(f), 4), round(yb(f) + 0.25, 4), 0], "ease": "linear"} for f in range(1, 49)]
    bball = box("Ball", [-3, 2.25, 0], [0.5, 0.5, 0.5], "#e04040", kind="sphere", tracks=[{"channel": "position", "keys": keys}])
    save(T + "bouncing-ball/reference.omablend",
         scene([floor(10, 5, "#d8d2c8"), bball] + studio((0, 0.8, 0), (0, 2.2, 9.5), 40), animation={"first": 1, "last": 48, "fps": 24}))
    wrong = json.loads(json.dumps(bball))
    for k in wrong["tracks"][0]["keys"]:
        k["value"][1] = round(k["value"][1] + 0.1, 4)  # never quite touches
    save(S + "bounce-never-touches.omablend", scene([floor(10, 5), wrong], animation={"first": 1, "last": 48, "fps": 24}))

    # turntable
    obj = [floor(8, 8, "#d8d2c8"), box("Column", [0, 0.75, 0], [0.6, 1.5, 0.6], "#9aa0a8"),
           box("Ball", [0, 1.9, 0], [0.8, 0.8, 0.8], "#d0a040", kind="sphere"),
           light("Key", "sun", [3, 5, 3], [-50, 35, 0], 1.5)]
    radius, height, target = 6.0, 2.6, 1.15
    pitch = -math.degrees(math.atan2(height - target, radius))
    pos, rot = [], []
    for i in range(25):
        f, a = i * 4, i * 15
        r = math.radians(a)
        pos.append({"frame": f, "value": [round(radius * math.sin(r), 4), height, round(radius * math.cos(r), 4)], "ease": "linear"})
        rot.append({"frame": f, "value": [round(pitch, 3), a, 0], "ease": "linear"})
    cam = camera(pos[0]["value"], [round(pitch, 3), 0, 0], 40)
    cam["tracks"] = [{"channel": "position", "keys": pos}, {"channel": "rotation", "keys": rot}]
    save(T + "turntable/reference.omablend", scene(obj + [cam], animation={"first": 0, "last": 96, "fps": 24}))
    # Goes only half way round.
    half = json.loads(json.dumps(cam))
    pos2, rot2 = [], []
    for i in range(25):
        f, a = i * 4, i * 7.5
        r = math.radians(a)
        pos2.append({"frame": f, "value": [round(radius * math.sin(r), 4), height, round(radius * math.cos(r), 4)], "ease": "linear"})
        rot2.append({"frame": f, "value": [round(pitch, 3), a, 0], "ease": "linear"})
    half["tracks"] = [{"channel": "position", "keys": pos2}, {"channel": "rotation", "keys": rot2}]
    save(S + "turntable-half.omablend", scene(obj + [half], animation={"first": 0, "last": 96, "fps": 24}))
    stare = json.loads(json.dumps(cam))
    stare["tracks"] = [stare["tracks"][0]]  # moves round but keeps looking along -Z
    save(S + "turntable-no-aim.omablend", scene(obj + [stare], animation={"first": 0, "last": 96, "fps": 24}))


main()
