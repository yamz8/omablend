"""The post's colours are read off its four sides as pictures, so whatever made them, formulas, nodes, painted points
or a picture, is judged alike. Stains and wear have no one right place: their share, size and bounds are judged."""

import math

import surfaces
from grading import graded, match, mean, near, block

PIXELS, ACROSS, MIDDLE = 320, 3.2, 1.5
STEP = ACROSS / PIXELS
POST = block([0, 1.5, 0], (1, 3, 1), name="the post")
SIDES = ([0, 0, 1], [1, 0, 0], [0, 0, -1], [-1, 0, 0])


def rgb(code):
    return tuple(int(code[i:i + 2], 16) / 255 for i in (1, 3, 5))


PLAIN, MOSS, STAIN, BAND, WORN = map(rgb, ("#c9b79c", "#4a6b2f", "#3b3b3b", "#a02020", "#efe8d8"))


def apart(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def sides(work):
    """Each side as rows from the floor up, each the post's own pixels from edge to edge."""
    def look():
        asked = [{"from": s, "up": [0, 1, 0], "at": [0, MIDDLE, 0], "across": ACROSS, "pixels": PIXELS} for s in SIDES]
        made = []
        for rows in surfaces.views(work, asked):
            left, low = round(PIXELS / 2 - 0.5 / STEP), round(PIXELS / 2 - 1.5 / STEP)
            wide, high = round(1 / STEP), round(3 / STEP)
            made.append([row[left:left + wide] for row in rows[low:low + high]][::-1])
        return made
    return work.once("sides", look)


def rows(side, low, high):
    """Its rows between two heights, a pixel's width within them."""
    return side[math.ceil(low / STEP) + 1:math.floor(high / STEP) - 1]


def inner(row):
    """A row without what may be worn."""
    off = round(0.13 / STEP)
    return [p for p in row[off:-off]]


def share(cells, color, tol=0.06):
    return sum(p is not None and apart(p, color) <= tol for p in cells) / max(1, len(cells))


def post(work):
    return graded(match(work.standing(), [POST], 0.3), [POST], 0.005, 0.2)


def plain(work):
    """Where only the plain colour belongs, the gaps between the other things among them."""
    got = [share([p for row in rows(s, a, b) for p in inner(row)], PLAIN) for s in sides(work) for a, b in ((1.05, 1.58), (2.12, 2.28), (2.52, 2.87))]
    return mean([near(1 - g, 0.01, 0.4) for g in got]), "%.0f%% of what should be plain is" % (100 * mean(got))


def lightness(c):
    return tuple(x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c)


def moss(work):
    """Even by the numbers of the colour or by its light: programs mix either way, and both are right."""
    said, got = [], []
    for s in sides(work):
        for h in (0.15, 0.3, 0.45, 0.6, 0.75, 0.9):
            cells = [p for p in inner(s[int(h / STEP)]) if p is not None]
            if not cells:
                got.append(0.0)
                continue
            have = [sorted(p[k] for p in cells)[len(cells) // 2] for k in range(3)]
            one = [a + (b - a) * h for a, b in zip(MOSS, PLAIN)]
            light = [a + (b - a) * h for a, b in zip(lightness(MOSS), lightness(PLAIN))]
            other = [12.92 * x if x <= 0.0031308 else 1.055 * x ** (1 / 2.4) - 0.055 for x in light]
            off = max(max(0.0, min(a, b) - x, x - max(a, b)) for a, b, x in zip(one, other, have))
            said.append(off)
            got.append(near(off, 0.03, 0.2))
    return mean(got), "its colour is up to %.2f from an even change" % max(said, default=1)


def spots(mask):
    """The sizes of the patches in rows of true and false, in pixels."""
    seen, sizes = set(), []
    for y, row in enumerate(mask):
        for x, here in enumerate(row):
            if not here or (y, x) in seen:
                continue
            open_, size = [(y, x)], 0
            seen.add((y, x))
            while open_:
                b, a = open_.pop()
                size += 1
                for c, d in ((b + 1, a), (b - 1, a), (b, a + 1), (b, a - 1)):
                    if 0 <= c < len(mask) and 0 <= d < len(mask[c]) and mask[c][d] and (c, d) not in seen:
                        seen.add((c, d))
                        open_.append((c, d))
            sizes.append(size)
    return sizes


def dark(side, low, high):
    return [[p is not None and apart(p, STAIN) <= 0.12 for p in inner(row)] for row in rows(side, low, high)]


def stains(work):
    """Their share on each side, and none elsewhere."""
    all_, got, outside = [], [], []
    for s in sides(work):
        mask = dark(s, 1.6, 2.1)
        part = sum(map(sum, mask)) / max(1, sum(map(len, mask)))
        all_.append(part)
        got.append(near(max(0.0, 0.08 - part, part - 0.55), 0.01, 0.15))
        # The moss is as dark as a stain in no place.
        outside.append(share([p for a, b in ((0.13, 1.58), (2.12, 2.87)) for row in rows(s, a, b) for p in inner(row)], STAIN, 0.12))
    whole = mean(all_)
    inside = near(max(0.0, 0.2 - whole, whole - 0.4), 0.01, 0.15)
    return (0.6 * inside + 0.4 * mean(got)) * near(max(outside), 0.005, 0.1), \
        "they cover %.0f%% of their belt (%s on the sides) and %.1f%% of what is outside it" % (
            100 * whole, ", ".join("%.0f%%" % (100 * a) for a in all_), 100 * max(outside))


def irregular(work):
    """Separate spots of different sizes and ragged shapes, another lot on every side."""
    masks = [dark(s, 1.6, 2.1) for s in sides(work)]
    sizes = [n * STEP * STEP for m in masks for n in spots(m) if n >= 6]
    if not sizes:
        return 0.0, "no stains"
    largest, middle = max(sizes), sorted(sizes)[len(sizes) // 2]
    alike = 0.0
    for i in range(4):
        for j in range(i):
            a, b = ([c for row in m for c in row] for m in (masks[i], masks[j]))
            both, either = sum(x and y for x, y in zip(a, b)), sum(x or y for x, y in zip(a, b))
            alike = max(alike, both / either if either else 0.0)
    return mean([min(1.0, len(sizes) / 10), near(max(0.0, 2.5 - largest / middle), 0.01, 1.5), near(max(0.0, alike - 0.5), 0.01, 0.4)]), \
        "%d spots, the largest %.1f times the middle one; two sides share up to %.0f%%" % (len(sizes), largest / middle, 100 * alike)


def band(work):
    """Its colour all over, and sharp and level borders: none of it a centimetre and a half outside."""
    there = [share([p for row in rows(s, 2.3, 2.5) for p in inner(row)], BAND) for s in sides(work)]
    past = [share([p for a, b in ((2.26, 2.3), (2.5, 2.54)) for row in rows(s, a, b) for p in inner(row)], PLAIN) for s in sides(work)]
    return mean([near(1 - t, 0.01, 0.4) for t in there]) * mean([near(1 - p, 0.02, 0.6) for p in past]), \
        "%.0f%% of it is painted, and %.0f%% of what lies just past its borders is plain" % (100 * mean(there), 100 * mean(past))


def strips(work):
    """For each of the eight sides of edges, how far in the wear reaches at each height."""
    def look():
        made = []
        for s in sides(work):
            for turn in (1, -1):
                made.append([next((i for i, p in enumerate(row[::turn]) if p is None or apart(p, WORN) > 0.09), len(row)) * STEP
                             for row in rows(s, 0.13, 2.87)])
        return made
    return work.once("strips", look)


def worn(work):
    """Along every edge at every height, as wide as asked on average."""
    wide = [mean(s) for s in strips(work)]
    there = [sum(w > 0 for w in s) / len(s) for s in strips(work)]
    return mean([near(1 - t, 0.08, 0.7) * near(max(0.0, 0.02 - w, w - 0.08), 0.002, 0.06) for t, w in zip(there, wide)]), \
        "its strips are %s wide, and there is some at %.0f%% of the heights" % (", ".join("%.3f" % w for w in wide), 100 * mean(there))


def ragged(work):
    """Of no one width, and never far from the edge, where nothing of its colour belongs."""
    uneven = [math.sqrt(mean([(w - mean(s)) ** 2 for w in s])) for s in strips(work)]
    far = [share([p for row in rows(s, 0.13, 2.87) for p in inner(row)], WORN, 0.05) for s in sides(work)]
    return mean([min(1.0, u / 0.006) for u in uneven]) * near(max(far), 0.003, 0.1), \
        "its width varies by %.3f on average, and %.1f%% of what is farther than 0.13 from an edge has its colour" % (mean(uneven), 100 * max(far))
