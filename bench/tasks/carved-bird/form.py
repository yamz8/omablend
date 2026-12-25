"""The bird of carved-bird, as a function of a point (Y up, facing +X) that is below 0 inside it: what the pictures
are drawn from, what the reference is a mesh of and what an answer is held against."""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import solid  # noqa: E402

# The parts are placed in rough units first; SIZE makes the whole 1.5 high.
SIZE = 1.004941
BODY = solid.frame((-0.04, 0.84, 0.0), turn_z=16)
TAIL = solid.frame((-0.63, 0.86, -0.03), turn_y=6, turn_z=-34, turn_x=8)
CREST = solid.frame((0.34, 1.38, -0.02), turn_y=-35, turn_z=-28)
FOLDED = solid.frame((-0.12, 0.88, 0.215), turn_y=5, turn_z=9, turn_x=-12)
OPEN = solid.frame((-0.16, 1.03, -0.4), turn_y=14, turn_z=6, turn_x=32)


def bird(p, wing=True):
    d = solid.ball(BODY(p), (0, 0, 0), (0.47, 0.25, 0.24))
    d = solid.join(d, solid.ball(p, (0.2, 0.9, 0.01), (0.24, 0.25, 0.22)), 0.12)
    d = solid.join(d, solid.capsule(p, (0.26, 1.0, 0.02), (0.38, 1.24, 0.05), 0.16, 0.15), 0.1)
    d = solid.join(d, solid.ball(p, (0.41, 1.26, 0.07), (0.18, 0.165, 0.165)), 0.05)
    d = solid.join(d, solid.capsule(p, (0.52, 1.25, 0.16), (0.7, 1.17, 0.31), 0.065, 0.014), 0.05)
    d = solid.join(d, solid.ball(CREST(p), (0, 0, 0), (0.17, 0.09, 0.045)), 0.05)
    d = solid.join(d, solid.ball(TAIL(p), (0, 0, 0), (0.3, 0.05, 0.13)), 0.1)
    d = solid.join(d, solid.ball(TAIL(p), (-0.17, 0.0, 0.0), (0.14, 0.045, 0.17)), 0.06)
    d = solid.join(d, solid.ball(FOLDED(p), (0, 0, 0), (0.36, 0.17, 0.055)), 0.03)
    if wing:
        d = solid.join(d, solid.ball(OPEN(p), (0, 0, 0), (0.27, 0.05, 0.27)), 0.06)
    stem = solid.join(solid.capsule(p, (0.0, 0.1, 0.0), (0.09, 0.34, 0.03), 0.06, 0.045),
                      solid.capsule(p, (0.09, 0.34, 0.03), (0.0, 0.66, 0.0), 0.045, 0.06), 0.04)
    foot = solid.cut(solid.ball(p, (0, 0.02, 0), (0.33, 0.1, 0.26)), -p[1], 0.02)
    return solid.join(solid.join(d, stem, 0.08), foot, 0.05)


def form(p, wing=True):
    return SIZE * bird((p[0] / SIZE, p[1] / SIZE, p[2] / SIZE), wing)


def mesh(cell, f=form):
    """Its surface as a closed mesh, or that of a form like it."""
    v, f = solid.mesh(f, (-1.05, -2.5 * cell, -0.8), (0.9, 1.6, 0.5), cell)
    return [[x, max(0.0, y), z] for x, y, z in v], f
