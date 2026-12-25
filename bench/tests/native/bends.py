"""Operations for `omablend edit`: four posts that bend, each in another way the benchmark must read at every frame.
A skin, one that keeps its volume, one with modifiers before and after it, and a shape that comes in by keys."""

import json

LEVELS = 9
points = [[x, 0.25 * i, z] for i in range(LEVELS) for x, z in ((-0.1, -0.1), (0.1, -0.1), (0.1, 0.1), (-0.1, 0.1))]
faces = [[0, 1, 2, 3], [4 * LEVELS - 1 - i for i in range(4)]]
for r in range(LEVELS - 1):
    faces += [[4 * r + (i + 1) % 4, 4 * r + i, 4 * r + 4 + i, 4 * r + 4 + (i + 1) % 4] for i in range(4)]

ops = []
for i, name in enumerate(("Plain", "Full", "Between")):
    x = 2.0 * i
    post = {"op": "add", "kind": "mesh", "name": name, "position": [x, 0, 0], "rotation": [0, 15 * i, 0], "mesh": {"vertices": points, "faces": faces}}
    if name == "Between":
        post["modifiers"] = [{"type": "subdivision", "levels": 1}]
    ops += [post,
            {"op": "skeleton", "bones": [{"name": "Low " + name, "head": [x, 0, 0], "tail": [x, 1, 0]},
                                         {"name": "High " + name, "parent": "Low " + name, "tail": [x, 2, 0]}]},
            {"op": "skin", "object": name, "root": "Low " + name, "method": "volume" if name == "Full" else "linear"},
            {"op": "pose", "frame": 1, "bones": {"High " + name: [0, 0, 0]}},
            {"op": "pose", "frame": 11, "bones": {"High " + name: [70, 40, 10]}}]
ops += [{"op": "modifier", "object": "Between", "type": "solidify", "thickness": 0.02},
        {"op": "add", "kind": "mesh", "name": "Shaped", "position": [6, 0, 0], "mesh": {"vertices": points, "faces": faces}},
        {"op": "add", "kind": "mesh", "name": "Leaning", "position": [8, 0, 0],
         "mesh": {"vertices": [[x + 0.5 * y, y, z] for x, y, z in points], "faces": faces}},
        {"op": "shape", "object": "Shaped", "name": "lean", "from": "Leaning"},
        {"op": "key", "object": "Shaped", "channel": "shape.lean", "keys": [
            {"frame": 1, "value": 0, "ease": "linear"}, {"frame": 11, "value": 1}]},
        {"op": "scene", "first": 1, "last": 11}]
print(json.dumps(ops))
