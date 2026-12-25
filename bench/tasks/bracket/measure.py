"""Judged by points a hair inside and outside every surface the brief names, and by the solid's volume."""

import math

from grading import near

GAP = 0.008
VOLUME = 0.5350


def body(p, slack=0.0):
    """Whether a point is in the bracket, worked out from the brief alone."""
    x, y, z = p
    r = math.hypot(x, z)
    plate = abs(x) <= 1.0 and 0 <= y <= 0.2 and abs(z) <= 0.6
    boss = r <= 0.3 and 0 <= y <= 0.7
    rib = abs(x) <= 0.04 and 0.2 <= y <= 0.6 and r <= 0.55 and abs(z) >= 0.2 and y <= 0.2 + 0.4 * (0.55 - abs(z)) / (0.55 - math.sqrt(0.09 - 0.0016))
    if not (plate or boss or rib) or r < 0.15:
        return False
    for i in range(6):
        d = math.hypot(x - 0.45 * math.cos(math.pi * i / 3), z - 0.45 * math.sin(math.pi * i / 3))
        if (d < 0.05 and y <= 0.2) or (d < 0.09 and 0.12 < y <= 0.2):
            return False
    if y <= 0.2 and abs(abs(x) - 0.8) < 0.1 and any(abs(z - c) < 0.03 for c in (-0.42, -0.14, 0.14, 0.42)):
        return False
    return not (y < 0.05 and abs(z) < 0.05)


def solid(work):
    pieces = [p for p in work.standing() if p.shape.closed]
    return max(pieces, key=lambda p: p.volume or 0, default=None)


def sampled(work, points):
    """The worse of two shares: of the points that should be solid and are, and of those that should be empty and are."""
    p = solid(work)
    if p is None:
        return 0.0, "no closed solid in the scene"
    whole = work.once("all", work.scene.solid)
    shares, said = [], []
    for want, word in ((True, "solid"), (False, "empty")):
        mine = [q for q in points if body(q) == want]
        good = sum(whole.inside(q) == want for q in mine)
        shares.append(good / len(mine) if mine else 1.0)
        said.append("%d of %d points that should be %s are" % (good, len(mine), word))
    # A blank with none of the cuts already has the one kind; the credit is for telling them apart.
    return max(0.0, shares[0] + shares[1] - 1), ", ".join(said)


def ring(cx, cz, radii, heights, n=24):
    return [(cx + r * math.cos(2 * math.pi * (i + 0.37) / n), y, cz + r * math.sin(2 * math.pi * (i + 0.37) / n))
            for r in radii for y in heights for i in range(n)]


def around(lo, hi, others):
    return [lo - GAP, lo + GAP, hi - GAP, hi + GAP] + others


def plate(work):
    pts = [(x, y, z) for x in around(-1.0, 1.0, [-0.65, 0.65]) for y in (-GAP, GAP, 0.1, 0.2 - GAP, 0.2 + GAP)
           for z in around(-0.6, 0.6, [-0.28, 0.28])]
    return sampled(work, pts)


def boss(work):
    return sampled(work, ring(0, 0, (0.3 - GAP, 0.3 + GAP), (0.25, 0.45, 0.65, 0.7 - GAP, 0.7 + GAP)))


def bore(work):
    return sampled(work, ring(0, 0, (0.03, 0.15 - GAP, 0.15 + GAP), (GAP, 0.07, 0.15, 0.4, 0.69)))


def holes(work):
    pts = []
    for i in range(6):
        c = (0.45 * math.cos(math.pi * i / 3), 0.45 * math.sin(math.pi * i / 3))
        pts += ring(*c, (0.05 - GAP, 0.05 + GAP), (0.01, 0.07, 0.112), 12)
        pts += ring(*c, (0.05 - GAP, 0.09 - GAP, 0.09 + GAP), (0.128, 0.19), 12)
    return sampled(work, pts)


def ribs(work):
    top = lambda z: 0.2 + 0.4 * (0.55 - z) / (0.55 - math.sqrt(0.09 - 0.0016))
    pts = [(x, y, s * z) for s in (1, -1) for x in (-0.04 - GAP, -0.04 + GAP, 0, 0.04 - GAP, 0.04 + GAP)
           for z in (0.32, 0.38, 0.44, 0.5, 0.53) for y in (0.2 + GAP, top(z) - 0.012, top(z) + 0.012)]
    return sampled(work, pts)


def slots(work):
    pts = [(s * x, y, c + z) for s in (1, -1) for c in (-0.42, -0.14, 0.14, 0.42)
           for x in (0.7 - GAP, 0.7 + GAP, 0.8, 0.9 - GAP, 0.9 + GAP) for z in (-0.03 - GAP, -0.03 + GAP, 0.03 - GAP, 0.03 + GAP)
           for y in (0.06, 0.1, 0.19)]
    return sampled(work, pts)


def groove(work):
    pts = [(x, y, z) for x in (-0.99, -0.65, -0.55, -0.2, 0.2, 0.55, 0.65, 0.99) for y in (GAP, 0.05 - GAP, 0.05 + GAP)
           for z in (-0.05 - GAP, -0.05 + GAP, 0, 0.05 - GAP, 0.05 + GAP)]
    return sampled(work, pts)


def one_solid(work):
    standing = work.standing()
    whole = [p for p in standing if p.shape.closed]
    if not whole:
        return 0.0, "%d pieces, none of them closed" % len(standing)
    shapes = sampled(work, ring(0, 0, (0.2, 0.4), (0.1, 0.25)))[0]
    return shapes / len(standing), "%d separate pieces, %d of them closed" % (len(standing), len(whole))


def volume(work):
    p = solid(work)
    if p is None:
        return 0.0, "no closed solid"
    off = abs(p.volume / VOLUME - 1)
    return near(off, 0.003, 0.05), "volume %.5f, wanted %.5f (%.1f%% off)" % (p.volume, VOLUME, 100 * off)
