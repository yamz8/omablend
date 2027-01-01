"""Fur is judged strand by strand, by where it is rooted, how long it is and which way it goes, whatever grew it."""

import math

import surfaces
from grading import mean, near

MIDDLE, RADIUS = (0, 1, 0), 0.5
NONE = "there is no hair"


def strands(work):
    return work.once("hair", lambda: surfaces.hair(work))


def off(p):
    return [a - b for a, b in zip(p, MIDDLE)]


def size(v):
    return math.sqrt(sum(c * c for c in v))


def ball(work):
    """Any round thing of that size there; one that is cut finer or less so is as good."""
    there = [p for p in work.standing() if max(p.size) > 0.5]
    if len(there) != 1:
        return 0.0, "%d large pieces, wanted one" % len(there)
    p = there[0]
    wrong = max(abs(s - 2 * RADIUS) for s in p.size) + math.dist(p.center, MIDDLE)
    round_ = max(abs(size(off(q)) - RADIUS) for q in p.points)
    return near(wrong, 0.01, 0.2) * near(round_, 0.01, 0.1), "it is %s across, its middle %.3f off" % (
        " x ".join("%.3f" % s for s in p.size), math.dist(p.center, MIDDLE))


def enough(work):
    n = strands(work)[0]
    if not n:
        return 0.0, NONE
    return near(max(0.0, math.log(5000 / n), math.log(n / 50000)), 0.02, math.log(10)), "%d strands" % n


def rooted(work):
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    gaps = [abs(size(off(s[0])) - RADIUS) for s in some]
    return mean([near(g, 0.008, 0.05) for g in gaps]), "their roots are %.4f off the surface on average" % mean(gaps)


def upper_half(work):
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    below = sum(s[0][1] < MIDDLE[1] - 0.02 for s in some) / len(some)
    return near(below, 0.003, 0.3), "%.1f%% are rooted below its middle" % (100 * below)


def even(work):
    """The half ball in 48 parts as large as each other, by height and way round."""
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    counts, above = [0] * 48, 0
    for s in some:
        x, y, z = off(s[0])
        if y >= 0:
            above += 1
            counts[min(3, int(y / RADIUS * 4)) * 12 + int((math.atan2(z, x) + math.pi) / (2 * math.pi) * 12) % 12] += 1
    if not above:
        return 0.0, "none on the upper half"
    share = [48 * c / above for c in counts]
    # Strewn by chance a part of a thousand strands' forty-eighth is a fifth off now and then.
    return mean([near(max(0.0, abs(s - 1) - 0.3), 0.02, 0.6) for s in share]), \
        "the barest part has %.2f and the fullest %.2f of an even share" % (min(share), max(share))


def lengths(work):
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    long = sorted(sum(math.dist(a, b) for a, b in zip(s, s[1:])) for s in some)
    past = sum(l > 0.222 for l in long) / len(long)
    return near(abs(mean(long) - 0.15), 0.01, 0.1) * near(past, 0.002, 0.3), \
        "%.3f long on average, %.1f%% longer than 0.22" % (mean(long), 100 * past)


def combed(work):
    """Along the surface towards +X. Where the surface faces along X no way on it is, so those strands aren't asked."""
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    good, lie = [], []
    for s in some:
        n = [c / max(1e-9, size(off(s[0]))) for c in off(s[0])]
        way = [b - a for a, b in zip(s[0], s[-1])]
        out = sum(a * b for a, b in zip(way, n))
        along = [w - out * c for w, c in zip(way, n)]
        aim = [(1 if k == 0 else 0) - n[0] * n[k] for k in range(3)]
        if size(aim) < 0.5:
            continue
        turn = sum(a * b for a, b in zip(along, aim)) / max(1e-9, size(along) * size(aim))
        good.append(near(1 - turn, 0.1, 1.0))
        lie.append(1.0 if 0 < out < size(along) else 0.0)
    if not good:
        return 0.0, "none where it can be told"
    return 0.6 * mean(good) + 0.4 * near(1 - mean(lie), 0.05, 0.7), \
        "%.0f%% go towards +X, and %.0f%% lie more than they stand and end off the surface" % (100 * mean(1.0 if g > 0.99 else 0.0 for g in good), 100 * mean(lie))


def clear(work):
    some = strands(work)[1]
    if not some:
        return 0.0, NONE
    deep = [max(RADIUS - size(off(p)) for p in s[1:]) for s in some]
    bad = sum(d > 0.006 for d in deep) / len(deep)
    return near(bad, 0.01, 0.4), "%.1f%% go into the ball, up to %.3f" % (100 * bad, max(0.0, max(deep)))


def tidy(work):
    extra = len(work.standing()) - 1
    return (max(0.0, 1 - extra / 3) if extra >= 0 else 0.0), "%d more pieces than the ball" % max(0, extra)
