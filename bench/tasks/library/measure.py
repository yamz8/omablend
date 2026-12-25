import math

from grading import graded, looks, match, mean, misfit, moved, unchanged

BLUE = "#204080"


def found(work):
    """What became of every start piece some change is about: where the brief sends it, with the piece found there."""
    def find():
        shelf = sorted(work.subject("shelf"), key=lambda p: p.min[0])
        x, order = min(p.min[0] for p in shelf), []
        for p in sorted(shelf, key=lambda p: -p.size[1]):
            order.append((p, moved(p, (x - p.min[0], 0, 0))))
            x += p.size[0]
        lowered = [(p, moved(p, (0, -0.05, 0))) for p in work.subject("lowered")]
        top = work.subject("right top")[0]
        lamp = work.subject("lamp")
        lo = [min(p.min[k] for p in lamp) for k in range(3)]
        hi = [max(p.max[k] for p in lamp) for k in range(3)]
        by = (top.center[0] - (lo[0] + hi[0]) / 2, top.max[1] - lo[1], top.center[2] - (lo[2] + hi[2]) / 2)
        moves = {"shelf": order, "lowered": lowered, "lamp": [(p, moved(p, by)) for p in lamp]}
        done = {id(p) for v in moves.values() for p, _ in v}
        moves["red"] = [(p, moved(p)) for p in work.subject("red") if id(p) not in done]
        free, out = list(work.pieces()), {}
        for name in ("shelf", "lowered", "lamp", "red"):
            hits = books(free, moves[name]) if name == "shelf" else match(free, [w for _, w in moves[name]], 0.3 if name != "red" else 0.02)
            used = {id(p) for _, p in hits}
            free = [p for p in free if id(p) not in used]
            out[name] = (moves[name], hits)
        return out
    return work.once("found", find)


def books(free, moves):
    """The books of the shelf that is put in order, each known by its height, which no other there shares, so that
    one in the wrong place is not taken for its neighbour."""
    out = []
    for s, w in moves:
        near_by = [p for p in free if max(abs(a - b) for a, b in zip(p.size, s.size)) < 0.004
                   and abs(p.center[1] - w["center"][1]) < 0.1 and math.dist(p.middle, w["center"]) < 2.4]
        p = min(near_by, key=lambda p: round(misfit(p, w), 4), default=None)
        out.append((None, None) if p is None else (misfit(p, w), p))
    return out


def places(name, tol, zero):
    def fn(work):
        moves, hits = found(work)[name]
        return graded(hits, [w for _, w in moves], tol, zero)
    return fn


shelf = places("shelf", 0.003, 0.04)
lowered = places("lowered", 0.003, 0.045)
lamp = places("lamp", 0.005, 0.2)


def lamp_whole(work):
    """The lamp left its table and stands together, wherever it now is."""
    _, hits = found(work)["lamp"]
    return mean(1.0 if p is not None else 0.0 for _, p in hits), "%d of the lamp's %d parts are near the right table's middle" % (
        sum(p is not None for _, p in hits), len(hits))


def recoloured(work):
    red = {id(p) for p in work.subject("red")}
    credits = []
    for moves, hits in found(work).values():
        credits += [0.0 if p is None else looks(p, color=BLUE) for (s, _), (_, p) in zip(moves, hits) if id(s) in red]
    return mean(credits), "%d of %d red books in the cases are blue" % (sum(c > 0.999 for c in credits), len(credits))


def kept_look(work):
    """The things moved for another change have kept the colour they had, if it wasn't to change."""
    red = {id(p) for p in work.subject("red")}
    credits = []
    for name in ("shelf", "lowered", "lamp"):
        moves, hits = found(work)[name]
        for (s, _), (_, p) in zip(moves, hits):
            if id(s) not in red:
                want = "#%02x%02x%02x" % tuple(round(255 * c) for c in s.material()["color"])
                credits.append(0.0 if p is None else looks(p, color=want))
    return mean(credits), "%d of %d moved things of other colours look as they did" % (
        sum(c > 0.999 for c in credits), len(credits))


def rest(work):
    groups = found(work).values()
    return unchanged(work, [s for moves, _ in groups for s, _ in moves], new=[p for _, hits in groups for _, p in hits] + leftovers(work))


def leftovers(work):
    """Pieces a change was about that were left as they were: their own check has judged them."""
    out, used = [], {id(p) for _, hits in found(work).values() for _, p in hits if p is not None}
    for moves, _ in found(work).values():
        hits = match([p for p in work.pieces() if id(p) not in used], [moved(s) for s, _ in moves], 0.01)
        out += [p for _, p in hits if p is not None]
        used |= {id(p) for _, p in hits if p is not None}
    return out
