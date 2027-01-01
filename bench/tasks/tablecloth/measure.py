"""A cloth has no one right shape, so it is judged by what any cloth at rest there does: its own size is kept, it lies
on the top, hangs close to the table with its corners lowest, folds, and goes into nothing, itself included."""

import math

import geometry
from grading import graded, looks, match, mean, near, rod

TOP, RADIUS, SIDE = 0.75, 0.6, 1.6
UP = (0, 1, 0)
TABLE = [rod([0, TOP - 0.02, 0], UP, 0.04, 1.2, name="the top"), rod([0, 0.37, 0], UP, 0.68, 0.1, name="the leg"),
         rod([0, 0.015, 0], UP, 0.03, 0.6, name="the foot")]
NONE = "no single sheet of cloth"


def triangles(piece):
    return [tuple(piece.points[v] for v in t) for t in piece.shape.triangles]


def area(piece):
    total = 0.0
    for a, b, c in triangles(piece):
        n = geometry.cross(geometry.sub(b, a), geometry.sub(c, a))
        total += math.sqrt(geometry.dot(n, n)) / 2
    return total


def cloth(work):
    """The largest piece that isn't a closed solid and is no floor."""
    def find():
        sheets = [p for p in work.standing() if not p.shape.closed and min(p.size[0], p.size[2]) > 0.6]
        return max(sheets, key=area, default=None)
    return work.once("cloth", find)


def found_table(work):
    return work.once("table", lambda: match([p for p in work.standing() if p is not cloth(work)], TABLE, 0.3))


def table(work):
    return graded(found_table(work), TABLE, 0.006, 0.2)


def out(p):
    return math.hypot(p[0], p[2])


def places(piece):
    """Its points, and the middles of its triangles and of their sides: a coarse cloth cuts corners between points."""
    some = list(piece.points)
    for a, b, c in triangles(piece):
        some.append([(x + y + z) / 3 for x, y, z in zip(a, b, c)])
        some += [[(x + y) / 2 for x, y in zip(*s)] for s in ((a, b), (b, c), (c, a))]
    return some


def rim(piece):
    """The sides that one face alone has."""
    sides = {}
    for f in piece.shape.faces:
        for a, b in zip(f, f[1:] + f[:1]):
            key = (min(a, b), max(a, b))
            sides[key] = sides.get(key, 0) + 1
    return [s for s, n in sides.items() if n == 1]


def kept_size(work):
    """No cloth stretched to fit: as much surface as the flat square, and as much edge."""
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    surface = area(c)
    edge = sum(math.dist(c.points[a], c.points[b]) for a, b in rim(c))
    return min(near(abs(surface / SIDE ** 2 - 1), 0.05, 0.25), near(abs(edge / (4 * SIDE) - 1), 0.05, 0.25)), \
        "its surface is %.3f and its edge %.3f long, of a flat square's %.2f and %.1f" % (surface, edge, SIDE ** 2, 4 * SIDE)


def height(t, x, z):
    """How high a triangle is over a place, or None."""
    (ax, ay, az), (bx, by, bz), (cx, cy, cz) = t
    d = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz)
    if abs(d) < 1e-14:
        return None
    u, v = ((bz - cz) * (x - cx) + (cx - bx) * (z - cz)) / d, ((cz - az) * (x - cx) + (ax - cx) * (z - cz)) / d
    return u * ay + v * by + (1 - u - v) * cy if min(u, v, 1 - u - v) >= -1e-9 else None


def lies_on_top(work):
    """All over the table's top, no higher above it than a cloth's own thickness keeps it."""
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    spots = [(r * RADIUS * math.cos(a * math.pi / 8), r * RADIUS * math.sin(a * math.pi / 8))
             for r in (0.1, 0.3, 0.5, 0.7, 0.85) for a in range(16)]
    cut, good, worst = triangles(c), 0.0, 0.0
    for x, z in spots:
        over = [h for h in (height(t, x, z) for t in cut) if h is not None]
        gap = abs(max(over) - TOP) if over else 1.0
        good += near(gap, 0.015, 0.06)
        worst = max(worst, gap)
    return good / len(spots), "it is up to %.3f from the top's upper side" % worst


def hangs(work):
    """What is past the edge comes down by it, and the corners, of which there is most, come lowest."""
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    edge = [c.points[v] for v in {v for side in rim(c) for v in side}]
    far = max(out(p) for p in c.points)
    # How low its edge comes in eight directions, the four along the diagonals first.
    low = []
    for k in (1, 3, 5, 7, 0, 2, 4, 6):
        there = [p[1] for p in edge if abs((math.atan2(p[2], p[0]) - k * math.pi / 4 + math.pi) % (2 * math.pi) - math.pi) < math.pi / 9]
        low.append(min(there, default=TOP))
    corners, sides = low[:4], low[4:]
    # Straight down a corner would come to 0.22 and the middle of a side to 0.55. Folds move both a little.
    return mean([near(max(0.0, far - 0.78), 0.01, 0.3)] + [near(max(0.0, y - 0.36, 0.17 - y), 0.01, 0.2) for y in corners]
                + [near(max(0.0, y - 0.64, 0.40 - y), 0.01, 0.1) for y in sides]), \
        "it reaches %.3f from the middle, its corners come down to %s and its sides to %s" % (
            far, ", ".join("%.2f" % y for y in corners), ", ".join("%.2f" % y for y in sides))


def folds(work):
    """A square that hangs from a round edge has more cloth than room, so it goes in and out on its way round."""
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    y, by = TOP - 0.13, {}
    for t in triangles(c):
        cut = []
        for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
            if (a[1] - y) * (b[1] - y) < 0:
                s = (y - a[1]) / (b[1] - a[1])
                cut.append((a[0] + s * (b[0] - a[0]), a[2] + s * (b[2] - a[2])))
        if len(cut) == 2:
            x, z = (cut[0][0] + cut[1][0]) / 2, (cut[0][1] + cut[1][1]) / 2
            by.setdefault(int((math.atan2(z, x) + math.pi) / (2 * math.pi) * 72) % 72, []).append(math.hypot(x, z))
    if not by:
        return 0.0, "nothing of it hangs 0.13 below the top"
    way = [max(by[k]) for k in sorted(by)]
    # Turns from out to in and back, of at least a hundredth each.
    turns, high, low, rising = 0, way[0], way[0], None
    for r in way + way[:1]:
        high, low = max(high, r), min(low, r)
        if rising is not False and r < high - 0.01:
            turns, rising, low = turns + 1, False, r
        elif rising is not True and r > low + 0.01:
            turns, rising, high = turns + 1, True, r
    return min(1.0, len(by) / 65) * min(1.0, turns / 8), "0.13 below the top it turns in or out %d times on its way round" % turns


def clear(work):
    """Nothing of it in the table or the floor: the share that is, and how deep."""
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    deep = []
    for p in places(c):
        r = out(p)
        deep.append(max(0.0, min(RADIUS - r, TOP - p[1], p[1] - (TOP - 0.04)), min(0.05 - r, TOP - p[1]), min(0.3 - r, 0.03 - p[1]), -p[1]))
    bad = sum(d > 0.003 for d in deep)
    return near(bad / len(deep), 0.002, 0.08), "%d of %d places looked at are in the table or the floor, up to %.3f deep" % (bad, len(deep), max(deep))


def crosses(a, b, t):
    """Whether the line from a to b goes through a triangle, and not only to it."""
    e1, e2, d = geometry.sub(t[1], t[0]), geometry.sub(t[2], t[0]), geometry.sub(b, a)
    h = geometry.cross(d, e2)
    det = geometry.dot(e1, h)
    if abs(det) < 1e-14:
        return False
    s = geometry.sub(a, t[0])
    u = geometry.dot(s, h) / det
    q = geometry.cross(s, e1)
    v, k = geometry.dot(d, q) / det, geometry.dot(e2, q) / det
    return u > 1e-4 and v > 1e-4 and u + v < 1 - 1e-4 and 1e-3 < k < 1 - 1e-3


def through_itself(work):
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    at, cut = c.points, c.shape.triangles
    sides = {tuple(sorted(s)) for t in cut for s in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0]))}
    step = max(0.02, 1.2 * sum(math.dist(at[a], at[b]) for a, b in sides) / len(sides))

    def cells(points):
        lo = [math.floor(min(p[k] for p in points) / step) for k in range(3)]
        hi = [math.floor(max(p[k] for p in points) / step) for k in range(3)]
        return [(x, y, z) for x in range(lo[0], hi[0] + 1) for y in range(lo[1], hi[1] + 1) for z in range(lo[2], hi[2] + 1)]

    grid = {}
    for i, t in enumerate(cut):
        for cell in cells([at[v] for v in t]):
            grid.setdefault(cell, []).append(i)
    bad = 0
    for a, b in sides:
        about = {i for cell in cells([at[a], at[b]]) for i in grid.get(cell, ())}
        bad += any(a not in cut[i] and b not in cut[i] and crosses(at[a], at[b], [at[v] for v in cut[i]]) for i in about)
    return near(bad / len(sides), 0.0005, 0.03), "%d of its %d edges go through another part of it" % (bad, len(sides))


def colours(work):
    c = cloth(work)
    parts = [p for _, p in found_table(work)]
    return mean([looks(c, color="#b03a2e") if c else 0.0] + [looks(p, color="#8a5a3c") if p else 0.0 for p in parts]), \
        "the cloth's colour and the table's"


def tidy(work):
    c = cloth(work)
    if c is None:
        return 0.0, NONE
    extra = work.extra([p for _, p in found_table(work)] + [c])
    return max(0.0, 1 - len(extra) / 3), "not asked for: %s" % extra[0].label() if extra else "nothing else is there"
