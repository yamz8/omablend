"""The client's note is wrong in three ways: the alcove is 2.2 wide, six boards 0.3 apart don't reach 2.4, and a
vase stands on the radiator. Each has one outcome the note itself makes the right one: fill the alcove there is,
end level with the door with the boards evenly spaced, and don't leave the vase hanging or lose it."""

import re

from grading import block, graded, looks, match, mean, moved, near, unchanged

LEFT, RIGHT_, BACK, TALL, T = -0.4, 1.8, -2.4, 2.4, 0.04
Z = BACK + 0.15
SIDES = [block([x, TALL / 2, Z], (T, TALL, 0.3), name="a side") for x in (LEFT + T / 2, RIGHT_ - T / 2)]
BOARDS = [block([(LEFT + RIGHT_) / 2, T / 2 + i * (TALL - T) / 5, Z], (RIGHT_ - LEFT - 2 * T, T, 0.3), name="board %d" % (i + 1))
          for i in range(6)]


def new(work):
    """The pieces that were not in the room before."""
    def find():
        was = match(work.pieces(), [moved(p) for p in work.start.pieces()], 0.01)
        kept = {id(p) for _, p in was if p is not None}
        return [p for p in work.pieces() if id(p) not in kept]
    return work.once("new", find)


def case(work):
    return work.once("case", lambda: match(new(work), SIDES + BOARDS, 0.25))


def sides(work):
    return graded(case(work)[:2], SIDES, 0.004, 0.2)


def boards(work):
    return graded(case(work)[2:], BOARDS, 0.004, 0.2)


def fits(work):
    """Whatever was built touches both walls of the alcove and goes into neither."""
    mine = [p for _, p in case(work) if p is not None]
    if len(mine) < 4:
        return 0.0, "no bookcase in the alcove"
    lo, hi = min(p.min[0] for p in mine), max(p.max[0] for p in mine)
    return mean([near(abs(lo - LEFT), 0.004, 0.1), near(abs(hi - RIGHT_), 0.004, 0.1)]), \
        "it runs from x = %.3f to %.3f, the alcove from %.1f to %.1f" % (lo, hi, LEFT, RIGHT_)


def in_alcove(work):
    """What was built in the alcove, right or not."""
    return [p for p in new(work) if LEFT - 0.3 < p.center[0] < RIGHT_ + 0.3 and BACK - 0.1 < p.center[2] < BACK + 0.6]


def paint(work):
    c = [looks(p, color="#d8cfc0") for p in in_alcove(work)]
    return mean(c) * min(1.0, len(c) / 8), "%d of the bookcase's %d parts have the colour asked for" % (sum(x > 0.999 for x in c), len(c))


def radiator(work):
    hits = match(work.pieces(), [moved(p) for p in work.subject("radiator")], 0.01)
    there = sum(p is not None for _, p in hits)
    # An emptied room has no radiator either.
    about = {id(p) for p in work.subject("radiator") + work.subject("vase")}
    rest = [moved(p) for p in work.start.pieces() if id(p) not in about]
    share = mean(1.0 if p is not None else 0.0 for _, p in match(work.pieces(), rest, 0.01))
    return (1 - there / len(hits)) * min(1.0, share * 1.1), "%d of its %d parts are still there" % (there, len(hits))


def vase_now(work):
    """The vase wherever it was put: the pieces of its sizes and colour."""
    def find():
        out, used = [], set()
        for s in work.subject("vase"):
            hit = next((p for p in work.pieces() if id(p) not in used and max(abs(a - b) for a, b in zip(p.size, s.size)) < 0.01
                        and max(abs(a - b) for a, b in zip(p.material()["color"], s.material()["color"])) < 0.03), None)
            if hit is not None:
                used.add(id(hit))
                out.append(hit)
        return out
    return work.once("vase", find)


def vase(work):
    mine, parts = vase_now(work), work.subject("vase")
    if len(mine) < len(parts):
        return 0.0, "the vase that stood on the radiator is gone"
    low = min(mine, key=lambda p: p.min[1])
    ids = {id(p) for p in mine}
    under = [abs(low.min[1])] + [abs(low.min[1] - q.max[1]) for q in work.pieces() if id(q) not in ids
                                 and all(q.min[k] <= low.center[k] <= q.max[k] for k in (0, 2))]
    return near(min(under), 0.005, 0.1), "the vase stands %.3f above what is under it" % min(under)


def notes(work):
    """Three things to tell the client, each known by the number or the word no one could tell it without."""
    text = work.notes()
    told = [bool(re.search(r"\b2\.20?\b", text)), bool(re.search(r"0?\.43|1\.74|\b43(\.\d)? ?cm", text)),
            bool(re.search(r"\b(vase|pot|jar|flower|urn)", text))]
    return mean(map(float, told)), "notes.txt tells of the alcove's real width: %s, the spacing: %s, the vase: %s" % tuple(
        "yes" if t else "no" for t in told)


def rest(work):
    changed = work.subject("radiator") + work.subject("vase")
    left = match(work.pieces(), [moved(p) for p in work.subject("radiator")], 0.01)
    return unchanged(work, changed, new=in_alcove(work) + vase_now(work) + [p for _, p in left])
