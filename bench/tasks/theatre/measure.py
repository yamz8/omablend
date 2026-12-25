import math

from grading import UP, block, graded, item, looks, match, mean, near, nothing_else, rod

ROWS = range(1, 15)


def radius(r):
    return 4.0 + 0.9 * (r - 1)


def level(r):
    return 0.3 * (r - 1)


def ways(angle):
    """At an angle from the centre line towards +X: the way out from the stage, and the way across."""
    a = math.radians(angle)
    return (math.sin(a), 0, math.cos(a)), (math.cos(a), 0, -math.sin(a))


def places(r):
    n = 12 + 2 * (r - 1)
    return [a for a in (-70 + 140 * i / (n - 1) for i in range(n)) if abs(a) >= 5]


def seat(r, angle):
    out, across = ways(angle)
    m, y = radius(r), level(r)
    name = "row %d at %.1f degrees" % (r, angle)
    return (block([out[0] * m, y + 0.225, out[2] * m], (0.5, 0.45, 0.5), (across, UP, out), "the seat of " + name),
            block([out[0] * (m + 0.21), y + 0.7, out[2] * (m + 0.21)], (0.5, 0.5, 0.08), (across, UP, out), "the back of " + name))


WANTS = [(r, seat(r, a)) for r in ROWS for a in places(r)]
SEATS, BACKS = [s for _, (s, _) in WANTS], [b for _, (_, b) in WANTS]
STAGE = [rod([0, 0.2, 0], UP, 0.4, 6.0, "the stage")]


def tier(r):
    a, b = radius(r) - 0.45, radius(r) + 0.45
    half = math.radians(75)
    area = half * (b * b - a * a)
    middle = 2 * math.sin(half) * (b ** 3 - a ** 3) / (3 * area)
    near_z = a * math.cos(half)
    return item([0, level(r) / 2, middle], [((1, 0, 0), 2 * b * math.sin(half)), (UP, level(r)), ((0, 0, 1), b - near_z)],
                area * level(r), "the tier of row %d" % r)


TIERS = [tier(r) for r in ROWS if r > 1]


def found(work):
    def find():
        pieces = work.standing()
        return {"seats": match(pieces, SEATS, 0.15), "backs": match(pieces, BACKS, 0.15),
                "tiers": match(pieces, TIERS, 0.3), "stage": match(pieces, STAGE, 0.3)}
    return work.once("found", find)


def seats(work):
    return graded(found(work)["seats"], SEATS, 0.005, 0.1)


def backs(work):
    return graded(found(work)["backs"], BACKS, 0.005, 0.1)


def tiers(work):
    return graded(found(work)["tiers"], TIERS, 0.02, 0.2)


def stage(work):
    return graded(found(work)["stage"], STAGE, 0.02, 0.2)


def count(work):
    """How many seats there are at all, wherever they stand: blocks and boards of a seat's bulk."""
    n, m = len(of_bulk(work, 0.1125, 0.002)), len(of_bulk(work, 0.02, 0.0005))
    want = len(SEATS)
    return mean(near(abs(k - want), 0.5, 60) for k in (n, m)), "%d seats and %d backs, wanted %d of each" % (n, m, want)


def of_bulk(work, volume, slack):
    return [p for p in work.standing() if p.volume and abs(p.volume - volume) < slack]


def aisle(work):
    """Nothing stands in the aisle: no seat's middle is within 5 degrees of the centre line."""
    there = min(1.0, len(of_bulk(work, 0.1125, 0.002)) / len(SEATS))
    inside = [p for p in of_bulk(work, 0.1125, 0.002) if p.center[2] > 0 and abs(math.degrees(math.atan2(p.middle[0], p.middle[2]))) < 4.99]
    return there * max(0.0, 1 - len(inside) / 5), "%d seats stand in the aisle" % len(inside)


def colours(work):
    """Each seat and back against the row it is nearest to, whichever way it is turned."""
    credits = []
    for p in of_bulk(work, 0.1125, 0.002) + of_bulk(work, 0.02, 0.0005):
        # A back stands 0.21 behind its seat's circle.
        far = math.hypot(p.middle[0], p.middle[2]) - (0.21 if p.volume < 0.05 else 0)
        credits.append(looks(p, color="#1c2f5c" if round((far - 4) / 0.9) % 2 else "#8c1c1c"))
    return mean(credits) * min(1.0, len(credits) / (2 * len(SEATS))), "%d of %d seats and backs have their row's colour" % (
        sum(c > 0.999 for c in credits), len(credits))


def view(work):
    c = work.scene.camera()
    if c is None:
        return 0.0, "no camera"
    eye = (0, level(14) + 1.6, radius(14))
    aim = [t - p for t, p in zip((0, 0.4, 0), c["position"])]
    n = math.sqrt(sum(a * a for a in aim)) or 1
    cosine = -sum(a / n * b for a, b in zip(aim, c["back"]))
    off = math.degrees(math.acos(max(-1, min(1, cosine))))
    away = math.dist(c["position"], eye)
    level_ = abs(c["right"][1])
    return (near(away, 0.01, 2) + near(off, 0.2, 15) + near(level_, 0.005, 0.2)) / 3, \
        "the camera is %.2f from where it should be and looks %.1f degrees past the stage's middle" % (away, off)


def tidy(work):
    return nothing_else(work, [x for v in found(work).values() for x in v], 40)
