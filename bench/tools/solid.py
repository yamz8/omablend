"""Rounded solids described by a function of a point, below 0 inside, and closed meshes made of them.

The references of the tasks that no primitive makes (carved-bird, step-climber) are written with these, so that
the scorer can ask the function itself what is inside and the mesh is only one of many good answers.
"""

import math


def ball(p, center, radii):
    """An ellipsoid square to the axes: about the distance to it (Quilez)."""
    x, y, z = ((a - b) / r for a, b, r in zip(p, center, radii))
    k = math.sqrt(x * x + y * y + z * z)
    if k < 1e-9:
        return -min(radii)
    g = math.sqrt((x / radii[0]) ** 2 + (y / radii[1]) ** 2 + (z / radii[2]) ** 2)
    return k * (k - 1) / g


def capsule(p, a, b, ra, rb=None):
    """A round bar between two points, its radius going evenly from one to the other."""
    rb = ra if rb is None else rb
    d, q = [j - i for i, j in zip(a, b)], [j - i for i, j in zip(a, p)]
    t = max(0.0, min(1.0, sum(i * j for i, j in zip(d, q)) / sum(i * i for i in d)))
    return math.sqrt(sum((j - t * i) ** 2 for i, j in zip(d, q))) - (ra + (rb - ra) * t)


def join(a, b, k):
    """Both together, their seam filled within k."""
    h = max(k - abs(a - b), 0.0) / k
    return min(a, b) - h * h * k / 4


def cut(a, b, k):
    """What is in both, the edge between them rounded within k."""
    return -join(-a, -b, k)


def frame(center, turn_y=0.0, turn_z=0.0, turn_x=0.0):
    """Takes a point into the space of something turned about its own X, then Z, then the upright, and then placed."""
    cy, sy, cz, sz, cx, sx = (f(math.radians(a)) for a in (turn_y, turn_z, turn_x) for f in (math.cos, math.sin))

    def into(p):
        x, y, z = p[0] - center[0], p[1] - center[1], p[2] - center[2]
        x, z = cy * x - sy * z, sy * x + cy * z
        x, y = cz * x + sz * y, -sz * x + cz * y
        return x, cx * y + sx * z, -sx * y + cx * z
    return into


def gradient(f, p, h=1e-4):
    x, y, z = p
    return ((f((x + h, y, z)) - f((x - h, y, z))) / (2 * h), (f((x, y + h, z)) - f((x, y - h, z))) / (2 * h),
            (f((x, y, z + h)) - f((x, y, z - h))) / (2 * h))


def settled(f, p, rounds=4, most=0.02):
    """A point near the surface, moved onto it."""
    for _ in range(rounds):
        d = f(p)
        g = gradient(f, p)
        n = sum(c * c for c in g)
        if abs(d) < 1e-6 or n < 1e-6:
            break
        step = max(-most, min(most, d / math.sqrt(n))) / math.sqrt(n)
        p = tuple(a - step * b for a, b in zip(p, g))
    return p


def mesh(f, lo, hi, cell, settle=True):
    """The surface of f within a box, as closed quads facing out (surface nets): one point in each cell it passes
    through, moved onto it, and a face across each edge of the grid it cuts."""
    n = [int(math.ceil((b - a) / cell)) + 1 for a, b in zip(lo, hi)]
    at = lambda i, j, k: (lo[0] + i * cell, lo[1] + j * cell, lo[2] + k * cell)
    value = [[[f(at(i, j, k)) for k in range(n[2])] for j in range(n[1])] for i in range(n[0])]
    corners = [(i, j, k) for i in (0, 1) for j in (0, 1) for k in (0, 1)]
    edges = [(a, b) for a in corners for b in corners if a < b and sum(abs(x - y) for x, y in zip(a, b)) == 1]
    points, of = [], {}
    for i in range(n[0] - 1):
        for j in range(n[1] - 1):
            for k in range(n[2] - 1):
                v = {c: value[i + c[0]][j + c[1]][k + c[2]] for c in corners}
                if (min(v.values()) < 0) == (max(v.values()) < 0):
                    continue
                cuts = []
                for a, b in edges:
                    if (v[a] < 0) != (v[b] < 0):
                        t = v[a] / (v[a] - v[b])
                        cuts.append([x + t * (y - x) for x, y in zip(a, b)])
                p = at(*(c + sum(q[m] for q in cuts) / len(cuts) for m, c in enumerate((i, j, k))))
                of[i, j, k] = len(points)
                points.append([round(c, 5) for c in (settled(f, p, most=cell / 3) if settle else p)])
    faces = []
    for (i, j, k) in of:
        here = value[i][j][k] < 0
        for axis in range(3):
            step = [int(axis == m) for m in range(3)]
            if (value[i + step[0]][j + step[1]][k + step[2]] < 0) == here:
                continue
            u, v = [(1, 2), (2, 0), (0, 1)][axis]
            ring = []
            for du, dv in ((-1, -1), (0, -1), (0, 0), (-1, 0)):
                c = [i, j, k]
                c[u] += du
                c[v] += dv
                ring.append(of[tuple(c)])
            faces.append(ring if here else ring[::-1])
    return points, faces
