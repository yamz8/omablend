"""The bird of carved-bird: its pictures, and answers right and wrong. make_graded.py writes them."""

import json
import math
import os
import sys

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(BENCH, "tasks", "carved-bird"))
import draw  # noqa: E402
import form  # noqa: E402
import solid  # noqa: E402
from model import Model, cylinder, sphere  # noqa: E402


def write_mesh(folder):
    """The bird as a mesh, for the scorer's outlines."""
    v, f = form.mesh(0.03)
    with open(os.path.join(folder, "bird.json"), "w") as out:
        json.dump([[[round(c, 5) for c in p] for p in v], f], out, separators=(",", ":"))
        out.write("\n")


VIEWS = {"side": (0, 0, 1), "head-on": (1, 0, 0), "above": (0, 1, 0), "corner": (1, 0.75, 1), "behind": (-1, 0.75, -1)}
CENTER, SCALE, SIZE = (0, 0.75, 0), 600, (1200, 1000)


def pictures(folder):
    v, f = form.mesh(0.0125)
    normals = [draw.unit(solid.gradient(form.form, p)) if p[1] > 1e-6 else (0, -1, 0) for p in v]
    triangles = [t for q in f for t in ((q[0], q[1], q[2]), (q[0], q[2], q[3]))]
    drawn = [([v[i] for i in t], [normals[i] for i in t], "#c4b296") for t in triangles]
    for name, back in VIEWS.items():
        view = dict(draw.looking(back), center=CENTER, scale=SCALE)
        # The light goes with the view, from over the left shoulder, so that every side shows its form.
        sun = [0.45 * b - 0.45 * r + 0.75 * u for b, r, u in zip(view["back"], view["right"], view["up"])]
        draw.draw(os.path.join(folder, name + ".png"), drawn, view, SIZE, sun, shadows=False, light=0.72)


def silhouettes(p):
    """Inside where the side, the head-on and the above pictures all show the bird."""
    return max(shadow(p[0], p[1], 2), shadow(p[2], p[1], 0), shadow(p[0], p[2], 1))


SHADOWS = {}


def shadow(a, b, axis):
    """About how far a point of a picture is outside the outline there, along the axis it is seen along."""
    key = (round(a, 4), round(b, 4), axis)
    if key not in SHADOWS:
        lo, hi = ((-1.0, 0.85), (0.0, 1.55), (-0.75, 0.45))[axis]
        n = 28
        SHADOWS[key] = min(form.form({0: (c, b, a), 1: (a, c, b), 2: (a, b, c)}[axis]) for c in
                           (lo + (hi - lo) * i / n for i in range(n + 1)))
    return SHADOWS[key]


def carved_bird(kind="reference"):
    m = Model()
    if kind == "blocks":
        # Balls and bars about where the parts are, as a hasty answer has them.
        for center, radii, turn in (((-0.02, 0.86, 0), (0.48, 0.26, 0.24), 18), ((0.4, 1.27, 0.06), (0.19, 0.18, 0.17), 0),
                                    ((-0.68, 0.9, 0), (0.25, 0.05, 0.14), -34), ((-0.16, 1.03, -0.4), (0.27, 0.05, 0.27), 0)):
            m.add("Ball", sphere(1, 24, 48), center, (0, 0, turn), "#b9a58c", radii)
        m.add("Leg", cylinder(0.05, 0.6), (0.03, 0.35, 0), color="#b9a58c")
        m.add("Foot", cylinder(0.3, 0.09), (0, 0.045, 0), color="#b9a58c")
        m.add("Beak", sphere(1, 12, 24), (0.6, 1.21, 0.22), (0, -42, 0), "#b9a58c", (0.14, 0.04, 0.04))
        return m
    if kind == "silhouettes":
        v, f = solid.mesh(silhouettes, (-1.05, -0.0625, -0.8), (0.9, 1.6, 0.5), 0.03, settle=False)
        shape = [[x, max(0.0, y), z] for x, y, z in v], f
    elif kind == "no-wing":
        shape = form.mesh(0.03, lambda p: form.form(p, wing=False))
    else:
        shape = form.mesh(0.025 if kind == "reference" else 0.03)
    v, f = shape
    if kind == "mirrored":
        shape = [[x, y, -z] for x, y, z in v], [q[::-1] for q in f]
    elif kind == "flat":
        # Cut out of a board: the side view's outline all through.
        v, f = solid.mesh(lambda p: max(shadow(p[0], p[1], 2), abs(p[2]) - 0.2), (-1.05, -0.0625, -0.8), (0.9, 1.6, 0.5), 0.03, settle=False)
        shape = [[x, max(0.0, y), z] for x, y, z in v], f
    m.add("Bird", shape, color="#b9a58c", scale=(0.85, 0.85, 0.85) if kind == "small" else (1, 1, 1),
          rotation=(0, 20, 0) if kind == "turned" else (0, 0, 0))
    return m
