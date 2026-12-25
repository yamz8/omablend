import math

from grading import FRONT, block, item, match, mean, near, nothing_else, rod

FRAMES = list(range(1, 98))
R, ROD = 0.4, 1.5


def state(f):
    """Where everything is at a frame: the pin, the piston's middle and the block's middle."""
    a = math.pi - 2 * math.pi * (f - 1) / 48
    pin = (R * math.cos(a), 1 + R * math.sin(a))
    slide = lambda b: R * math.cos(b) + math.sqrt(ROD ** 2 - (R * math.sin(b)) ** 2)
    x = slide(a)
    pushed = R + ROD if f >= 25 else x
    return pin, x, max(1.7, pushed + 0.25) + 0.2


def wants(f):
    pin, x, b = state(f)
    along = ((x - pin[0]) / ROD, (1 - pin[1]) / ROD, 0)
    return [rod([pin[0], pin[1], 0], FRONT, 0.3, 0.12, "the pin"),
            item([(pin[0] + x) / 2, (pin[1] + 1) / 2, 0], [(along, ROD), ((-along[1], along[0], 0), 0.1), (FRONT, 0.06)],
                 ROD * 0.1 * 0.06, "the rod"),
            block([x, 1, 0], (0.5, 0.4, 0.4), name="the piston"), block([b, 1, 0], (0.4, 0.4, 0.4), name="the block")]


def found(work):
    return work.once("found", lambda: {f: match(work.standing(f), wants(f), 0.12) for f in FRAMES})


def followed(which, word):
    def fn(work):
        errors = [found(work)[f][which][0] for f in FRAMES]
        credit = mean(0.0 if e is None else near(e, 0.004, 0.1) for e in errors)
        good = sum(e is not None and e <= 0.004 for e in errors)
        worst = max(range(len(FRAMES)), key=lambda i: 9 if errors[i] is None else errors[i])
        return credit, "%s is right at %d of %d frames; worst at frame %d, %s" % (
            word, good, len(FRAMES), FRAMES[worst], "nowhere near" if errors[worst] is None else "off by %.3f" % errors[worst])
    return fn


pin, connecting_rod, piston, pushed = followed(0, "the pin"), followed(1, "the rod"), followed(2, "the piston"), followed(3, "the block")


def contact(work):
    """What the scene's own piston and block do, wherever they are: they touch while pushing, and never go into each other."""
    good, pushing, worst = 0, 0, 0.0
    for f in FRAMES:
        p, b = found(work)[f][2][1], found(work)[f][3][1]
        if p is None or b is None:
            continue
        gap = b.min[0] - p.max[0]
        before = found(work)[f - 1][3][1] if f > 1 else None
        moving = before is not None and b.center[0] - before.center[0] > 0.002
        wrong = max(-gap, gap if moving else 0.0)
        pushing += moving
        worst = max(worst, wrong)
        good += near(wrong, 0.003, 0.05)
    if not pushing:
        return 0.0, "the block is never pushed"
    return good / len(FRAMES), "worst gap while pushing, or depth into each other: %.3f" % worst


def timing(work):
    s = work.scene
    bad = ["%s %s, wanted %s" % t for t in (("first", s.first, 1), ("last", s.last, 97), ("fps", s.fps, 24)) if abs(t[1] - t[2]) > 0.01]
    there = mean(1.0 if p is not None else 0.0 for _, p in found(work)[1])
    return there * (1 - len(bad) / 3), "; ".join(bad) or "frames 1 to 97 at 24"


def tidy(work):
    return nothing_else(work, found(work)[1], 4)
