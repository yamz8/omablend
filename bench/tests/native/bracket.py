"""The bracket as operations for `omablend edit --new`: solids joined, then cut by others."""
import json
import math


def round_(r, cx=0.0, cy=0.0, n=96):
    return [[cx + r * math.cos(2 * math.pi * i / n), cy + r * math.sin(2 * math.pi * i / n)] for i in range(n)]


ops, cutters = [], []


def flat(name, outline, low, high):
    """An outline seen from above, from one height to another. Turned -90 about X, its Y points to -Z."""
    ops.append({"op": "extrude", "name": name, "outline": outline, "depth": high - low, "position": [0, (low + high) / 2, 0],
                "rotation": [-90, 0, 0]})


def oblong(x, y, w, d):
    return [[x - w / 2, y - d / 2], [x + w / 2, y - d / 2], [x + w / 2, y + d / 2], [x - w / 2, y + d / 2]]


def cut(name, outline, low, high):
    flat(name, outline, low, high)
    cutters.append(name)


flat("Bracket", oblong(0, 0, 2, 1.2), 0, 0.2)
flat("Boss", round_(0.3), 0.1, 0.7)
# The rib's sloping line, from 0.55 out at the plate to 0.6 high at the boss, carried on into both of them.
at = math.sqrt(0.09 - 0.0016)
slope = 0.4 / (0.55 - at)
for side, turn in (("front", -90), ("back", 90)):
    ops.append({"op": "extrude", "name": "Rib " + side, "depth": 0.08, "rotation": [0, turn, 0],
                "outline": [[0.2, 0.1], [0.55 + 0.1 / slope, 0.1], [0.2, 0.6 + slope * (at - 0.2)]]})
ops.append({"op": "boolean", "object": "Bracket", "with": ["Boss", "Rib front", "Rib back"], "how": "union"})
cut("Bore", round_(0.15), -0.1, 0.8)
for i in range(6):
    c = (0.45 * math.cos(math.pi * i / 3), 0.45 * math.sin(math.pi * i / 3))
    cut("Hole %d" % i, round_(0.05, *c), -0.1, 0.3)
    # The counterbore stops short of the rib and the boss above the plate.
    cut("Counterbore %d" % i, round_(0.09, *c), 0.12, 0.2 + 1e-4)
for x in (-0.8, 0.8):
    for k in range(4):
        cut("Slot %g %d" % (x, k), oblong(x, -0.42 + 0.28 * k, 0.2, 0.06), -0.1, 0.3)
cut("Groove", oblong(0, 0, 2.2, 0.1), -0.1, 0.05)
ops.append({"op": "boolean", "object": "Bracket", "with": cutters})
print(json.dumps(ops))
