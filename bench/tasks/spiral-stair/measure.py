import math

from grading import RIGHT, UP, FRONT, block, graded, item, match, mean, near, nothing_else, rod

RISE, STEP, RAIL_R = 0.2, 22.5, 1.09


def out(angle):
    """The direction away from the column at an angle anticlockwise from +X, seen from above."""
    a = math.radians(angle)
    return (math.cos(a), 0, -math.sin(a))


def across(angle):
    a = math.radians(angle)
    return (math.sin(a), 0, math.cos(a))


def at(angle, r, y):
    d = out(angle)
    return [d[0] * r, y, d[2] * r]


def wants():
    treads = [block(at(k * STEP, 0.65, (k + 1) * RISE - 0.025), (1.0, 0.05, 0.28), (out(k * STEP), UP, across(k * STEP)),
                    "tread %d" % (k + 1)) for k in range(16)]
    balusters = [rod(at(k * STEP, RAIL_R, (k + 1) * RISE + 0.475), UP, 0.95, 0.04, "baluster %d" % (k + 1)) for k in range(16)]
    column = [rod([0, 1.7, 0], UP, 3.4, 0.3, "the column")]
    landing = [block([0.75, 3.35, 0], (1.2, 0.1, 1.2), (RIGHT, UP, FRONT), "the landing")]
    return treads, balusters, column, landing


def found(work):
    return work.once("found", lambda: [match(work.standing(), w, 0.15) for w in wants()])


def treads(work):
    return graded(found(work)[0], wants()[0], 0.005, 0.1)


def balusters(work):
    return graded(found(work)[1], wants()[1], 0.005, 0.1)


def column(work):
    return graded(found(work)[2], wants()[2], 0.01, 0.1)


def landing(work):
    return graded(found(work)[3], wants()[3], 0.005, 0.1)


def rail_piece(work):
    """The rail: the one other piece that reaches as wide as the balusters stand."""
    used = {id(p) for group in found(work) for _, p in group if p is not None}
    rest = [p for p in work.standing() if id(p) not in used]
    return max(rest, key=lambda p: p.size[0] + p.size[2], default=None)


def rail(work):
    """Sampled along the line it should follow: solid at the centre and just inside the tube, empty just outside."""
    p = rail_piece(work)
    if p is None or not p.shape.closed:
        return 0.0, "no closed piece runs round the stair"
    solid, good, total, lowest = p.solid(), 0, 0, None
    for i in range(1, 120):
        angle = i / 120 * 15 * STEP
        centre = 0.95 + RISE + RISE * angle / STEP
        slots = [((0, 0), True), ((0.02, 0), True), ((-0.02, 0), True), ((0, 0.02), True), ((0, -0.02), True),
                 ((0.04, 0), False), ((-0.04, 0), False), ((0, 0.042), False), ((0, -0.042), False)]
        right = all(solid.contains([a + n for a, n in zip(at(angle, RAIL_R + dr, centre + dy), (1e-6, 2e-6, 3e-6))]) == want
                    for (dr, dy), want in slots)
        total += 1
        good += right
        if not right and lowest is None:
            lowest = angle
    said = "at %d of %d places along it the tube is where it should be, 0.06 across" % (good, total)
    return good / total, said + ("" if lowest is None else "; first wrong %.0f degrees round" % lowest)


def ends(work):
    """The rail's two ends are right above the first and the last baluster."""
    p = rail_piece(work)
    if p is None:
        return 0.0, "no rail"
    errors = []
    for angle, sign in ((0, 1), (15 * STEP, -1)):
        c = at(angle, RAIL_R, 0.95 + RISE + RISE * angle / STEP)
        t = [sign * v for v in across(angle)]
        # How far the rail comes past the end, against the way it runs; only its points near that end.
        close = [q for q in p.points if math.dist(q, c) < 0.2]
        errors.append(abs(max((sum((a - b) * v for a, b, v in zip(q, c, t)) for q in close), default=1.0)))
    return mean(near(e, 0.02, 0.2) for e in errors), "the ends are %.3f and %.3f from above the end balusters" % tuple(errors)


def tidy(work):
    groups = [f for g in found(work) for f in g] + [(0, rail_piece(work))]
    return nothing_else(work, groups, 8)
