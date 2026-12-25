import math

from grading import FRONT, block, graded, item, looks, match, mean, near, nothing_else, rod

MID, FACE = 0.9, 0.25


def spoke(degrees):
    """The direction a hand points, clockwise from 12 seen from the front, and the direction across it."""
    a = math.radians(degrees)
    return (math.sin(a), math.cos(a), 0), (math.cos(a), -math.sin(a), 0)


def bar(degrees, inner, outer, width, z, thick, name):
    along, across = spoke(degrees)
    r = (inner + outer) / 2
    return item([along[0] * r, MID + along[1] * r, z], [(along, outer - inner), (across, width), (FRONT, thick)],
                (outer - inner) * width * thick, name)


CASE = [block([0, 0.82, 0], (1.2, 1.4, 0.5), name="the case")]
BALLS = [item([x, 0.06, z], [((1, 0, 0), 0.12), ((0, 1, 0), 0.12), ((0, 0, 1), 0.12)], math.pi / 6 * 0.12 ** 3, "a ball")
         for x in (-0.5, 0.5) for z in (-0.15, 0.15)]
DIAL = [rod([0, MID, FACE + 0.01], FRONT, 0.02, 0.9, "the dial")]
BEZEL = [item([0, MID, FACE + 0.04], [((1, 0, 0), 1.0), ((0, 1, 0), 1.0), (FRONT, 0.08)], math.pi * (0.25 - 0.2025) * 0.08, "the bezel")]
GLASS = [rod([0, MID, FACE + 0.075], FRONT, 0.01, 0.9, "the glass")]
MARKS = [bar(30 * h, 0.34, 0.42, 0.04 if h % 3 == 0 else 0.02, FACE + 0.025, 0.01, "the mark at %d" % (h or 12)) for h in range(12)]
MINUTE = 6 * (8 + 37 / 60)
HANDS = {"hour": (30 * (10 + (8 + 37 / 60) / 60), 0.26, 0.04), "minute": (MINUTE, 0.38, 0.025), "second": (222, 0.4, 0.01)}
FIXED = {"case": CASE, "balls": BALLS, "dial": DIAL, "bezel": BEZEL, "glass": GLASS, "marks": MARKS}


def found(work):
    return work.once("found", lambda: {k: match(work.standing(), w, 0.06) for k, w in FIXED.items()})


def hands(work):
    """Each hand as the thin bar in front of the dial whose length and width are its own: (piece, angle, error at the
    axis, error of its measures)."""
    def find():
        used = {id(p) for f in found(work).values() for _, p in f if p is not None}
        free = [p for p in work.standing() if id(p) not in used and p.center[2] > FACE and p.size[2] <= 0.02
                and math.hypot(p.middle[0], p.middle[1] - MID) < 0.35]
        out = {}
        for name, (_, length, width) in HANDS.items():
            best = None
            for p in free:
                dx, dy = p.middle[0], p.middle[1] - MID
                far = max(p.points, key=lambda q: math.hypot(q[0], q[1] - MID))
                if math.hypot(dx, dy) < 1e-4:
                    dx, dy = far[0], far[1] - MID
                angle = math.degrees(math.atan2(dx, dy)) % 360
                along, across = spoke(angle)
                (a0, a1), (b0, b1) = p.reach(along), p.reach(across)
                base = MID * along[1]
                shape = max(abs(a1 - a0 - length), abs(b1 - b0 - width))
                if best is None or shape < best[3]:
                    best = (p, angle, abs(a0 - base), shape)
            out[name] = best if best and best[3] < 0.03 else None
        return out
    return work.once("hands", find)


def parts(names, tol=0.003, zero=0.05):
    def fn(work):
        f = [x for n in names for x in found(work)[n]]
        return graded(f, [w for n in names for w in FIXED[n]], tol, zero)
    return fn


case = parts(["case", "balls"])
face = parts(["dial", "bezel", "glass"])
marks = parts(["marks"])


def hand_shapes(work):
    h = hands(work)
    credit = mean(0.0 if b is None else near(max(b[2], b[3]), 0.002, 0.03) for b in h.values())
    return credit, "; ".join("%s hand: %s" % (n, "not found" if b is None else "measures off by %.3f, %.3f from the axis" % (b[3], b[2]))
                             for n, b in h.items())


def time_shown(work):
    credits, said = [], []
    for n, (want, _, _) in HANDS.items():
        b = hands(work)[n]
        if b is None:
            credits.append(0.0)
            said.append("no %s hand" % n)
            continue
        off = abs((b[1] - want + 180) % 360 - 180)
        credits.append(near(off, 0.1, 10))
        said.append("%s hand at %.2f, wanted %.2f degrees" % (n, b[1], want))
    return mean(credits), "; ".join(said)


def layers(work):
    """From the dial outwards: marks, hour, minute, second hand, glass; nothing touching the next."""
    h = hands(work)
    glass = found(work)["glass"][0][1]
    if None in h.values() or glass is None:
        return 0.0, "a hand or the glass is missing"
    row = [("the marks", FACE + 0.03, FACE + 0.03)] + [(n, p.min[2], p.max[2]) for n, p in ((n, h[n][0]) for n in HANDS)]
    row.append(("the glass", glass.min[2], glass.max[2]))
    gaps = [b[1] - a[2] for a, b in zip(row, row[1:])]
    # The hour hand may lie on the marks' level exactly; the rest must be clear of each other.
    good = [gaps[0] >= -1e-4] + [g > 1e-5 for g in gaps[1:]]
    thick = [0.004 - 1e-4 <= b[2] - b[1] <= 0.01 + 1e-4 for b in row[1:4]]
    return mean(map(float, good + thick)), "gaps from the marks outwards: %s" % ", ".join("%.4f" % g for g in gaps)


def look_of(work, names, **want):
    pieces = [p for n in names for _, p in found(work)[n]] if names else []
    return [0.0 if p is None else looks(p, **want) for p in pieces]


def looks_metal(work):
    c = look_of(work, ["balls", "bezel"], color="#b08d57", metallic=(0.95, 1), roughness=(0, 0.35))
    return mean(c), "%d of 5 brass parts look as asked" % sum(x > 0.999 for x in c)


def looks_glass(work):
    c = look_of(work, ["glass"], color="#ffffff", transmission=(0.95, 1), roughness=(0, 0.05))
    return mean(c), "the glass has %d%% of its look" % round(100 * mean(c))


def looks_rest(work):
    c = look_of(work, ["case"], color="#6b4226", metallic=(0, 0.05), roughness=(0.3, 0.7))
    c += look_of(work, ["dial"], color="#f2efe6", metallic=(0, 0.05), roughness=(0.4, 1))
    c += [mean(look_of(work, ["marks"], color="#141414", metallic=(0, 0.05)))]
    for n, color in (("hour", "#141414"), ("minute", "#141414"), ("second", "#c0201c")):
        b = hands(work)[n]
        c.append(0.0 if b is None else looks(b[0], color=color, metallic=(0, 0.05)))
    return mean(c), "case, dial, marks, hour, minute, second: %s" % ", ".join("%d%%" % round(100 * x) for x in c)


def tidy(work):
    f = [x for v in found(work).values() for x in v] + [(0, b[0] if b else None) for b in hands(work).values()]
    return nothing_else(work, f, 6)
