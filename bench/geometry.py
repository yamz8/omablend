"""Solid geometry of an exported scene, for the benchmark's shape checks.

`omablend export scene.obj` writes every mesh object as a group, with its
modifiers and transform applied and its faces as the polygons they are. This
module reads that file, splits each group into its connected pieces (welding
vertices that sit on the same spot, so a seam written twice still joins),
keeps the pieces that are closed (every edge shared by an even number of
faces), and answers whether a point is inside the solid they make together.

A point is inside when it is inside any one closed piece, so a shape built
from several overlapping pieces reads as their union, as it looks. Inside one
piece is the parity of crossings along a ray, cast along X, Y and Z and
decided by two of the three, from a point nudged off round numbers so a ray
seldom runs along an edge. Faces are ear-clipped into triangles as the app
does (src/meshes.cpp), so a concave polygon is read as it is drawn.

Open pieces (a floor plane, a surface with a hole in it) have no inside and
are left out; `Solid.open_pieces` counts them so a check can say so.

Standard library only.
"""

import math

# The nudge keeps sample points off the round coordinates that box faces and
# grid lines sit on; it is far below any tolerance a check uses.
NUDGE = (1.13e-6, 1.71e-6, 1.37e-6)
WELD = 1e-5
CELL = 0.05


def parse_obj(path):
    """Each "o" group as (name, vertices, faces), faces 0-based into the group's own vertex list."""
    positions, groups = [], []
    with open(path) as f:
        for line in f:
            if line.startswith("o "):
                groups.append({"name": line[2:].strip(), "faces": []})
            elif line.startswith("v "):
                positions.append([float(x) for x in line.split()[1:4]])
            elif line.startswith("f ") and groups:
                groups[-1]["faces"].append([int(tok.split("/")[0]) - 1 for tok in line.split()[1:]])
    out = []
    for g in groups:
        used = sorted({v for face in g["faces"] for v in face})
        local = {v: i for i, v in enumerate(used)}
        out.append((g["name"], [positions[v] for v in used], [[local[v] for v in face] for face in g["faces"]]))
    return out


def sub(a, b):
    return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def newell(points):
    n = [0.0, 0.0, 0.0]
    for i, p in enumerate(points):
        q = points[(i + 1) % len(points)]
        n[0] += (p[1] - q[1]) * (p[2] + q[2])
        n[1] += (p[2] - q[2]) * (p[0] + q[0])
        n[2] += (p[0] - q[0]) * (p[1] + q[1])
    return n


def ear_clip(points):
    """Triangles (as corner numbers) of one planar polygon, concave or not."""
    n = len(points)
    if n < 3:
        return []
    if n == 3:
        return [(0, 1, 2)]
    normal = newell(points)
    # Project onto the plane's two axes that keep the most of it.
    k = max(range(3), key=lambda i: abs(normal[i]))
    u, v = [(1, 2), (2, 0), (0, 1)][k]
    flat = [(p[u], p[v]) for p in points]
    sign = 1 if normal[k] >= 0 else -1

    def area2(a, b, c):
        return ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * sign

    def inside_tri(p, a, b, c):
        return area2(a, b, p) >= 0 and area2(b, c, p) >= 0 and area2(c, a, p) >= 0

    left = list(range(n))
    out = []
    guard = 0
    while len(left) > 3 and guard < n * n:
        guard += 1
        clipped = False
        for i in range(len(left)):
            a, b, c = left[i - 1], left[i], left[(i + 1) % len(left)]
            if area2(flat[a], flat[b], flat[c]) <= 1e-14:
                continue
            if any(inside_tri(flat[j], flat[a], flat[b], flat[c]) for j in left if j not in (a, b, c)):
                continue
            out.append((a, b, c))
            left.pop(i)
            clipped = True
            break
        if not clipped:
            break
    if len(left) > 3:
        # A polygon that folds on itself: fall back on a fan, as good as anything for it.
        out += [(left[0], left[i], left[i + 1]) for i in range(1, len(left) - 1)]
    else:
        out.append(tuple(left))
    return out


class Piece:
    """One connected, closed piece: its triangles and, per ray axis, a grid of which triangles cover each cell."""

    def __init__(self, triangles):
        self.triangles = triangles
        pts = [p for t in triangles for p in t]
        self.min = [min(p[k] for p in pts) for k in range(3)]
        self.max = [max(p[k] for p in pts) for k in range(3)]
        self.grids = {}
        # Cells about a fortieth of the piece across, so a large flat box costs no more than a small one.
        self.cell = max(CELL, max(self.max[k] - self.min[k] for k in range(3)) / 40)

    def grid(self, axis):
        if axis not in self.grids:
            u, v = [(1, 2), (2, 0), (0, 1)][axis]
            cells = {}
            for i, t in enumerate(self.triangles):
                lo_u, hi_u = min(p[u] for p in t), max(p[u] for p in t)
                lo_v, hi_v = min(p[v] for p in t), max(p[v] for p in t)
                for a in range(int(math.floor(lo_u / self.cell)), int(math.floor(hi_u / self.cell)) + 1):
                    for b in range(int(math.floor(lo_v / self.cell)), int(math.floor(hi_v / self.cell)) + 1):
                        cells.setdefault((a, b), []).append(i)
            self.grids[axis] = (u, v, cells)
        return self.grids[axis]

    def crossings(self, p, axis):
        """How many triangles a ray from p along +axis passes through."""
        u, v, cells = self.grid(axis)
        pu, pv = p[u], p[v]
        hits = 0
        for i in cells.get((int(math.floor(pu / self.cell)), int(math.floor(pv / self.cell))), ()):
            a, b, c = self.triangles[i]
            # Where (pu, pv) falls in the triangle's shadow on the u-v plane.
            d = (b[u] - a[u]) * (c[v] - a[v]) - (c[u] - a[u]) * (b[v] - a[v])
            if abs(d) < 1e-18:
                continue
            s = ((pu - a[u]) * (c[v] - a[v]) - (c[u] - a[u]) * (pv - a[v])) / d
            t = ((b[u] - a[u]) * (pv - a[v]) - (pu - a[u]) * (b[v] - a[v])) / d
            if s < 0 or t < 0 or s + t > 1:
                continue
            w = a[axis] + s * (b[axis] - a[axis]) + t * (c[axis] - a[axis])
            if w > p[axis]:
                hits += 1
        return hits

    def contains(self, p):
        if any(p[k] < self.min[k] or p[k] > self.max[k] for k in range(3)):
            return False
        votes = sum(self.crossings(p, axis) % 2 for axis in range(3))
        return votes >= 2


class Solid:
    """The union of the closed pieces of some mesh objects."""

    def __init__(self, groups):
        """groups: (name, vertices, faces) as parse_obj gives them."""
        self.pieces, self.open_pieces, self.names = [], 0, []
        for name, vertices, faces in groups:
            for triangles, closed in pieces_of(vertices, faces):
                if closed:
                    self.pieces.append(Piece(triangles))
                    self.names.append(name)
                else:
                    self.open_pieces += 1

    def inside(self, p):
        q = (p[0] + NUDGE[0], p[1] + NUDGE[1], p[2] + NUDGE[2])
        return any(piece.contains(q) for piece in self.pieces)

    def bounds(self):
        if not self.pieces:
            return None
        return ([min(p.min[k] for p in self.pieces) for k in range(3)],
                [max(p.max[k] for p in self.pieces) for k in range(3)])


def pieces_of(vertices, faces):
    """The connected pieces of one group: (triangles in world coordinates, closed?) each."""
    # Weld vertices on the same spot, so a seam or a mirror written twice still joins.
    key_of, weld = {}, []
    for p in vertices:
        key = tuple(int(round(c / WELD)) for c in p)
        weld.append(key_of.setdefault(key, len(key_of)))
    parent = list(range(len(key_of)))

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    welded = []
    for face in faces:
        w = []
        for v in face:
            if not w or weld[v] != w[-1]:
                w.append(weld[v])
        if len(w) > 1 and w[0] == w[-1]:
            w.pop()
        if len(w) < 3:
            continue
        welded.append((face, w))
        for x in w[1:]:
            a, b = find(w[0]), find(x)
            if a != b:
                parent[a] = b
    by_root = {}
    for face, w in welded:
        by_root.setdefault(find(w[0]), []).append((face, w))
    out = []
    for items in by_root.values():
        edges = {}
        triangles = []
        for face, w in items:
            for i in range(len(w)):
                e = (min(w[i], w[(i + 1) % len(w)]), max(w[i], w[(i + 1) % len(w)]))
                edges[e] = edges.get(e, 0) + 1
            pts = [vertices[v] for v in face]
            for a, b, c in ear_clip(pts):
                triangles.append((pts[a], pts[b], pts[c]))
        closed = all(n % 2 == 0 for n in edges.values())
        if triangles:
            out.append((triangles, closed))
    return out


# --- Sampling ----------------------------------------------------------------

def frange(lo, hi, n):
    if n <= 1 or hi == lo:
        return [lo]
    return [lo + (hi - lo) * i / (n - 1) for i in range(n)]


def ring_points(center, radii, heights, angles, turn=0.0):
    """Points round a vertical axis through center (x, z): each radius, height and angle (degrees from +X towards +Z)."""
    out = []
    for r in radii:
        for y in heights:
            for a in angles:
                t = math.radians(a + turn)
                out.append((center[0] + r * math.cos(t), y, center[1] + r * math.sin(t)))
    return out


def runs_round(solid, center, radius, y, samples=720):
    """The solid runs round a circle: a list of (start angle, length) in degrees, merged across 0."""
    flags = [solid.inside(p) for p in ring_points(center, [radius], [y], [360 * i / samples for i in range(samples)])]
    if all(flags):
        return [(0.0, 360.0)]
    if not any(flags):
        return []
    step = 360 / samples
    start = flags.index(False)
    runs, i, n = [], 0, len(flags)
    while i < n:
        j = (start + i) % n
        if flags[j]:
            k = i
            while k < n and flags[(start + k) % n]:
                k += 1
            runs.append(((j * step) % 360, (k - i) * step))
            i = k
        else:
            i += 1
    return runs
