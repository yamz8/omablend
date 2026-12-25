"""What the graded tasks' checks (tasks/<id>/measure.py) are written with.

A measure is a function of a `Work` (the finished scene in its neutral form, the start scene when there is
one, and the notes the agent left) and returns a credit from 0 to 1 and a sentence of what it measured.
Things are found by where they are, how large they are and which way they lie, never by a name, and how
wrong something is decides how much of the credit it loses (`near`), so a scene that is almost right and one
that is far off don't score alike.
"""

import importlib.util
import json
import math
import os

import neutral

UP, RIGHT, FRONT = (0, 1, 0), (1, 0, 0), (0, 0, 1)


def near(error, tol, zero):
    """1 up to tol, 0 from zero on, and in between evenly by how many times too large the error is."""
    if error <= tol:
        return 1.0
    if error >= zero:
        return 0.0
    return math.log(zero / error) / math.log(zero / tol)


def mean(values):
    values = list(values)
    return sum(values) / len(values) if values else 0.0


def item(center, dims, volume=None, name=""):
    """A thing expected: its middle, its extent along each of some directions, and its volume if that is judged."""
    return {"center": center, "dims": dims, "volume": volume, "name": name}


def block(center, size, axes=(RIGHT, UP, FRONT), name=""):
    return item(center, list(zip(axes, size)), size[0] * size[1] * size[2], name)


def rod(center, axis, length, across, name=""):
    """A round bar: judged by its length and by how thick it is across two directions square to it."""
    a = unit(axis)
    b = unit(cross(a, UP if abs(a[1]) < 0.9 else RIGHT))
    return item(center, [(a, length), (b, across), (cross(a, b), across)], math.pi * across * across / 4 * length, name)


def moved(piece, by=(0, 0, 0)):
    """A piece of the start scene as a thing expected, a way off from where it was."""
    return item([c + d for c, d in zip(piece.middle, by)], list(zip((RIGHT, UP, FRONT), piece.size)), piece.volume, piece.label())


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def misfit(piece, want):
    """How far a piece is from being the thing wanted: the worst of its place, its measures and its bulk, in units."""
    worst = math.dist(piece.middle, want["center"])
    least = min(d for _, d in want["dims"])
    for axis, length in want["dims"]:
        lo, hi = piece.reach(axis)
        worst = max(worst, abs(hi - lo - length))
    if want["volume"]:
        # A shape that fills its measures wrongly. Round things made of flat sides fall a few percent short.
        v = piece.volume
        off = 1.0 if v is None else abs(v / want["volume"] - 1)
        worst = max(worst, max(0.0, off - 0.06) * least)
    return worst


def match(pieces, wants, zero):
    """Each thing wanted with the piece nearest to being it, no piece used twice: [(error, piece)] in wants' order."""
    grid = {}
    # Ties go by the pieces' places, so that rounding in one program's file can't settle them otherwise.
    for n, p in enumerate(sorted(pieces, key=lambda p: [round(c, 3) for c in p.middle])):
        grid.setdefault(tuple(int(math.floor(c / zero)) for c in p.middle), []).append((n, p))
    pairs = []
    for i, w in enumerate(wants):
        cell = [int(math.floor(c / zero)) for c in w["center"]]
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    for n, p in grid.get((cell[0] + dx, cell[1] + dy, cell[2] + dz), ()):
                        e = round(misfit(p, w), 4)
                        if e < zero:
                            pairs.append((e, i, n, p))
    out, used = [(None, None)] * len(wants), set()
    for e, i, key, p in sorted(pairs, key=lambda q: q[:3]):
        if out[i][1] is None and key not in used:
            out[i] = (e, p)
            used.add(key)
    return out


def graded(found, wants, tol, zero):
    """The credit and the sentence for a match(): the mean of what each thing earns."""
    credits = [0.0 if e is None else near(e, tol, zero) for e, _ in found]
    right = sum(c >= 0.999 for c in credits)
    said = "%d of %d right within %g" % (right, len(wants), tol)
    worst = min(range(len(wants)), key=lambda i: credits[i])
    if credits[worst] < 0.999:
        e = found[worst][0]
        said += "; worst, %s: %s" % (wants[worst]["name"] or "one at (%s)" % ", ".join("%.3f" % c for c in wants[worst]["center"]),
                                     "nothing like it there" if e is None else "off by %.3f" % e)
    return mean(credits), said


def looks(piece, color=None, metallic=None, roughness=None, transmission=None, emission=None, tol=0.03):
    """How much of a look a piece has: the share of the things asked of its material that hold."""
    m = piece.material()
    tests = []
    if color is not None:
        want = [int(color[i:i + 2], 16) / 255 for i in (1, 3, 5)]
        tests.append(0.0 if m["textured"] else near(max(abs(a - b) for a, b in zip(m["color"], want)), tol, 0.25))
    for key, span in (("metallic", metallic), ("roughness", roughness), ("transmission", transmission), ("emission", emission)):
        if span is not None:
            tests.append(1.0 if span[0] - 1e-3 <= m[key] <= span[1] + 1e-3 else 0.0)
    return mean(tests)


def depth_between(a, b, axes):
    """How far two convex pieces go into each other, by the least overlap along the directions given."""
    least = None
    for axis in axes:
        (a0, a1), (b0, b1) = a.reach(axis), b.reach(axis)
        d = min(a1, b1) - max(a0, b0)
        least = d if least is None else min(least, d)
    return least


class Work:
    def __init__(self, task, describer):
        self.task, self._describer, self._start = task, describer, None
        self.scene = describer.neutral
        self.memory = {}

    @property
    def start(self):
        """The start scene in the same form."""
        if self._start is None:
            path = os.path.join(self.task["_dir"], self.task["start"]["file"])
            self._start = self._describer.beside(path).neutral
        return self._start

    def subject(self, name):
        """The start scene's pieces that checks.json lists, by their objects' place in it, under a name."""
        places = self.task["subjects"][name]
        at = {}
        for p in self.start.pieces():
            at.setdefault(p.obj["place"], []).append(p)
        return [p for i in places for p in at[i]]

    def pieces(self, frame=None):
        return self.scene.pieces(frame)

    def standing(self, frame=None):
        """The pieces that are not a floor: anything that comes more than a hair above the ground."""
        return [p for p in self.pieces(frame) if p.max[1] > 0.0101]

    def once(self, key, make):
        """What several checks need, worked out once."""
        if key not in self.memory:
            self.memory[key] = make()
        return self.memory[key]

    def notes(self):
        path = os.path.join(os.path.dirname(self._describer.scene), "notes.txt")
        if not os.path.exists(path):
            return ""
        with open(path, errors="replace") as f:
            return f.read().lower()

    def extra(self, used, allowed=0, region=None):
        """The standing pieces no check has a use for, optionally only those whose middle is within a region."""
        mine = {id(p) for p in used if p is not None}
        return [p for p in self.standing() if id(p) not in mine
                and (region is None or all(lo <= c <= hi for c, lo, hi in zip(p.center, *region)))]


def nothing_else(work, found, allow):
    """Credit for a tidy scene: whole with as many pieces as were asked for, none from `allow` more on, and less by
    the share that is missing. Only their number counts: that a piece is wrong is for its own check to say."""
    there, wanted = len(work.standing()), len(found)
    said = "%d pieces, wanted %d" % (there, wanted)
    extra = work.extra([p for _, p in found])
    if there > wanted and extra:
        said += "; not asked for, " + extra[0].label()
    return min(1.0, there / wanted) * max(0.0, 1 - max(0, there - wanted) / allow), said


def unchanged(work, changed, tol=0.01, penalty=3.0, new=()):
    """A factor for the whole score: the start scene's pieces but those in `changed` are found as they were, in
    place, size and look, and nothing was added but `new`. Each piece moved, altered, gone or added costs
    `penalty` times its share."""
    skip = {id(p) for p in changed}
    rest = [p for p in work.start.pieces() if id(p) not in skip]
    taken = {id(p) for p in new if p is not None}
    grid = {}
    for p in work.pieces():
        if id(p) not in taken:
            grid.setdefault(tuple(int(round(c / 0.05)) for c in p.center), []).append(p)
    lost, example, left = 0, None, sum(len(v) for v in grid.values())
    for p in rest:
        cell, hit = [int(round(c / 0.05)) for c in p.center], None
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    for q in grid.get((cell[0] + dx, cell[1] + dy, cell[2] + dz), ()):
                        if (hit is None and max(map(abs, neutral.geometry.sub(q.center, p.center))) <= tol
                                and max(map(abs, neutral.geometry.sub(q.size, p.size))) <= tol and same_look(p, q)):
                            hit = q
        if hit is None:
            lost += 1
            example = example or p
        else:
            grid[tuple(int(round(c / 0.05)) for c in hit.center)].remove(hit)
            left -= 1
    # Lights and the camera are things too.
    things = 0
    for a, b in ((work.start.lights(), work.scene.lights()), (one(work.start.camera()), one(work.scene.camera()))):
        things += len(a)
        same = sum(any(same_aim(x, y) for y in b) for x in a)
        lost += len(a) - same
        left += max(0, len(b) - same)
    # A thing moved is both gone from its place and new at another: it counts once.
    wrong = max(lost, left)
    said = "of %d other pieces, lights and cameras, %d moved, altered or gone, and %d added" % (len(rest) + things, lost, left)
    if example:
        said += ", such as " + example.label()
    return max(0.0, 1 - penalty * wrong / max(1, len(rest) + things)), said


def one(thing):
    return [] if thing is None else [thing]


def same_aim(a, b):
    """A light or a camera where it was, pointing as it did, and a light as strong as it was."""
    if a.get("kind") != b.get("kind") or math.dist(a["position"], b["position"]) > 0.01:
        return False
    da, db = a.get("direction") or a.get("back"), b.get("direction") or b.get("back")
    if da and db and math.dist(da, db) > 0.02:
        return False
    return abs((a.get("strength") or 0) - (b.get("strength") or 0)) <= 0.05 * (a.get("strength") or 1)


def same_look(p, q):
    a, b = p.material(), q.material()
    return (max(abs(x - y) for x, y in zip(a["color"], b["color"])) <= 0.03
            and all(abs(a[k] - b[k]) <= 0.05 for k in ("metallic", "roughness", "transmission")))


def load(task, describer):
    """The task's measures: a function from a name in checks.json to (credit, measured)."""
    path = os.path.join(task["_dir"], "measure.py")
    spec = importlib.util.spec_from_file_location("measure_" + task["task"].replace("-", "_"), path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    work = Work(task, describer)
    return lambda name: getattr(module, name)(work)


def checks_of(task_id):
    """A graded task's checks.json, for the tools."""
    with open(os.path.join(neutral.BENCH, "tasks", task_id, "checks.json")) as f:
        return json.load(f)
