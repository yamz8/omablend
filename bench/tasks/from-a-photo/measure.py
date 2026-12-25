"""The photograph was drawn from known places (truth.json, written by tools/photo.py), so everything is held against
those, by how far off it is. The things are found by their size and colour: they are only moved and turned."""

import json
import math
import os

from grading import mean, near, same_look
import geometry

with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "truth.json")) as f:
    TRUTH = json.load(f)


def turned(p, degrees):
    """A point turned about the upright, as an object is."""
    a = math.radians(degrees)
    c, s = math.cos(a), math.sin(a)
    return [c * p[0] + s * p[2], p[1], -s * p[0] + c * p[2]]


def from_middle(piece):
    return [geometry.sub(p, piece.middle) for p in piece.points]


def things(work):
    """Each thing: (what the photograph shows, its piece in the start scene, its piece in the answer or None)."""
    def find():
        out, taken = [], set()
        for want, start in zip(TRUTH["things"], work.subject("things")):
            best = None
            for p in work.standing():
                if id(p) in taken or p.volume is None or abs(p.volume / start.volume - 1) > 0.02 or not same_look(p, start):
                    continue
                # It stands upright: as high as it was, its middle as far up in it.
                off = abs(p.size[1] - start.size[1]) + abs((p.middle[1] - p.min[1]) - (start.middle[1] - start.min[1]))
                if off < 0.01 and (best is None or off < best[0]):
                    best = (off, p)
            if best:
                taken.add(id(best[1]))
            out.append((want, start, best and best[1]))
        return out
    return work.once("things", find)


def target(want, start):
    """Where the photograph has a thing's points: in the start scene all stand square, so only the turn is new."""
    here = work_origin(start)
    return [[a + b for a, b in zip(turned(geometry.sub(p, here), want["turn"]), want["position"])] for p in start.points]


def work_origin(start):
    return [start.matrix[r][3] for r in range(3)]


def middle_of(want, start):
    return [a + b for a, b in zip(turned(geometry.sub(start.middle, work_origin(start)), want["turn"]), want["position"])]


def off(want, start, piece):
    return math.dist(piece.middle, middle_of(want, start))


def places(work):
    errors = [None if p is None else off(w, s, p) for w, s, p in things(work)]
    credits = [0.0 if e is None else near(e, 0.008, 0.3) for e in errors]
    worst = max(range(len(errors)), key=lambda i: 9.0 if errors[i] is None else errors[i])
    known = [e for e in errors if e is not None]
    return mean(credits), "off by %.3f in the mean, the %s most (%s)" % (
        mean(known), TRUTH["things"][worst]["name"], "not found" if errors[worst] is None else "%.3f" % errors[worst])


def profile(points):
    """How far a thing reaches each way about its middle, a degree at a time."""
    flat = [(p[0], p[2]) for p in points]
    return [max(x * c + z * s for x, z in flat) for c, s in ((math.cos(math.radians(a)), math.sin(math.radians(a))) for a in range(360))]


def turn_error(want, start, piece):
    """By how many degrees a thing is turned from how the photograph has it; the least, for one that looks the same
    turned half round."""
    real = profile([turned(p, want["turn"]) for p in from_middle(start)])
    mine = profile(from_middle(piece))
    errors = [sum(abs(mine[(a + d) % 360] - real[a]) for a in range(0, 360, 3)) / 120 for d in range(360)]
    least, span = min(errors), max(errors) - min(errors)
    return min(min(d, 360 - d) for d in range(360) if errors[d] <= least + 0.02 * span)


def turns(work):
    credits, worst = [], (0, None)
    for want, start, piece in things(work):
        if want["round"]:
            continue
        if piece is None:
            credits.append(0.0)
            continue
        e = turn_error(want, start, piece)
        worst = max(worst, (e, want["name"]), key=lambda w: w[0])
        # A thing that isn't there yet hasn't been turned either.
        credits.append(near(e, 2.01, 60) * min(1.0, 3 * near(off(want, start, piece), 0.008, 0.3)))
    return mean(credits), "turned wrong by at most %d degrees%s" % (worst[0], worst[1] and " (the %s)" % worst[1] or "")


def standing(work):
    credits, wrong = [], []
    for want, start, piece in things(work):
        e = 9.0 if piece is None else abs(piece.min[1] - (want["position"][1] + start.min[1] - work_origin(start)[1]))
        credits.append(near(e, 0.002, 0.05))
        if credits[-1] < 0.999:
            wrong.append(want["name"])
    return mean(credits), "at the height of what they stand on, all but %s" % ", ".join(wrong) if wrong else "all at the height of what they stand on"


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
    return near(e, 2, 45), "the sun comes from %.1f degrees beside where it did" % e


def frame_of(points, view):
    at = [on_picture(view, p) for p in points]
    if None in at:
        return None
    return min(a[0] for a in at), min(a[1] for a in at), max(a[0] for a in at), max(a[1] for a in at)


def likeness(work):
    """What a look at the two pictures side by side says: each thing's place and size in the picture."""
    mine = work.scene.camera()
    if mine is None:
        return 0.0, "no camera"
    shares = []
    for want, start, piece in things(work):
        a = frame_of(target(want, start), TRUTH["camera"])
        b = None if piece is None else frame_of(piece.points, mine)
        if b is None:
            shares.append(0.0)
            continue
        both = max(0.0, min(a[2], b[2]) - max(a[0], b[0])) * max(0.0, min(a[3], b[3]) - max(a[1], b[1]))
        areas = sum((q[2] - q[0]) * (q[3] - q[1]) for q in (a, b))
        shares.append(both / (areas - both))
    return mean(max(0.0, min(1.0, (s - 0.2) / 0.75)) for s in shares), "the things' frames in the two pictures share %d%%" % round(100 * mean(shares))


def rest(work):
    """A factor: the room and its furniture are as they were, and nothing was added. Lights and the camera are for the
    checks above, as they are to be moved."""
    mine = {id(s) for _, s, _ in things(work)}
    # A thing that was changed, or left out, is for the checks of the things to say.
    room = [p for p in work.start.pieces() if id(p) not in mine]
    left = [p for p in work.pieces() if not any(p is q for _, _, q in things(work))]
    gone = 0
    for p in room:
        same = [q for q in left if math.dist(p.center, q.center) < 0.01 and math.dist(p.size, q.size) < 0.01 and same_look(p, q)]
        if same:
            left.remove(same[0])
        gone += not same
    missing = sum(q is None for _, _, q in things(work))
    wrong = max(gone, len(left) - missing)
    more = len(work.scene.lights()) > 1
    return max(0.0, 1 - 1.5 * wrong / len(room)) * (0.9 if more else 1.0), "%d of %d of the room's own pieces changed or gone, %d others there%s" % (
        gone, len(room), max(0, len(left) - missing), ", and a second light" if more else "")
