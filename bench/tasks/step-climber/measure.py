"""How the animal is made and how it walks are free, so its skin is followed by its own points: where the brief says
a leg has its ankle, knee and hip at frame 1, the skin is cut level there, and the same places on it are looked up
at every later frame. An animal that only stands there breaks few of the rules, and one that glides breaks few of
them either: what the rules earn is scaled by how far it gets on feet that stand."""

import math

from grading import mean, near

LAST = 192
RISERS = [(1.4, 0.12), (1.9, 0.24), (2.4, 0.36)]
FAR, HALF = 4.4, 0.8
LEGS = [(0.0, 0.2), (0.0, -0.2), (0.9, 0.2), (0.9, -0.2)]
NAMES = ["right hind", "left hind", "right front", "left front"]
ANKLE, KNEE, HIP = 0.1, 0.42, 0.76
LEVELS = [ANKLE, 0.2, 0.31, KNEE, 0.53, 0.65, HIP]


def ground(x, z):
    """The height of the floor or the step under a point."""
    if x > FAR or abs(z) > HALF:
        return 0.0
    return max([0.0] + [top for start, top in RISERS if x >= start])


def sunk(p):
    """How deep a point is in the floor or the steps."""
    x, y, z = p
    if y >= 0.36:
        return 0.0
    deep = max(0.0, -y)
    if y < ground(x, z):
        start = min(s for s, top in RISERS if top > y)
        deep = max(deep, min(ground(x, z) - y, x - start, FAR - x, HALF - abs(z)))
    return deep


# --- The skin --------------------------------------------------------------------

class Animal:
    """Everything that stands in the scene at the first frame but the steps, as one list of points and faces."""

    def __init__(self, pieces):
        self.pieces, self.points, self.faces = pieces, [], []
        for p in pieces:
            n = len(self.points)
            self.points += p.points
            self.faces += [[v + n for v in face] for face in p.shape.faces]
        self.closed = all(p.shape.closed for p in pieces)
        self.kinds = []
        for p in pieces:
            # Which of the pieces with the very same faces it is, to find it again at another frame.
            self.kinds.append((p.shape.faces, sum(q.shape.faces == p.shape.faces for q in pieces[:len(self.kinds)])))

    def at(self, pieces):
        """Its points among a later frame's pieces, or None if a part of it is gone or has other faces."""
        out = []
        for faces, nth in self.kinds:
            same = [p for p in pieces if len(p.points) and p.shape.faces == faces]
            if len(same) <= nth:
                return None
            out += same[nth].points
        return out


def is_ground(p):
    return p.max[1] <= 0.38 and (p.min[0] > 1.2 or p.size[0] > 1.5)


def animal(work):
    """The animal at rest, or None."""
    def find():
        own = [p for p in work.standing(work.scene.first) if not is_ground(p)]
        return Animal(own) if any(p.max[1] > 0.6 for p in own) else None
    return work.once("animal", find)


def skin(work):
    """The skin's points at every frame, None where it isn't there with the points and faces it began with."""
    def find():
        rest, out = animal(work), {}
        for f in range(work.scene.first, min(work.scene.last, work.scene.first + LAST - 1) + 1):
            out[f] = None if rest is None else rest.at([p for p in work.pieces(f) if not is_ground(p)])
        return out
    return work.once("skin", find)


def frames(work):
    return sorted(skin(work))


def ring_at(points, faces, leg, y):
    """Where a level cut goes round a leg: [(a, b, t)], places on edges, in order round it; None if there is none."""
    found = {}
    for face in faces:
        for a, b in zip(face, face[1:] + face[:1]):
            ya, yb = points[a][1], points[b][1]
            if (ya < y) != (yb < y):
                a, b = min(a, b), max(a, b)
                t = (y - points[a][1]) / (points[b][1] - points[a][1])
                x, z = (points[a][k] + t * (points[b][k] - points[a][k]) for k in (0, 2))
                if math.hypot(x - leg[0], z - leg[1]) < 0.19:
                    found[a, b] = (t, x, z)
    if len(found) < 3:
        return None
    cx, cz = mean(v[1] for v in found.values()), mean(v[2] for v in found.values())
    return [(a, b, v[0]) for (a, b), v in sorted(found.items(), key=lambda i: math.atan2(i[1][2] - cz, i[1][1] - cx))]


def places(ring, points):
    return [[p + t * (q - p) for p, q in zip(points[a], points[b])] for a, b, t in ring]


def middle_and_area(ring):
    """The middle of what a ring encloses and how much that is, bent or not."""
    c = [mean(p[k] for p in ring) for k in range(3)]
    total, area, moment = [0.0] * 3, 0.0, [0.0] * 3
    parts = []
    for p, q in zip(ring, ring[1:] + ring[:1]):
        u, v = [a - b for a, b in zip(p, c)], [a - b for a, b in zip(q, c)]
        n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
        parts.append((n, u, v))
        total = [a + b for a, b in zip(total, n)]
    size = math.sqrt(sum(a * a for a in total))
    if size < 1e-12:
        return c, 0.0
    for n, u, v in parts:
        w = sum(a * b for a, b in zip(n, total)) / size
        area += w
        moment = [m + w * (a + b) / 3 for m, a, b in zip(moment, u, v)]
    return [a + m / area for a, m in zip(c, moment)], size / 2


def legs(work):
    """At rest, each leg's rings at LEVELS and the points of its sole; None if the skin has no such legs."""
    def find():
        rest = animal(work)
        if rest is None:
            return None
        out = []
        for leg in LEGS:
            rings = [ring_at(rest.points, rest.faces, leg, y) for y in LEVELS]
            sole = [i for i, p in enumerate(rest.points) if p[1] < 0.012 and math.hypot(p[0] - leg[0], p[2] - leg[1]) < 0.19]
            if None in rings or len(sole) < 3:
                return None
            out.append((rings, sole))
        return out
    return work.once("legs", find)


def feet(work):
    """At every frame, for each foot, (how far its lowest place is above what is under it, how far the one that has
    risen most is, the sole's points)."""
    def find():
        out, rest = {}, animal(work)
        for f in frames(work):
            pts = skin(work)[f]
            if pts is None or legs(work) is None:
                out[f] = None
                continue
            out[f] = []
            for _, sole in legs(work):
                at = [pts[i] for i in sole]
                gaps = [p[1] - ground(p[0], p[2]) for p in at]
                # A sole is rounded off at its rim, so each place counts from its height at rest.
                out[f].append((min(gaps), max(g - rest.points[i][1] for g, i in zip(gaps, sole)), at))
        return out
    return work.once("feet", find)


def shape(work):
    """At every frame, for each leg, [(middle, area) at each of LEVELS]."""
    def find():
        out = {}
        for f in frames(work):
            pts = skin(work)[f]
            out[f] = None if pts is None or legs(work) is None else [
                [middle_and_area(places(r, pts)) for r in rings] for rings, _ in legs(work)]
        return out
    return work.once("shape", find)


def stands(foot):
    return foot[0] <= 0.01


def slides(work):
    """At every frame but the last, for each foot that stands then and at the next, how far it moves; None in the air."""
    def find():
        out, fs = {}, frames(work)
        for a, b in zip(fs, fs[1:]):
            now, then = feet(work)[a], feet(work)[b]
            out[a] = None if now is None or then is None else [
                max(math.hypot(q[0] - p[0], q[2] - p[2]) for p, q in zip(m[2], n[2])) if stands(m) and stands(n) else None
                for m, n in zip(now, then)]
        return out
    return work.once("slides", find)


# --- What it comes to --------------------------------------------------------------

def arrived(work):
    """How much of its way each foot has gone at the end."""
    def find():
        fs = frames(work)
        first, last = (feet(work)[f] if fs else None for f in (fs[0], fs[-1]))
        if first is None or last is None:
            return [0.0] * 4
        out = []
        for a, b in zip(first, last):
            # The hindmost point of the sole must get past the third riser.
            from_, to = min(p[0] for p in a[2]), min(p[0] for p in b[2])
            out.append(max(0.0, min(1.0, (to - from_) / (RISERS[-1][0] - from_))))
        return out
    return work.once("arrived", find)


def walked(work):
    """How far it gets, times how much of the time at least two feet stand and stay."""
    def find():
        firm = []
        for f, moves in slides(work).items():
            still = sorted((near(m, 0.004, 0.05) for m in moves or [] if m is not None), reverse=True)
            firm.append(still[1] if len(still) > 1 else 0.0)
        return mean(arrived(work)) * mean(firm)
    return work.once("walked", find)


def through(work, credit, said):
    """A rule's credit from what each frame earns: half of it is the mean, half the mean of the worst tenth of the
    frames, as a fault that comes and goes is seen as much as one that stays."""
    fs = sorted(credit)
    work.memory["credit"] = credit
    if not fs:
        return 0.0, "nothing to judge"
    order = sorted(credit.values())
    worst = min(fs, key=lambda f: credit[f])
    value = (mean(order) + mean(order[:max(1, len(order) // 10)])) / 2
    if credit[worst] < 0.999:
        said += "; kept at %d of %d frames, worst at frame %d" % (sum(c > 0.999 for c in order), len(order), worst)
    return value * walked(work), said


def nothing(work):
    if animal(work) is None:
        return "no animal is there"
    if legs(work) is None:
        return "no four legs are where the brief has them at the first frame"
    return None


# --- Checks -----------------------------------------------------------------------

def beginning(work):
    if nothing(work):
        return 0.0, nothing(work)
    rest, earned, off = animal(work), [], 0.0
    for (rings, sole), leg in zip(legs(work), LEGS):
        cut = [middle_and_area(places(r, rest.points)) for r in rings]
        far = max(math.hypot(c[0] - leg[0], c[2] - leg[1]) for c, _ in cut)
        thick = [2 * math.sqrt(a / math.pi) for _, a in cut]
        at = [rest.points[i] for i in sole]
        long, wide = (max(p[k] for p in at) - min(p[k] for p in at) for k in (0, 2))
        misfit = max(far - 0.02, *(max(0.08 - t, t - 0.2) for t in thick), 0.1 - long, long - 0.24, 0.08 - wide, wide - 0.2)
        earned.append(near(misfit, 0.006, 0.08))
        off = max(off, misfit)
    top = max(rest.points, key=lambda p: p[1])
    trunk = [p for p in rest.points if p[1] > 0.8]
    over = trunk and min(p[0] for p in trunk) < 0.02 and max(p[0] for p in trunk) > 0.88
    timed = work.scene.first == 1 and work.scene.last <= LAST and abs(work.scene.fps - 24) < 0.01
    low = [p for p in rest.points if p[1] < 0.79 and all(math.hypot(p[0] - x, p[2] - z) > 0.19 for x, z in LEGS)]
    return mean([mean(earned), float(bool(over)), float(top[0] > 0.9), float(timed), float(not low)]), \
        "legs at most %.3f from what was asked, frames %d to %d at %g" % (max(0.0, off), work.scene.first, work.scene.last, work.scene.fps)


def steps(work):
    """By points a hair either side of every surface of the steps."""
    fs = [work.scene.first, frames(work)[-1]]
    shares = []
    for f in fs:
        blocks = [p for p in work.pieces(f) if p.max[1] > 0.0101 and is_ground(p) and p.shape.closed]
        good = {True: [], False: []}
        for x in (1.38, 1.42, 1.65, 1.88, 1.92, 2.15, 2.38, 2.42, 3.4, 4.38, 4.42):
            for z in (-0.82, -0.78, 0.0, 0.31, 0.78, 0.82):
                for y in (0.03, 0.105, 0.135, 0.225, 0.255, 0.345, 0.375):
                    want = y < ground(x, z)
                    good[want].append(any(p.solid().contains((x, y, z)) for p in blocks) == want)
        shares.append(max(0.0, mean(good[True]) + mean(good[False]) - 1))
    return min(shares), "%d%% of the steps are as asked" % round(100 * min(shares))


def one_skin(work):
    if nothing(work):
        return 0.0, nothing(work)
    rest = animal(work)
    if not rest.closed:
        return 0.0, "the skin isn't closed"
    triangles, base, credit, worst = [], None, {}, 0.0
    for p in rest.pieces:
        n = p.shape.triangles and rest.points.index(p.points[0])
        triangles += [(a + n, b + n, c + n) for a, b, c in p.shape.triangles]
    for f in frames(work):
        pts = skin(work)[f]
        if pts is None:
            credit[f] = 0.0
            continue
        o, v = pts[0], 0.0
        for a, b, c in triangles:
            (ax, ay, az), (bx, by, bz), (cx, cy, cz) = pts[a], pts[b], pts[c]
            ax, ay, az, bx, by, bz, cx, cy, cz = ax - o[0], ay - o[1], az - o[2], bx - o[0], by - o[1], bz - o[2], cx - o[0], cy - o[1], cz - o[2]
            v += ax * (by * cz - bz * cy) + ay * (bz * cx - bx * cz) + az * (bx * cy - by * cx)
        base = base or v
        off = abs(v / base - 1)
        worst = max(worst, off)
        credit[f] = near(off, 0.12, 0.6)
    value, said = through(work, credit, "what the skin encloses changes by up to %.1f%%, and it is in %d pieces" % (100 * worst, len(rest.pieces)))
    return value / len(rest.pieces), said


def arrives(work):
    if nothing(work):
        return 0.0, nothing(work)
    end = feet(work)[frames(work)[-1]]
    if end is None:
        return 0.0, "the animal isn't whole at the last frame"
    on = [near(max(abs(p[1] - 0.36) for p in foot[2]), 0.012, 0.15) for foot in end]
    way = arrived(work)
    return mean(w * (0.6 + 0.4 * o) for w, o in zip(way, on)) * (0.4 + 0.6 * walked(work) / max(1e-9, mean(way))), \
        "the feet have gone %s of their way" % ", ".join("%d%%" % round(100 * w) for w in way)


def planted(work):
    if nothing(work):
        return 0.0, nothing(work)
    credit, most = {}, (0.0, None, 0)
    for f, moves in slides(work).items():
        if moves is None:
            credit[f] = 0.0
            continue
        earned = []
        for n, (move, foot) in enumerate(zip(moves, feet(work)[f])):
            if stands(foot):
                earned.append(near(max(foot[1], 0.0), 0.0102, 0.1))
            if move is not None:
                earned.append(near(move, 0.0041, 0.05))
                most = max(most, (move, NAMES[n], f), key=lambda m: m[0])
        credit[f] = min(earned, default=0.0)
    said = "a standing foot moves up to %.3f a frame" % most[0] + (" (the %s one at frame %d)" % most[1:] if most[1] else "")
    return through(work, credit, said)


def support(work):
    if nothing(work):
        return 0.0, nothing(work)
    credit = {f: 0.0 if feet_ is None else min(1.0, sum(map(stands, feet_)) / 2) for f, feet_ in feet(work).items()}
    return through(work, credit, "at least %d feet stand" % min([0 if v is None else sum(map(stands, v)) for v in feet(work).values()] or [0]))


def clear(work):
    if nothing(work):
        return 0.0, nothing(work)
    rest, credit, most = animal(work), {}, 0.0
    # Between a large face's corners a step's edge could go unseen, so the middles of the faces count too.
    n = len(rest.points)
    points, faces = range(0, n, max(1, n // 6000)), rest.faces[::max(1, len(rest.faces) // 3000)]
    for f in frames(work):
        pts = skin(work)[f]
        if pts is None:
            credit[f] = 0.0
            continue
        deep = max(sunk(pts[i]) for i in points)
        for face in faces:
            if any(pts[i][1] < 0.4 for i in face):
                deep = max(deep, sunk([mean(pts[i][k] for i in face) for k in range(3)]))
        credit[f] = near(deep, 0.0102, 0.12)
        most = max(most, deep)
    return through(work, credit, "it goes up to %.3f into the floor or a step" % most)


def lengths(work):
    if nothing(work):
        return 0.0, nothing(work)
    a, k, h = (LEVELS.index(y) for y in (ANKLE, KNEE, HIP))
    credit, most, rest = {}, 0.0, shape(work)[frames(work)[0]]
    span = lambda leg, i, j: math.dist(leg[i][0], leg[j][0])
    for f, now in shape(work).items():
        off = 9.0 if now is None else max(abs(span(l, i, j) / span(r, i, j) - 1) for l, r in zip(now, rest) for i, j in ((a, k), (k, h)))
        credit[f] = near(off, 0.0402, 0.4)
        most = max(most, off)
    return through(work, credit, "a part of a leg gets up to %.1f%% longer or shorter" % (100 * most))


def joints(work):
    if nothing(work):
        return 0.0, nothing(work)
    credit, least, rest = {}, 1.0, shape(work)[frames(work)[0]]
    for f, now in shape(work).items():
        share = 0.0 if now is None else min(x[1] / max(1e-9, y[1]) for l, r in zip(now, rest) for x, y in zip(l, r))
        credit[f] = max(0.0, min(1.0, (share - 0.15) / 0.499))
        least = min(least, share)
    # Stiff parts that only overlap at the joints can't be pinched, and aren't a skin that bends.
    value, said = through(work, credit, "a leg keeps at least %d%% of its cross-section" % round(100 * least))
    return value / len(animal(work).pieces), said


def knees(work):
    if nothing(work):
        return 0.0, nothing(work)
    a, k, h = (LEVELS.index(y) for y in (ANKLE, KNEE, HIP))
    most = [0.0] * 4
    for now in shape(work).values():
        for n, leg in enumerate(now or []):
            u, v = ([q - p for p, q in zip(leg[i][0], leg[j][0])] for i, j in ((a, k), (k, h)))
            c = sum(x * y for x, y in zip(u, v)) / max(1e-9, math.hypot(*u) * math.hypot(*v))
            most[n] = max(most[n], math.degrees(math.acos(max(-1.0, min(1.0, c)))))
    return mean(min(1.0, m / 24.9) for m in most) * walked(work), "the knees bend by up to %s degrees" % ", ".join("%d" % m for m in most)


def between(p1, q1, p2, q2):
    """The least distance between two straight pieces."""
    d1, d2, r = ([b - a for a, b in zip(u, v)] for u, v in ((p1, q1), (p2, q2), (p2, p1)))
    dot = lambda u, v: sum(a * b for a, b in zip(u, v))
    a, e, f, b, c = dot(d1, d1), dot(d2, d2), dot(d2, r), dot(d1, d2), dot(d1, r)
    if a < 1e-12 or e < 1e-12:
        return math.dist(p1, p2)
    den = a * e - b * b
    s = max(0.0, min(1.0, (b * f - c * e) / den)) if den > 1e-12 else 0.0
    t = (b * s + f) / e
    if not 0 <= t <= 1:
        t = max(0.0, min(1.0, t))
        s = max(0.0, min(1.0, (b * t - c) / a))
    return math.dist([p + s * d for p, d in zip(p1, d1)], [p + t * d for p, d in zip(p2, d2)])


def apart(work):
    if nothing(work):
        return 0.0, nothing(work)
    credit, most = {}, 0.0
    for f, now in shape(work).items():
        deep = 9.0 if now is None else 0.0
        for i in range(4):
            for j in range(i):
                for (c, r), (d, s) in zip(now[i], now[i][1:]) if now else ():
                    for (e, t), (g, u) in zip(now[j], now[j][1:]):
                        # A leg is as thick as a round one of its cross-section.
                        deep = max(deep, sum(math.sqrt(max(v) / math.pi) for v in ((r, s), (t, u))) - between(c, d, e, g))
        credit[f] = near(deep, 0.01, 0.1)
        most = max(most, deep)
    return through(work, credit, "legs go up to %.3f into one another" % most)


def smooth(work):
    if nothing(work):
        return 0.0, nothing(work)
    fs, credit, fast, sudden, before = frames(work), {}, 0.0, 0.0, None
    n = len(animal(work).points)
    some = range(0, n, max(1, n // 1500))
    for a, b in zip(fs, fs[1:]):
        p, q = skin(work)[a], skin(work)[b]
        if p is None or q is None:
            credit[b], before = 0.0, None
            continue
        moves = [(q[i][0] - p[i][0], q[i][1] - p[i][1], q[i][2] - p[i][2]) for i in some]
        far = math.sqrt(max(x * x + y * y + z * z for x, y, z in moves))
        turn = 0.0 if before is None else math.sqrt(max((x - u) ** 2 + (y - v) ** 2 + (z - w) ** 2 for (x, y, z), (u, v, w) in zip(moves, before)))
        credit[b], before = min(near(far, 0.1202, 0.5), near(turn, 0.0602, 0.4)), moves
        fast, sudden = max(fast, far), max(sudden, turn)
    return through(work, credit, "a point moves up to %.3f a frame, and that changes by up to %.3f" % (fast, sudden))


def together(work):
    """The share of the frames that keep every rule at once. A near miss earns nothing here, as it has its share of
    each rule's own check already."""
    if nothing(work):
        return 0.0, nothing(work)
    fs, credit = frames(work), {}
    for rule in (one_skin, planted, support, clear, lengths, joints, apart, smooth):
        # Each rule leaves what it gave each frame.
        rule(work)
        for f, c in work.memory["credit"].items():
            credit[f] = min(credit.get(f, 1.0), c)
    whole = sum(c > 0.999 for c in credit.values())
    return whole / len(fs) * walked(work) / len(animal(work).pieces), "every rule is kept at %d of %d frames" % (whole, len(fs))
