"""The bird is a function of a point (form.py), so an answer is held against the form itself: by the space both fill,
by their outlines, and by how the answer's own surface lies to it. How the answer was made leaves no trace here."""

import importlib.util
import json
import math
import os

import geometry
from grading import mean, near

spec = importlib.util.spec_from_file_location("carved_bird_form", os.path.join(os.path.dirname(os.path.abspath(__file__)), "form.py"))
bird = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bird)

BOX = ((-1.0, 0.0, -0.75), (0.85, 1.55, 0.45))
PARTS = {"head": ((0.18, 1.08, -0.2), (0.8, 1.55, 0.42)), "tail": ((-1.0, 0.75, -0.3), (-0.5, 1.2, 0.25)),
         "wing": ((-0.5, 0.88, -0.75), (0.2, 1.3, -0.24)), "leg": ((-0.4, 0.0, -0.32), (0.4, 0.56, 0.32))}
PICTURED = [(0, 0, 1), (1, 0, 0), (0, 1, 0)]
OTHERS = [(-1, 0.25, 1), (0.4, -0.6, -1), (1, 1.4, -0.7)]
FINE = 0.012


def grid(box, cell):
    """Points through a box, off any round place a mesh may have its faces at."""
    n = [max(1, int(round((b - a) / cell))) for a, b in zip(*box)]
    return [tuple(a + (b - a) * (i + 0.5 + 0.13 * math.sin(7.1 * i + k)) / m for k, (a, b, i, m) in enumerate(zip(*box, ijk, n)))
            for ijk in ((i, j, l) for i in range(n[0]) for j in range(n[1]) for l in range(n[2]))]


def solid(work):
    return work.once("solid", work.scene.solid)


def shared(work, box, cell):
    """The space both fill over the space either does, within a box."""
    whole = solid(work)
    both = either = 0
    for p in grid(box, cell):
        a, b = bird.form(p) < 0, whole.inside(p)
        both += a and b
        either += a or b
    return both / either if either else 0.0


def part(work, name):
    s = work.once(name, lambda: shared(work, PARTS[name], 0.025))
    return max(0.0, min(1.0, (s - 0.1) / 0.8)), "%.1f%% of the space there is shared" % (100 * s)


def whole(work):
    if not solid(work).pieces:
        return 0.0, "no closed solid in the scene"
    s = work.once("whole", lambda: shared(work, BOX, 0.04))
    return max(0.0, min(1.0, (s - 0.35) / 0.62)), "%.1f%% of the space either fills is filled by both" % (100 * s)


def head(work):
    return part(work, "head")


def tail(work):
    return part(work, "tail")


def wing(work):
    return part(work, "wing")


def leg(work):
    return part(work, "leg")


# --- Outlines ----------------------------------------------------------------------

def outline(triangles, back):
    """The (row, column) squares of a fine grid whose middles triangles cover, seen from a side. The grid is a little
    off the origin, so that no middle lies on an edge at a round place, where rounding would decide."""
    n = math.sqrt(sum(c * c for c in back))
    b = [c / n for c in back]
    up = (0, 1, 0) if abs(b[1]) < 0.999 else (0, 0, -1)
    r = geometry.cross(up, b)
    n = math.sqrt(geometry.dot(r, r))
    r = [c / n for c in r]
    u = geometry.cross(b, r)
    out = set()
    for t in triangles:
        flat = [(geometry.dot(p, r) / FINE + 0.1373, geometry.dot(p, u) / FINE + 0.2719) for p in t]
        lo, hi = math.ceil(min(q[1] for q in flat) - 0.5), math.floor(max(q[1] for q in flat) - 0.5)
        for row in range(lo, hi + 1):
            y, at = row + 0.5, []
            for (x0, y0), (x1, y1) in zip(flat, flat[1:] + flat[:1]):
                if (y0 <= y) != (y1 <= y):
                    at.append(x0 + (y - y0) * (x1 - x0) / (y1 - y0))
            if at:
                out.update((row, c) for c in range(math.ceil(min(at) - 0.5), math.floor(max(at) - 0.5) + 1))
    return out


def own(work):
    """The answer's triangles in the world."""
    return work.once("own", lambda: [t for p in solid(work).pieces for t in p.triangles])


def real(work):
    """The bird's own triangles, from a mesh of the form that make_graded.py leaves beside it: making it takes a while."""
    def find():
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "bird.json")) as file:
            v, f = json.load(file)
        return [t for q in f for t in ((v[q[0]], v[q[1]], v[q[2]]), (v[q[0]], v[q[2]], v[q[3]]))]
    return work.once("real", find)


def outlines(work, sides):
    if not solid(work).pieces:
        return 0.0, "no closed solid in the scene"
    same = []
    for back in sides:
        a, b = outline(real(work), back), outline(own(work), back)
        same.append(len(a & b) / len(a | b))
    return mean(max(0.0, min(1.0, (s - 0.5) / 0.47)) for s in same), "the outlines share %s" % ", ".join("%.1f%%" % (100 * s) for s in same)


def pictured(work):
    return outlines(work, PICTURED)


def others(work):
    return outlines(work, OTHERS)


# --- The surface --------------------------------------------------------------------

def surface(work):
    """How far the answer's surface is from the bird's, and by how much it faces another way, by its area. Only what
    can be seen counts: pieces may go into one another."""
    def find():
        triangles = own(work)
        sizes, total = [], 0.0
        for t in triangles:
            n = geometry.cross(geometry.sub(t[1], t[0]), geometry.sub(t[2], t[0]))
            sizes.append((math.sqrt(geometry.dot(n, n)), n))
            total += sizes[-1][0]
        off, turned, seen, n_points, carried = 0.0, 0.0, 0, 5000, 0.5
        pieces = solid(work).pieces
        k = 0
        for t, (size, n) in zip(triangles, sizes):
            carried += size / total * n_points
            while carried >= 1:
                carried -= 1
                k += 1
                a, b = math.modf(k * 0.754877666)[0], math.modf(k * 0.569840291)[0]
                if a + b > 1:
                    a, b = 1 - a, 1 - b
                p = [t[0][i] + a * (t[1][i] - t[0][i]) + b * (t[2][i] - t[0][i]) for i in range(3)]
                out = [p[i] + 0.004 * n[i] / size for i in range(3)]
                back = [p[i] - 0.004 * n[i] / size for i in range(3)]
                if len(pieces) > 1 and solid(work).inside(out) and solid(work).inside(back):
                    continue
                g = bird.solid.gradient(bird.form, p)
                steep = math.sqrt(geometry.dot(g, g)) or 1.0
                seen += 1
                off += min(0.3, abs(bird.form(p)) / max(steep, 0.3))
                # Either side of a face may be its front, so the way out is where the solid isn't.
                sign = -1 if solid(work).inside(out) else 1
                turned += math.degrees(math.acos(max(-1.0, min(1.0, sign * geometry.dot(g, n) / steep / size))))
        return (off / seen, turned / seen) if seen else (1.0, 180.0)
    return work.once("surface", find)


def close(work):
    if not solid(work).pieces:
        return 0.0, "no closed solid in the scene"
    off, _ = surface(work)
    # A small thing on the surface is close to it all over: how much of the bird is there counts too.
    return near(off, 0.004, 0.1) * min(1.0, whole(work)[0] * 2), "the surface is %.4f from the bird's in the mean" % off


def facing(work):
    if not solid(work).pieces:
        return 0.0, "no closed solid in the scene"
    _, turned = surface(work)
    return near(turned, 6, 60) * min(1.0, whole(work)[0] * 2), "it faces %.1f degrees another way in the mean" % turned


def tidy(work):
    away = [p for p in work.standing() if any(p.min[k] < BOX[0][k] - 0.25 or p.max[k] > BOX[1][k] + 0.25 for k in range(3))]
    loose = [p for p in work.standing() if not p.shape.closed]
    n = len(away) + len(loose)
    return whole(work)[0] / (1 + n), "%d other things" % n
