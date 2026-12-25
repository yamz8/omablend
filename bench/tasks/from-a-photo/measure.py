"""The photograph was drawn from a known scene (truth.json, written by tools/photo.py), so everything is held against
that. The things on the table are the agent's own: they are judged by the space they fill and by their bounds, never by
how they were made or into how many parts."""

import json
import math
import os

import geometry
from grading import mean, near, same_look

with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "truth.json")) as f:
    TRUTH = json.load(f)


class Thing:
    """One of the things in the photograph."""
    def __init__(self, data):
        self.name, self.points = data["name"], data["vertices"]
        self.solid = geometry.Solid([(self.name, data["vertices"], data["faces"])])
        for p in self.solid.pieces:
            fine(p)
        self.triangles = [t for p in self.solid.pieces for t in p.triangles]
        self.min = [min(p[k] for p in self.points) for k in range(3)]
        self.max = [max(p[k] for p in self.points) for k in range(3)]


def fine(piece):
    """A closed piece whose triangles are sorted into cells to its own measure: these things are small and round, and
    a cell of the usual size would hold most of one."""
    piece.cell = max(1e-4, max(b - a for a, b in zip(piece.min, piece.max)) / 40)
    return piece


def things(work):
    return work.once("things", lambda: [Thing(d) for d in TRUTH["things"]])


def room(work):
    """The start scene's pieces, each with the one like it in the answer or None, and the answer's own pieces."""
    def find():
        left, pairs = list(work.pieces()), []
        for p in work.start.pieces():
            same = [q for q in left if math.dist(p.center, q.center) < 0.01 and math.dist(p.size, q.size) < 0.01 and same_look(p, q)]
            if same:
                left.remove(same[0])
            pairs.append((p, same[0] if same else None))
        # A piece of the room that was moved or painted is no thing on the table.
        for p, q in pairs:
            if q is None:
                left = [r for r in left if math.dist(p.size, r.size) > 0.01]
        return pairs, left
    return work.once("room", find)


def own(work):
    """The answer's things: its own closed pieces."""
    return [p for p in room(work)[1] if p.shape.closed]


def share(a, b):
    """The part of the space in either of two boxes that is in both."""
    both = bulk_a = bulk_b = 1.0
    for k in range(3):
        both *= max(0.0, min(a.max[k], b.max[k]) - max(a.min[k], b.min[k]))
        bulk_a, bulk_b = bulk_a * (a.max[k] - a.min[k]), bulk_b * (b.max[k] - b.min[k])
    return both / max(1e-12, bulk_a + bulk_b - both)


def belongs(work):
    """Which of the answer's pieces make which thing: each goes to the thing whose bounds it fits best, or, where it
    meets none, to the nearest within reach. The rest belong to none."""
    def find():
        out, rest = [[] for _ in things(work)], []
        for p in own(work):
            fits = [share(t, p) for t in things(work)]
            best = max(range(len(fits)), key=lambda i: fits[i])
            if fits[best] == 0:
                far = [math.dist(p.center, [(a + b) / 2 for a, b in zip(t.min, t.max)]) for t in things(work)]
                best = min(range(len(far)), key=lambda i: far[i])
                if far[best] > 0.25:
                    rest.append(p)
                    continue
            out[best].append(p)
        return out, rest
    return work.once("belongs", find)


def bounds(work):
    credits, errors = [], []
    for thing, pieces in zip(things(work), belongs(work)[0]):
        if not pieces:
            credits.append(0.0)
            errors.append(None)
            continue
        lo = [min(p.min[k] for p in pieces) for k in range(3)]
        hi = [max(p.max[k] for p in pieces) for k in range(3)]
        e = mean(abs(a - b) for a, b in zip(lo + hi, thing.min + thing.max))
        credits.append(near(e, 0.003, 0.1))
        errors.append(e)
    worst = max(range(len(errors)), key=lambda i: 9.0 if errors[i] is None else errors[i])
    known = [e for e in errors if e is not None]
    return mean(credits), "%d of %d things there, their bounds off by %.4f in the mean, the %s most" % (
        len(known), len(errors), mean(known), TRUTH["things"][worst]["name"])


def space(work):
    """Thing by thing, the space both scenes fill over the space either does, in a box a little larger than it.
    All else that is in there counts in both, so a pear in a bowl is held against a pear in a bowl."""
    def find():
        mine, out = [(p, fine(p.solid())) for p in own(work)], []
        for thing in things(work):
            lo, hi = [c - 0.012 for c in thing.min], [c + 0.012 for c in thing.max]
            close = [s for p, s in mine if all(p.min[k] < hi[k] and p.max[k] > lo[k] for k in range(3))]
            real = [t.solid for t in things(work) if all(t.min[k] < hi[k] and t.max[k] > lo[k] for k in range(3))]
            cell = (math.prod(b - a for a, b in zip(lo, hi)) / 9000) ** (1 / 3)
            n = [max(4, round((b - a) / cell)) for a, b in zip(lo, hi)]
            both = either = 0
            for i in range(n[0]):
                for j in range(n[1]):
                    for l in range(n[2]):
                        # Off any even grid, as the faces of a box may lie on one.
                        p = [a + (b - a) * (m + 0.5 + 0.13 * math.sin(7.1 * m + k)) / of
                             for k, (a, b, m, of) in enumerate(zip(lo, hi, (i, j, l), n))]
                        a, b = any(s.inside(p) for s in real), any(s.contains(p) for s in close)
                        both += a and b
                        either += a or b
            out.append(both / either)
        return out
    shares = work.once("space", find)
    worst = min(range(len(shares)), key=lambda i: shares[i])
    return mean(max(0.0, min(1.0, (s - 0.1) / 0.8)) for s in shares), "they share %d%% of their space in the mean, the %s least with %d%%" % (
        round(100 * mean(shares)), TRUTH["things"][worst]["name"], round(100 * shares[worst]))


def on_picture(camera, p):
    """Where a point falls on the picture, from its middle in halves of its height; None behind the camera."""
    d = geometry.sub(p, camera["position"])
    far = -geometry.dot(d, camera["back"])
    if far < 0.01 or "fovY" not in camera:
        return None
    k = 1 / (far * math.tan(math.radians(camera["fovY"]) / 2))
    return geometry.dot(d, camera["right"]) * k, geometry.dot(d, camera["up"]) * k


def camera(work):
    mine = work.scene.camera()
    if mine is None:
        return 0.0, "no camera"
    errors = []
    # The table's corners and the ground plan of what stands on it, at two heights.
    for x in (-0.8, -0.4, 0.0, 0.4, 0.8):
        for z in (-0.45, 0.0, 0.45):
            for y in (0.75, 1.0):
                a, b = on_picture(TRUTH["camera"], (x, y, z)), on_picture(mine, (x, y, z))
                errors.append(1.0 if b is None else min(1.0, math.dist(a, b) / 2))
    r = work.scene.data["render"]
    shaped = near(abs(r["width"] / r["height"] / (4 / 3) - 1), 0.01, 0.4)
    return near(mean(errors), 0.004, 0.2) * shaped, "the table is %.1f%% of the picture's height from where it should be in it" % (100 * mean(errors))


def sun(work):
    suns = [l for l in work.scene.lights() if l["kind"] == "sun" and l["direction"]]
    if not suns:
        return 0.0, "no sun"
    strongest = max(suns, key=lambda l: l["strength"])
    c = -geometry.dot(strongest["direction"], TRUTH["sun"])
    e = math.degrees(math.acos(max(-1.0, min(1.0, c))))
    return near(e, 3, 45), "the sun comes from %.1f degrees beside where it did" % e


def mask(triangles, view, high=480):
    """The squares of the picture that triangles cover."""
    out, wide = set(), high * 4 // 3
    for t in triangles:
        at = [on_picture(view, p) for p in t]
        if None in at:
            continue
        flat = [(wide / 2 + x * high / 2, high / 2 - y * high / 2) for x, y in at]
        lo, hi = max(0, math.ceil(min(q[1] for q in flat) - 0.5)), min(high - 1, math.floor(max(q[1] for q in flat) - 0.5))
        for row in range(lo, hi + 1):
            y, xs = row + 0.5, []
            for (x0, y0), (x1, y1) in zip(flat, flat[1:] + flat[:1]):
                if (y0 <= y) != (y1 <= y):
                    xs.append(x0 + (y - y0) * (x1 - x0) / (y1 - y0))
            if xs:
                out.update((row, c) for c in range(max(0, math.ceil(min(xs) - 0.5)), min(wide - 1, math.floor(max(xs) - 0.5)) + 1))
    return out


def likeness(work):
    """What a look at the two pictures side by side says of the things' outlines."""
    mine = work.scene.camera()
    if mine is None:
        return 0.0, "no camera"
    a = mask([t for thing in things(work) for t in thing.triangles], TRUTH["camera"])
    b = mask([t for p in own(work) for t in p.solid().triangles], mine)
    s = len(a & b) / len(a | b)
    return max(0.0, min(1.0, (s - 0.3) / 0.65)), "the things' outlines in the two pictures share %.1f%%" % (100 * s)


def rest(work):
    """A factor: the room and its furniture are as they were, and nothing but the things was added. The camera and the
    sun are for the checks above."""
    pairs, _ = room(work)
    gone, more = sum(q is None for _, q in pairs), len(belongs(work)[1]) + sum(not p.shape.closed for p in room(work)[1])
    lamps = len(work.scene.lights()) > 1
    return max(0.0, 1 - 1.5 * gone / len(pairs) - 0.05 * more) * (0.9 if lamps else 1.0), "%d of %d of the room's pieces changed or gone, %d others there%s" % (
        gone, len(pairs), more, ", and a second light" if lamps else "")
