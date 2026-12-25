#!/usr/bin/env python3
"""Score a scene against one benchmark task.

    score.py <task-id> <scene.omablend | scene.blend> [--omablend path] [--blender path] [--json]
    score.py <task-id> <scene.omablend> --through-describe [--json]
    score.py <task-id> <scene.omablend> --describe-json <file-or-dir> [--json]
    score.py <task-id> <scene.omablend> --standin [--json]
    score.py --all-references [--standin | --omablend path] [--json]

The scene, from either program, is first turned into the neutral form of
bench/neutral.py, and judged by the checks in bench/tasks/<task-id>/checks.json
(and measure.py beside it, for the graded tasks). Every check is a geometric fact about the scene's *parts* (the separate pieces of
every visible object's evaluated mesh, flattened across the scene), never a
name or an object count, so a table built from four leg objects and one built
from a leg with two array modifiers score the same. See bench/README.md for
the vocabulary.

--through-describe reads an .omablend by `omablend describe --json` instead,
once per frame a check needs, as every scene was read before there was a second
arm; the graded tasks can't be judged that way.

--describe-json reads saved describe output instead of running the command: a
file, or for tasks with per-frame checks a directory of `frame-<n>.json` files
(and `default.json` for describe with no --frame; without it the file for the
scene's first frame is used). --standin builds that output from today's
`check` and `export` (bench/tools/standin_describe.py) for use until
`describe` is built.

It prints each check, pass or fail, with what it measured, then a score from
0 to 100: the weight of the checks passed over the weight of all of them. It
exits 0 whatever the score. A scene that can't be read (no file, describe
fails, saved output missing or not JSON) scores 0, says why, and exits 1, as
does a wrong command line or task.
"""

import argparse
import json
import math
import os
import subprocess
import sys

BENCH = os.path.dirname(os.path.abspath(__file__))
DEFAULT_OMABLEND = os.environ.get("OMABLEND") or os.path.normpath(os.path.join(BENCH, "..", "build", "omablend"))
TOL = 0.02
AXES = {"x": 0, "y": 1, "z": 2}
CLIP_NEAR = 0.05  # RenderScene.qml's camera


sys.path.insert(0, BENCH)
from neutral import Unreadable as SceneUnreadable  # noqa: E402


# --- Reading the scene -------------------------------------------------------

class Describer:
    """Gives describe's output for a frame (None for describe with no --frame)."""

    def __init__(self, scene, omablend=None, saved=None, standin=False):
        self.scene, self.omablend, self.saved, self.standin = scene, omablend, saved, standin
        self.cache = {}
        self._solid = None

    def beside(self, path):
        """A reader of the task's start scene, set up as this one is."""
        return Describer(path, self.omablend, standin=self.standin)

    def solid(self):
        """The scene's visible mesh objects as one solid (bench/geometry.py), read from an OBJ export.

        With saved describe output, the OBJ is the file beside it of the same name ending .obj
        (or scene.obj in a directory of frames); with none there, the scene can't be judged by shape."""
        if self._solid is None:
            import geometry
            if self.saved:
                obj = os.path.join(self.saved, "scene.obj") if os.path.isdir(self.saved) \
                    else os.path.splitext(self.saved)[0] + ".obj"
                if not os.path.exists(obj):
                    raise SceneUnreadable("no saved mesh for the shape checks (%s)" % obj)
                groups = geometry.parse_obj(obj)
            else:
                if not os.path.exists(self.scene):
                    raise SceneUnreadable("no file at %s" % self.scene)
                import tempfile
                with tempfile.TemporaryDirectory() as tmp:
                    out = os.path.join(tmp, "scene.obj")
                    args = [self.omablend or DEFAULT_OMABLEND, "export", self.scene, out]
                    try:
                        result = subprocess.run(args, capture_output=True, text=True, timeout=120)
                    except (OSError, subprocess.TimeoutExpired) as e:
                        raise SceneUnreadable("could not run %s: %s" % (args[0], e))
                    if result.returncode != 0:
                        raise SceneUnreadable("export failed: %s" % (result.stderr.strip() or result.stdout.strip()))
                    groups = geometry.parse_obj(out) if os.path.exists(out) else []
            # The export writes every mesh object, hidden or not, in the scene's order: keep the visible ones.
            meshes = [o for o in self.get(None).get("objects", []) if o.get("parts") is not None
                      and o.get("kind") not in ("sun", "point", "spot", "camera")]
            if len(meshes) == len(groups):
                groups = [g for g, o in zip(groups, meshes) if o.get("visible", True)]
            self._solid = geometry.Solid(groups)
        return self._solid

    def get(self, frame=None):
        if frame not in self.cache:
            self.cache[frame] = self._read(frame)
        return self.cache[frame]

    def _read(self, frame):
        if self.saved:
            return self._read_saved(frame)
        if not os.path.exists(self.scene):
            raise SceneUnreadable("no file at %s" % self.scene)
        if self.standin:
            sys.path.insert(0, os.path.join(BENCH, "tools"))
            import standin_describe
            try:
                return standin_describe.describe(self.scene, frame, self.omablend or DEFAULT_OMABLEND)
            except SystemExit as e:
                raise SceneUnreadable(str(e))
        args = [self.omablend or DEFAULT_OMABLEND, "describe", self.scene, "--json"]
        if frame is not None:
            args += ["--frame", str(frame)]
        try:
            result = subprocess.run(args, capture_output=True, text=True, timeout=120)
        except (OSError, subprocess.TimeoutExpired) as e:
            raise SceneUnreadable("could not run %s: %s" % (args[0], e))
        if result.returncode != 0:
            raise SceneUnreadable("describe failed: %s" % (result.stderr.strip() or result.stdout.strip()))
        return self._parse(result.stdout, "describe's output")

    def _parse(self, text, where):
        try:
            data = json.loads(text)
        except ValueError as e:
            raise SceneUnreadable("%s is not JSON: %s" % (where, e))
        if not isinstance(data, dict) or not data.get("ok", False):
            raise SceneUnreadable("%s does not say ok: %s" % (where, str(data)[:200]))
        return data

    def _read_saved(self, frame):
        path = self.saved
        if os.path.isdir(path):
            if frame is None:
                default = os.path.join(path, "default.json")
                if os.path.exists(default):
                    return self._load(default)
                first = self._first_frame_in(path)
                return self._load(os.path.join(path, "frame-%d.json" % first))
            want = os.path.join(path, "frame-%d.json" % frame)
            if not os.path.exists(want):
                raise SceneUnreadable("no saved describe output for frame %d (%s)" % (frame, want))
            return self._load(want)
        data = self._load(path)
        if frame is not None and data.get("frame") != frame:
            raise SceneUnreadable("a check needs frame %d but %s is frame %s; give a directory of "
                                  "frame-<n>.json files" % (frame, path, data.get("frame")))
        return data

    def _first_frame_in(self, path):
        names = sorted(n for n in os.listdir(path) if n.startswith("frame-") and n.endswith(".json"))
        if not names:
            raise SceneUnreadable("%s holds no frame-<n>.json files" % path)
        first = self._load(os.path.join(path, names[0])).get("animation", {}).get("first", 1)
        if not os.path.exists(os.path.join(path, "frame-%d.json" % first)):
            raise SceneUnreadable("%s has no default.json and no frame-%d.json" % (path, first))
        return first

    def _load(self, path):
        try:
            with open(path) as f:
                return self._parse(f.read(), path)
        except OSError as e:
            raise SceneUnreadable(str(e))


class Part:
    """One connected piece of a visible object's mesh, as describe's parts give it."""

    def __init__(self, box, obj):
        self.raw = box
        self.min, self.max = list(box["min"]), list(box["max"])
        self.size = [self.max[k] - self.min[k] for k in range(3)]
        self.center = [(self.max[k] + self.min[k]) / 2 for k in range(3)]
        self.obj = obj

    def label(self):
        return "part of #%d %r at (%s) size (%s)" % (self.obj.get("index", -1), self.obj.get("name", ""),
                                                     fmt(self.center), fmt(self.size))

    def field(self, name):
        which, axis = name.split(".")
        return getattr(self, which)[AXES[axis]]

    def fill(self):
        """The part's volume over its box's, when describe gives a volume (a box 1, a ball about 0.52)."""
        v, box = self.raw.get("volume"), self.size[0] * self.size[1] * self.size[2]
        return v / box if v is not None and box > 1e-9 else None

    def round_shape(self):
        if self.fill() is not None:
            return 0.4 <= self.fill() <= 0.65
        # Without a volume, guess from how the object was made.
        kind = self.obj.get("kind")
        mods = self.obj.get("modifiers") or []
        subdivided = any(m.get("type") == "subdivision" and m.get("enabled", True) for m in mods)
        return kind in ("sphere", "mesh") or subdivided

    def box_shape(self):
        if self.fill() is not None:
            return self.fill() > 0.9
        # Without a volume: an unrotated, unsubdivided cube of eight corners a copy is a box.
        rotated = any(abs(a / 90 - round(a / 90)) > 1e-3 for a in self.obj.get("rotation") or [0, 0, 0])
        mods = self.obj.get("modifiers") or []
        subdivided = any(m.get("type") == "subdivision" and m.get("enabled", True) for m in mods)
        copies = max(1, len(self.obj.get("parts") or []))
        corners = self.obj.get("vertices", 8 * copies) == 8 * copies
        return self.obj.get("kind") in ("cube", "plane") and not rotated and not subdivided and corners


def parts_of(desc):
    parts = []
    for obj in desc.get("objects", []):
        if not obj.get("visible", True):
            continue
        for box in obj.get("parts") or []:
            parts.append(Part(box, obj))
    return parts


# --- Small helpers -----------------------------------------------------------

def fmt(v):
    if isinstance(v, (list, tuple)):
        return ", ".join(fmt(x) for x in v)
    if v is None:
        return "-"
    return ("%.3f" % v).rstrip("0").rstrip(".") if isinstance(v, float) else str(v)


def close(a, b, tol):
    return all(w is None or abs(x - w) <= tol for x, w in zip(a, b))


def overlap_xz(a, b, eps=1e-6):
    return all(min(a.max[k], b.max[k]) - max(a.min[k], b.min[k]) > eps for k in (0, 2))


def depth(a, b):
    """How far two boxes go into each other: the least overlap over the three axes (<=0: apart)."""
    return min(min(a.max[k], b.max[k]) - max(a.min[k], b.min[k]) for k in range(3))


def frames_of(spec):
    if spec is None:
        return [None]
    if isinstance(spec, int):
        return [spec]
    if isinstance(spec, dict):
        return list(range(spec["from"], spec["to"] + 1, spec.get("step", 1)))
    return list(spec)


def rgb(color):
    c = (color or "#000000").lstrip("#")
    return [int(c[i:i + 2], 16) / 255 for i in (0, 2, 4)]


# --- Selectors ---------------------------------------------------------------

def matches(part, spec, tol):
    t = spec.get("tol", tol)
    if "size" in spec:
        want = spec["size"]
        ok = close(part.size, want, t)
        if not ok and spec.get("swapXZ"):
            ok = close(part.size, [want[2], want[1], want[0]], t)
        if not ok:
            return False
    for key, test in (("sizeAtLeast", lambda x, w: x >= w - t), ("sizeAtMost", lambda x, w: x <= w + t)):
        if key in spec and not all(w is None or test(x, w) for x, w in zip(part.size, spec[key])):
            return False
    for key in ("min", "max", "center"):
        if key in spec and not close(getattr(part, key), spec[key], t):
            return False
    if "centerWithin" in spec:
        r = spec["centerWithin"]
        if not all((lo is None or c >= lo - t) and (hi is None or c <= hi + t)
                   for c, lo, hi in zip(part.center, r["min"], r["max"])):
            return False
    if "contains" in spec:
        p = spec["contains"]
        if not all(part.min[k] - t <= p[k] <= part.max[k] + t for k in range(3)):
            return False
    if spec.get("shape") == "round" and not part.round_shape():
        return False
    if spec.get("shape") == "not_box" and part.box_shape():
        return False
    return True


def describe_selector(spec):
    if "anyOf" in spec:
        return " or ".join("'%s'" % r if isinstance(r, str) else describe_selector(r) for r in spec["anyOf"])
    bits = []
    for key in ("size", "sizeAtLeast", "sizeAtMost", "min", "max", "center", "contains"):
        if key in spec:
            bits.append("%s (%s)" % (key, fmt(spec[key])))
    if spec.get("swapXZ"):
        bits.append("X and Z either way round")
    if "shape" in spec:
        bits.append({"round": "round", "not_box": "not a plain box"}.get(spec["shape"], spec["shape"]))
    if "excluding" in spec:
        bits.append("not %s" % ", ".join(spec["excluding"]))
    if "centerWithin" in spec:
        bits.append("centre within (%s)..(%s)" % (fmt(spec["centerWithin"]["min"]), fmt(spec["centerWithin"]["max"])))
    return ", ".join(bits) or "any part"


class Context:
    def __init__(self, task, describer):
        self.task, self.describer = task, describer
        self.tol = task.get("tolerance", TOL)
        self._parts = {}
        self._claimed, self._start, self._handle = {}, None, False
        self.measures = None

    def start(self, frame):
        """The task's start scene through describe, read from bench/tasks/<id>/, never from the run's copy."""
        if self._start is None:
            if "start" not in self.task:
                raise KeyError("checks.json has no \"start\" for a check that compares with it")
            self._start = self.describer.beside(os.path.join(self.task["_dir"], self.task["start"]["file"]))
        return self._start.get(frame)

    def claimed(self, frame):
        """The result's parts (and lights) a check has already found to be a subject's, at this frame."""
        return self._claimed.setdefault(frame, set())

    def subjects(self):
        """The start objects some check is about, by their place in the start scene."""
        out = set()
        for c in self.task["checks"]:
            out.update(c.get("subject", []))
            if c["type"] == "light_aims":
                out.add(c["light"])
        return out

    def solid(self):
        return self.describer.solid()

    def handle(self, c=None):
        if self._handle is False:
            spec = c or next((x for x in self.task["checks"] if x["type"] == "handle"), None)
            self._handle = find_handle(self.solid(), spec) if spec else None
        return self._handle

    def desc(self, frame):
        return self.describer.get(frame)

    def parts(self, frame):
        """The frame's parts, made once so that a part is the same object in every selection."""
        if frame not in self._parts:
            self._parts[frame] = parts_of(self.desc(frame))
        return self._parts[frame]

    def spec(self, ref):
        if isinstance(ref, str):
            if ref not in self.task.get("selectors", {}):
                raise KeyError("checks.json names selector %r, which it does not define" % ref)
            return self.task["selectors"][ref]
        return ref or {}

    def select(self, ref, frame):
        spec = self.spec(ref)
        if "anyOf" in spec:
            chosen = set(id(p) for sub in spec["anyOf"] for p in self.select(sub, frame))
            return [p for p in self.parts(frame) if id(p) in chosen]
        parts = [p for p in self.parts(frame) if matches(p, spec, self.tol)]
        for other in spec.get("excluding", []):
            drop = set(id(p) for p in self.select(other, frame))
            parts = [p for p in parts if id(p) not in drop]
        return parts

    def name(self, ref):
        return ("'%s' (%s)" % (ref, describe_selector(self.spec(ref)))) if isinstance(ref, str) \
            else describe_selector(self.spec(ref))


# --- Checks ------------------------------------------------------------------
# Each returns (passed, measured): measured is a short sentence of the numbers.

def check_count(c, ctx, frame):
    n = len(ctx.select(c["select"], frame))
    ok = (("equals" not in c or n == c["equals"]) and ("atLeast" not in c or n >= c["atLeast"])
          and ("atMost" not in c or n <= c["atMost"]))
    return ok, "found %d part%s matching %s" % (n, "" if n == 1 else "s", ctx.name(c["select"]))


def rotate_y(p, about, degrees):
    a = math.radians(degrees)
    x, z = p[0] - about[0], p[2] - about[1]
    return [about[0] + x * math.cos(a) + z * math.sin(a), p[1], about[1] - x * math.sin(a) + z * math.cos(a)]


def match_points(parts, points, tol):
    """Pairs each expected point with a distinct part, nearest first; returns the pairs and the misses."""
    pairs = []
    for i, p in enumerate(points):
        for j, part in enumerate(parts):
            d = max(abs(c - w) for c, w in zip(part.center, p) if w is not None)
            pairs.append((d, i, j))
    pairs.sort()
    used_p, used_q, worst, found = set(), set(), 0.0, {}
    for d, i, j in pairs:
        if i in used_p or j in used_q or d > tol:
            continue
        used_p.add(i)
        used_q.add(j)
        found[i] = j
        worst = max(worst, d)
    missing = [i for i in range(len(points)) if i not in found]
    return found, missing, worst


def check_points(c, ctx, frame):
    """Expected centres, each matched by a distinct part; with "sets", several selections that turn together."""
    sets = c.get("sets") or [{"select": c["select"], "points": c["points"]}]
    chosen = [ctx.select(s["select"], frame) for s in sets]
    tol = c.get("tol", ctx.tol * 1.5)
    for s, parts in zip(sets, chosen):
        if not parts:
            return False, "no part matches %s" % ctx.name(s["select"])
    about = c.get("about", [0, 0])
    turns = {None: [0], False: [0], "quarter": [0, 90, 180, 270], "half": [0, 180]}.get(c.get("rotateY"), [0])
    if c.get("rotateY") == "free":
        # Try every angle that carries an expected point onto a part.
        for s, parts in zip(sets, chosen):
            for part in parts:
                for p in s["points"]:
                    a0 = math.atan2(p[0] - about[0], p[2] - about[1])
                    a1 = math.atan2(part.center[0] - about[0], part.center[2] - about[1])
                    turns.append(math.degrees(a1 - a0))
    best = None
    for turn in turns:
        misses, worst, first_miss = 0, 0.0, None
        for s, parts in zip(sets, chosen):
            moved = [rotate_y(p, about, turn) if p[0] is not None and p[2] is not None else p for p in s["points"]]
            found, missing, w = match_points(parts, moved, tol)
            misses += len(missing)
            worst = max(worst, w)
            if missing and first_miss is None:
                first_miss = (moved[missing[0]], parts)
        key = (misses, worst)
        if best is None or key < best[0]:
            best = (key, turn, first_miss)
    (misses, worst), turn, first_miss = best
    total = sum(len(s["points"]) for s in sets)
    turned = " (the layout turned %s° about Y)" % fmt(round(turn % 360, 1)) if round(turn % 360, 3) % 360 else ""
    if misses:
        where, parts = first_miss
        return False, "%d of %d expected centres have no part within %s%s: nothing at (%s); parts there: %s" % (
            misses, total, fmt(tol), turned, fmt([None if v is None else round(v, 3) for v in where]),
            "; ".join("(%s)" % fmt([round(v, 3) for v in p.center]) for p in parts[:6]))
    return True, "all %d centres matched, worst off by %s%s" % (total, fmt(round(worst, 4)), turned)


def check_range(c, ctx, frame):
    parts = ctx.select(c["select"], frame)
    if not parts:
        return False, "no part matches %s" % ctx.name(c["select"])
    field, agg, tol = c["field"], c.get("aggregate", "each"), c.get("tol", ctx.tol)
    if agg == "each":
        values = [p.field(field) for p in parts]
    elif agg in ("lowest", "highest"):
        values = [(min if agg == "lowest" else max)(p.field(field) for p in parts)]
    elif agg == "union":
        which, axis = field.split(".")
        k = AXES[axis]
        lo, hi = min(p.min[k] for p in parts), max(p.max[k] for p in parts)
        values = [{"min": lo, "max": hi, "size": hi - lo, "center": (lo + hi) / 2}[which]]
    else:
        raise KeyError("unknown aggregate %r" % agg)

    def good(v):
        return (("equals" not in c or abs(v - c["equals"]) <= tol) and ("atLeast" not in c or v >= c["atLeast"] - tol)
                and ("atMost" not in c or v <= c["atMost"] + tol))
    bad = [v for v in values if not good(v)]
    want = " ".join("%s %s" % (k, fmt(c[k])) for k in ("equals", "atLeast", "atMost") if k in c)
    shown = fmt([round(v, 3) for v in values[:8]])
    if bad:
        return False, "%s %s is %s, wanted %s (±%s)" % (agg, field, shown, want, fmt(tol))
    return True, "%s %s is %s" % (agg, field, shown)


def check_rests_on(c, ctx, frame):
    tops = ctx.select(c["select"], frame)
    if not tops:
        return False, "no part matches %s" % ctx.name(c["select"])
    tol = c.get("tol", ctx.tol)
    if c["on"] == "floor":
        bad = [p for p in tops if abs(p.min[1]) > tol]
        if bad:
            return False, "%d of %d not on the floor: lowest point at y=%s for %s" % (
                len(bad), len(tops), fmt(bad[0].min[1]), bad[0].label())
        return True, "all %d have their lowest point at y=0 (±%s)" % (len(tops), fmt(tol))
    under = ctx.select(c["on"], frame)
    if not under:
        return False, "nothing to rest on: no part matches %s" % ctx.name(c["on"])
    need = len(under) if c.get("all") else c.get("atLeast", 1)
    for p in tops:
        holders = [q for q in under if q is not p and abs(p.min[1] - q.max[1]) <= tol and overlap_xz(p, q)]
        if len(holders) < need:
            near = min(under, key=lambda q: abs(p.min[1] - q.max[1]) + (0 if overlap_xz(p, q) else 10))
            return False, "%s rests on %d of the %d needed; its bottom is at y=%s, the nearest top under it at y=%s" % (
                p.label(), len(holders), need, fmt(p.min[1]), fmt(near.max[1]))
    return True, "each of %d rests on %s%d" % (len(tops), "all " if c.get("all") else "at least ", need)


def check_grounded(c, ctx, frame):
    """Nothing floats: every part is on the floor, or touches a part that is, and so on."""
    parts = ctx.select(c.get("select"), frame) if c.get("select") else ctx.parts(frame)
    everything = ctx.parts(frame)
    tol = c.get("tol", ctx.tol)
    grounded = [p for p in everything if abs(p.min[1]) <= tol or p.max[1] <= tol]
    rest = [p for p in everything if p not in grounded]
    changed = True
    while changed:
        changed = False
        for p in list(rest):
            if any(depth(p, q) >= -tol for q in grounded):
                grounded.append(p)
                rest.remove(p)
                changed = True
    floating = [p for p in parts if p in rest]
    if floating:
        return False, "%d part%s float%s, touching nothing that reaches the floor: %s" % (
            len(floating), "" if len(floating) == 1 else "s", "s" if len(floating) == 1 else "",
            "; ".join(p.label() for p in floating[:3]))
    return True, "all %d parts reach the floor through what they touch" % len(parts)


def check_no_overlap(c, ctx, frame):
    a = ctx.select(c["select"], frame)
    b = ctx.select(c["with"], frame) if "with" in c else a
    if not a or not b:
        return False, "no part matches %s" % ctx.name(c["select"] if not a else c["with"])
    limit = c.get("maxDepth", 0.01)
    worst = (0.0, None, None)
    for i, p in enumerate(a):
        for q in b:
            if p is q or ("with" not in c and b.index(q) <= i):
                continue
            d = depth(p, q)
            if d > worst[0]:
                worst = (d, p, q)
    if worst[0] > limit:
        return False, "%s and %s go %s into each other (allowed %s)" % (
            worst[1].label(), worst[2].label(), fmt(worst[0]), fmt(limit))
    return True, "deepest overlap %s (allowed %s)" % (fmt(worst[0]), fmt(limit))


def check_evenly_spaced(c, ctx, frame):
    parts = ctx.select(c["select"], frame)
    k = AXES[c["axis"]]
    if len(parts) < 3:
        return False, "only %d part%s match %s; need 3 or more to be spaced" % (
            len(parts), "" if len(parts) == 1 else "s", ctx.name(c["select"]))
    centres = sorted(p.center[k] for p in parts)
    gaps = [b - a for a, b in zip(centres, centres[1:])]
    mean = sum(gaps) / len(gaps)
    tol = c.get("tol", ctx.tol / 2)
    spread = max(abs(g - mean) for g in gaps)
    ok = spread <= tol and ("spacing" not in c or abs(mean - c["spacing"]) <= tol)
    return ok, "gaps along %s are %s (mean %s%s)" % (
        c["axis"].upper(), fmt([round(g, 3) for g in gaps]), fmt(round(mean, 4)),
        ", wanted %s" % fmt(c["spacing"]) if "spacing" in c else "")


def check_symmetric(c, ctx, frame):
    parts = ctx.select(c["select"], frame)
    if not parts:
        return False, "no part matches %s" % ctx.name(c["select"])
    k, about, tol = AXES[c["axis"]], c.get("about", 0.0), c.get("tol", ctx.tol)
    for p in parts:
        mirror = list(p.center)
        mirror[k] = 2 * about - mirror[k]
        if not any(close(q.center, mirror, tol) and close(q.size, p.size, tol) for q in parts):
            return False, "%s has no mirror image about %s=%s" % (p.label(), c["axis"], fmt(about))
    return True, "all %d mirrored about %s=%s" % (len(parts), c["axis"], fmt(about))


def sample_region(region, n):
    lo, hi = region["min"], region["max"]
    axes = [[lo[k] + (hi[k] - lo[k]) * i / (n - 1) for i in range(n)] if hi[k] > lo[k] else [lo[k]] for k in range(3)]
    return [[x, y, z] for x in axes[0] for y in axes[1] for z in axes[2]]


def check_filled(c, ctx, frame):
    """Every sampled point of each region is inside some part's box."""
    parts = ctx.select(c.get("select"), frame) if c.get("select") else ctx.parts(frame)
    eps = c.get("tol", 0.005)
    for i, region in enumerate(c["regions"]):
        for p in sample_region(region, c.get("samples", 5)):
            if not any(all(q.min[k] - eps <= p[k] <= q.max[k] + eps for k in range(3)) for q in parts):
                return False, "region %d of %d, (%s)..(%s), is not filled: nothing at (%s)" % (
                    i + 1, len(c["regions"]), fmt(region["min"]), fmt(region["max"]), fmt([round(v, 3) for v in p]))
    return True, "all %d regions filled" % len(c["regions"])


def check_empty(c, ctx, frame):
    """No part's box reaches into any region by more than tol."""
    parts = ctx.select(c.get("select"), frame) if c.get("select") else ctx.parts(frame)
    tol = c.get("tol", 0.005)
    for i, region in enumerate(c["regions"]):
        box = Part(region, {})
        for q in parts:
            if depth(q, box) > tol:
                return False, "region %d of %d, (%s)..(%s), should be empty but holds %s" % (
                    i + 1, len(c["regions"]), fmt(region["min"]), fmt(region["max"]), q.label())
    return True, "all %d regions empty" % len(c["regions"])


def check_colors_differ(c, ctx, frame):
    a, b = ctx.select(c["select"], frame), ctx.select(c["from"], frame)
    if not a or not b:
        return False, "no part matches %s" % ctx.name(c["select"] if not a else c["from"])
    for p in a:
        for q in b:
            ca, cb = rgb((p.obj.get("material") or {}).get("color")), rgb((q.obj.get("material") or {}).get("color"))
            if math.dist(ca, cb) < c.get("minDistance", 0.15):
                return False, "%s and %s are both about %s" % (p.label(), q.label(), (p.obj.get("material") or {}).get("color"))
    return True, "colours differ"


def check_lights(c, ctx, frame):
    lights = [l for l in ctx.desc(frame).get("lights", []) if (l.get("strength") or 0) > 0]
    objects = {o["index"]: o for o in ctx.desc(frame).get("objects", [])}
    lights = [l for l in lights if objects.get(l.get("index"), {}).get("visible", True)]
    where = [l.get("position") or objects.get(l.get("index"), {}).get("position") for l in lights]
    n = len(lights)
    if n < c.get("atLeast", 1):
        return False, "%d visible light%s with strength above 0, wanted %d or more" % (n, "" if n == 1 else "s", c.get("atLeast", 1))
    if "minY" in c:
        low = [l for l, p in zip(lights, where) if p is None or p[1] < c["minY"]]
        if len(lights) - len(low) < c.get("atLeast", 1):
            return False, "only %d lights are above y=%s" % (len(lights) - len(low), fmt(c["minY"]))
    if "minApart" in c:
        apart = [p for p in where if p is not None]
        # Count lights that keep at least minApart from every other kept light.
        kept = []
        for p in apart:
            if all(math.dist(p, q) >= c["minApart"] for q in kept):
                kept.append(p)
        if len(kept) < c.get("atLeast", 1):
            return False, "only %d lights stand %s or more apart from each other" % (len(kept), fmt(c["minApart"]))
    return True, "%d lights: %s" % (n, "; ".join("%s at (%s)" % (l.get("kind"), fmt(p)) for l, p in zip(lights, where)))


def camera_basis(camera):
    """Right, up and back axes of the camera in world space: Euler degrees turned about Z, then X, then Y."""
    if "basis" in camera:
        return camera["basis"]
    rx, ry, rz = (math.radians(a) for a in camera.get("rotation", [0, 0, 0]))
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    # R = Ry * Rx * Rz, columns are the camera's local X, Y, Z in world space.
    rot = [
        [cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx],
        [cx * sz, cx * cz, -sx],
        [-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx],
    ]
    return [[rot[r][col] for r in range(3)] for col in range(3)]


def project(camera, aspect, point):
    """Normalised image position (-1..1 each way) of a world point, or None when it is behind the camera."""
    right, up, back = camera_basis(camera)
    d = [point[k] - camera["position"][k] for k in range(3)]
    x, y, z = (sum(a * b for a, b in zip(d, axis)) for axis in (right, up, back))
    if -z < camera.get("near", CLIP_NEAR):
        return None
    if "orthoHeight" in camera:
        half = camera["orthoHeight"] / 2
        return x / (half * aspect), y / half
    t = math.tan(math.radians(camera.get("fieldOfView", 50)) / 2)
    return (x / -z) / (t * aspect), (y / -z) / t


def outline(part):
    """Points the part's shape reaches: its box's corners, or for a round shape points on the ellipsoid in its box."""
    if not part.round_shape():
        return [[part.min[0] if i & 1 else part.max[0], part.min[1] if i & 2 else part.max[1],
                 part.min[2] if i & 4 else part.max[2]] for i in range(8)]
    pts = []
    for lat in range(-90, 91, 15):
        for lon in range(0, 360, 15):
            a, b = math.radians(lat), math.radians(lon)
            u = [math.cos(a) * math.cos(b), math.sin(a), math.cos(a) * math.sin(b)]
            pts.append([part.center[k] + u[k] * part.size[k] / 2 for k in range(3)])
    return pts


def aspect_of(desc, task):
    r = desc.get("render") or task.get("render") or {"width": 1920, "height": 1080}
    return r["width"] / r["height"]


def check_camera_sees(c, ctx, frame):
    desc = ctx.desc(frame)
    camera = desc.get("camera")
    if not camera:
        return False, "the scene has no camera"
    parts = ctx.select(c["select"], frame)
    if not parts:
        return False, "no part matches %s" % ctx.name(c["select"])
    aspect = aspect_of(desc, ctx.task)
    margin = c.get("margin", 0.0)
    xs, ys = [], []
    for p in parts:
        for pt in outline(p):
            s = project(camera, aspect, pt)
            if s is None:
                return False, "%s is behind the camera at (%s)" % (p.label(), fmt(camera["position"]))
            if abs(s[0]) > 1 - margin or abs(s[1]) > 1 - margin:
                return False, "%s reaches out of the camera's view, to (%s) of the frame's half-width and height" % (
                    p.label(), fmt([round(s[0], 2), round(s[1], 2)]))
            xs.append(s[0])
            ys.append(s[1])
    fill = max((max(ys) - min(ys)) / 2, (max(xs) - min(xs)) / 2)
    said = "fully in view, filling %d%% of the frame (the larger of its width and height share)" % round(fill * 100)
    if fill < c.get("minFill", 0):
        return False, said + ", wanted at least %d%%" % round(c["minFill"] * 100)
    if fill > c.get("maxFill", 1e9):
        return False, said + ", wanted at most %d%%" % round(c["maxFill"] * 100)
    return True, said


def check_orbit(c, ctx, frame):
    frames = frames_of(c["frames"])
    about = c.get("about", [0, 0])
    angles, dists, heights, where = [], [], [], []
    for f in frames:
        cam = ctx.desc(f).get("camera")
        if not cam:
            return False, "no camera at frame %s" % f
        x, y, z = cam["position"]
        angles.append(math.degrees(math.atan2(x - about[0], z - about[1])))
        dists.append(math.hypot(x - about[0], z - about[1]))
        heights.append(y)
        where.append(cam["position"])
    unwrapped = [angles[0]]
    for a in angles[1:]:
        step = (a - unwrapped[-1] + 180) % 360 - 180
        unwrapped.append(unwrapped[-1] + step)
    steps = [b - a for a, b in zip(unwrapped, unwrapped[1:])]
    sweep = unwrapped[-1] - unwrapped[0]
    lo, hi = c.get("sweep", [350, 370])
    said = "camera went %s° round (%s) at distance %s..%s and height %s..%s" % (
        fmt(round(sweep, 1)), "frames %s-%s" % (frames[0], frames[-1]),
        fmt(round(min(dists), 2)), fmt(round(max(dists), 2)), fmt(round(min(heights), 2)), fmt(round(max(heights), 2)))
    if not (lo <= abs(sweep) <= hi):
        return False, said + "; wanted %s to %s° once around" % (lo, hi)
    if steps and not (all(s >= 0 for s in steps) or all(s <= 0 for s in steps)):
        return False, said + "; it turns back on itself (steps %s)" % fmt([round(s) for s in steps])
    mean = sum(dists) / len(dists)
    if (max(dists) - min(dists)) / mean > c.get("maxDistanceChange", 0.15):
        return False, said + "; its distance changes by more than %d%%" % round(c.get("maxDistanceChange", 0.15) * 100)
    if max(heights) - min(heights) > c.get("maxHeightChange", 0.2):
        return False, said + "; its height changes by more than %s" % fmt(c.get("maxHeightChange", 0.2))
    if "closes" in c and math.dist(where[0], where[-1]) > c["closes"]:
        return False, said + "; it ends %s away from where it started, so it does not loop" % fmt(round(math.dist(where[0], where[-1]), 3))
    if "evenWithin" in c and len(frames) > 2:
        span = frames[-1] - frames[0]
        off = max(abs((u - unwrapped[0]) - sweep * (f - frames[0]) / span) for u, f in zip(unwrapped, frames))
        if off > c["evenWithin"]:
            return False, said + "; its speed is uneven, %s° off a steady turn" % fmt(round(off, 1))
    return True, said


def check_animation(c, ctx, frame):
    anim = ctx.desc(frame).get("animation") or {}
    bad = ["%s is %s, wanted %s" % (k, anim.get(k), c[k]) for k in ("first", "last", "fps") if k in c and anim.get(k) != c[k]]
    if bad:
        return False, "; ".join(bad)
    return True, "frames %s-%s at %s fps" % (anim.get("first"), anim.get("last"), anim.get("fps"))


# --- Against the start scene -------------------------------------------------
# A task with "start" gives the agent a scene to change. Its checks name the
# start's objects by their place in bench/tasks/<id>/start.omablend (never the
# agent's copy, which it may have changed), and find what became of them in
# the result by shape and place alone, so renaming, reordering or regrouping
# objects changes nothing. "Subjects" are the start objects a check is about;
# "unchanged" judges every other object.

PART_TOL = 0.01


def same_part(a, b_center, b_size, tol=PART_TOL):
    return all(abs(a.center[k] - b_center[k]) <= tol and abs(a.size[k] - b_size[k]) <= tol for k in range(3))


def start_parts(ctx, indices, frame):
    """The parts of these start objects, as the start scene shows them at frame."""
    desc = ctx.start(frame)
    out = []
    for obj in desc.get("objects", []):
        if obj["index"] in indices and obj.get("visible", True):
            out += [Part(box, obj) for box in obj.get("parts") or []]
    return out


def expected(parts, c, turn=0):
    """Where the start's parts should be, before any free move: scaled up from the floor, and turned a quarter
    turn about the upright through "pivot", if the task says so."""
    k = c.get("scaleY", 1.0)
    out = []
    for p in parts:
        center, size = [p.center[0], p.center[1] * k, p.center[2]], [p.size[0], p.size[1] * k, p.size[2]]
        if turn % 180:
            center = rotate_y(center, c["pivot"], turn)
            size = [size[2], size[1], size[0]]
        out.append((center, size))
    return out


def place(pool, want, offset, tol):
    """Pairs each wanted (centre, size) moved by offset with a distinct part of pool; None if one is missing."""
    used, pairs = set(), []
    for center, size in want:
        moved = [center[k] + offset[k] for k in range(3)]
        best = None
        for q in pool:
            if id(q) in used or not same_part(q, moved, size, tol):
                continue
            d = max(abs(q.center[k] - moved[k]) for k in range(3))
            if best is None or d < best[0]:
                best = (d, q)
        if best is None:
            return None
        used.add(id(best[1]))
        pairs.append(best[1])
    return pairs


def check_moved(c, ctx, frame):
    """The subject is in the result as a whole, moved within the allowed ranges, and then as the check asks:
    on the floor, resting on what is under it, clear of everything, or there only once."""
    subject = start_parts(ctx, set(c["subject"]), frame)
    if not subject:
        return False, "the start scene has no parts for objects %s" % c["subject"]
    tol = c.get("tol", PART_TOL)
    ranges = [c.get("offset", {}).get(a, [0, 0]) for a in "xyz"]
    pool = [p for p in ctx.parts(frame) if id(p) not in ctx.claimed(frame)]
    # Try every turn allowed, and every offset that carries the subject's largest part onto a part of its size.
    tries = []
    for turn in c.get("turnY", [0]):
        want = expected(subject, c, turn)
        anchor = max(range(len(want)), key=lambda i: sum(want[i][1]))
        offsets = [[0.0, 0.0, 0.0]]
        for q in pool:
            if all(abs(q.size[k] - want[anchor][1][k]) <= tol for k in range(3)):
                off = [q.center[k] - want[anchor][0][k] for k in range(3)]
                if all(lo - tol <= off[k] <= hi + tol for k, (lo, hi) in enumerate(ranges)):
                    offsets.append(off)
        offsets.sort(key=lambda o: sum(abs(v) for v in o))
        tries += [(want, off) for off in offsets]
    first_fail = None
    for want, off in tries:
        if not all(lo - tol <= off[k] <= hi + tol for k, (lo, hi) in enumerate(ranges)):
            continue
        found = place(pool, want, off, tol)
        if found is None:
            continue
        ok, why = moved_conditions(c, ctx, frame, found, want, off, pool)
        if ok:
            # A copy that should be there once is the same as its original, which "unchanged" still needs to find.
            if not c.get("once"):
                ctx.claimed(frame).update(id(p) for p in found)
            return True, "found its %d part%s, moved by (%s)%s" % (
                len(found), "" if len(found) == 1 else "s", fmt([round(v, 3) for v in off]), why)
        if first_fail is None:
            first_fail = "found its %d parts moved by (%s), but %s" % (len(found), fmt([round(v, 3) for v in off]), why)
    if first_fail:
        return False, first_fail
    # Say how much of it is where it was, to tell a thing left alone from one gone.
    still = place(pool, [(p.center, p.size) for p in subject], [0, 0, 0], tol)
    return False, "no placement of its %d parts fits: %s" % (
        len(subject), "it is still exactly where it started" if still else "some of its parts are nowhere to be found "
        "at an allowed place and size (allowed moves x %s, y %s, z %s%s)" % (
            fmt(ranges[0]), fmt(ranges[1]), fmt(ranges[2]),
            ", heights x %s" % fmt(c["scaleY"]) if "scaleY" in c else ""))


def moved_conditions(c, ctx, frame, found, want, off, pool):
    tol = c.get("tol", PART_TOL)
    mine = set(id(p) for p in found)
    if c.get("onFloor"):
        low = min(p.min[1] for p in found)
        if abs(low) > ctx.tol:
            return False, "its lowest point is at y=%s, not on the floor" % fmt(round(low, 3))
    if c.get("restsOn"):
        low = min(found, key=lambda p: p.min[1])
        holders = [q for q in pool if id(q) not in mine and abs(low.min[1] - q.max[1]) <= ctx.tol and overlap_xz(low, q)]
        if not holders:
            return False, "its bottom at y=%s rests on nothing" % fmt(round(low.min[1], 3))
    if c.get("clear"):
        limit = c.get("maxDepth", 0.01)
        for p in found:
            for q in ctx.parts(frame):
                if id(q) not in mine and depth(p, q) > limit:
                    return False, "%s goes %s into %s" % (p.label(), fmt(round(depth(p, q), 3)), q.label())
    if c.get("once"):
        for center, size in want:
            moved = [center[k] + off[k] for k in range(3)]
            n = sum(1 for q in ctx.parts(frame) if same_part(q, moved, size, tol))
            if n > 1:
                return False, "there are %d copies of a part at (%s), one inside the other" % (n, fmt([round(v, 3) for v in moved]))
    said = []
    for key, words in (("onFloor", "on the floor"), ("restsOn", "resting on what is under it"),
                       ("clear", "clear of everything"), ("once", "once only")):
        if c.get(key):
            said.append(words)
    return True, (", " + ", ".join(said)) if said else ""


def check_shifted(c, ctx, frame):
    """At each sampled frame f, the subject is where the start scene shows it at f - shift."""
    shift = c["shift"]
    first = ctx.start(None).get("animation", {}).get("first", 1)
    frames = frames_of(c["frames"])
    tol = c.get("tol", PART_TOL)
    for f in frames:
        subject = start_parts(ctx, set(c["subject"]), max(first, f - shift))
        pool = [p for p in ctx.parts(f) if id(p) not in ctx.claimed(f)]
        found = place(pool, [(p.center, p.size) for p in subject], [0, 0, 0], tol)
        if found is None:
            now = start_parts(ctx, set(c["subject"]), f)
            asis = place(pool, [(p.center, p.size) for p in now], [0, 0, 0], tol)
            return False, "at frame %d it is not where the start shows it at frame %d%s" % (
                f, max(first, f - shift), "; it is where the start has it at frame %d itself" % f if asis else "")
        ctx.claimed(f).update(id(p) for p in found)
    return True, "at all %d frames from %d to %d it is where the start had it %d frames earlier" % (
        len(frames), frames[0], frames[-1], shift)


def light_direction(light):
    d = light.get("direction")
    return d if d else None


def check_light_aims(c, ctx, frame):
    """The start's light, still about where it was, now shines down onto the floor inside the given area."""
    start = next((l for l in ctx.start(frame).get("lights", []) if l["index"] == c["light"]), None)
    if start is None:
        return False, "the start scene has no light %s" % c["light"]
    move = c.get("maxMove", 0.3)
    near = [l for l in ctx.desc(frame).get("lights", []) if l.get("kind") == start.get("kind") and l.get("visible", True)
            and (l.get("strength") or 0) > 0 and math.dist(l["position"], start["position"]) <= move
            and id(l) not in ctx.claimed(frame)]
    if not near:
        return False, "no %s light within %s of (%s), where it was" % (start.get("kind"), fmt(move), fmt(start["position"]))
    area = c["floor"]
    said = None
    for l in near:
        d, p = light_direction(l), l["position"]
        if not d or d[1] >= -0.1:
            said = "it points %s, not down" % ("nowhere" if not d else "along (%s)" % fmt([round(v, 2) for v in d]))
            continue
        t = -p[1] / d[1]
        hit = [p[0] + t * d[0], p[2] + t * d[2]]
        if area["min"][0] <= hit[0] <= area["max"][0] and area["min"][1] <= hit[1] <= area["max"][1]:
            ctx.claimed(frame).add(id(l))
            return True, "it points along (%s), reaching the floor at (%s)" % (fmt([round(v, 2) for v in d]), fmt([round(v, 2) for v in hit]))
        said = "it reaches the floor at (%s), outside the room" % fmt([round(v, 2) for v in hit])
    return False, said


def light_same(a, b):
    if a.get("kind") != b.get("kind") or math.dist(a["position"], b["position"]) > PART_TOL:
        return False
    da, db = light_direction(a), light_direction(b)
    if (da is None) != (db is None) or (da and math.dist(da, db) > 0.02):
        return False
    sa, sb = a.get("strength") or 0, b.get("strength") or 0
    return abs(sa - sb) <= 0.05 * max(abs(sa), 1e-6) and a.get("visible", True) == b.get("visible", True)


def camera_same(a, b):
    if (a is None) != (b is None):
        return False
    if a is None:
        return True
    da, db = camera_basis(a)[2], camera_basis(b)[2]
    return (math.dist(a["position"], b["position"]) <= PART_TOL and math.dist(da, db) <= 0.02
            and abs(a.get("fieldOfView", 50) - b.get("fieldOfView", 50)) <= 0.5)


def check_unchanged(c, ctx, frame):
    """Everything the task does not name is as it was: every other start object's parts, light and camera are found
    in the result, and nothing new was added. Returns a factor that multiplies the score, not a pass or fail."""
    subjects = ctx.subjects()
    frames = frames_of(c.get("frames"))
    missing, extras, total = set(), 0, None
    for f in frames:
        start = ctx.start(f)
        pool = [p for p in ctx.parts(f) if id(p) not in ctx.claimed(f)]
        objects = [o for o in start.get("objects", []) if o.get("parts") and o.get("visible", True)]
        lights = [l for l in start.get("lights", []) if l.get("visible", True)]
        n = 0
        for o in objects:
            if o["index"] in subjects:
                continue
            n += 1
            found = place(pool, [(Part(b, o).center, Part(b, o).size) for b in o["parts"]], [0, 0, 0], PART_TOL)
            if found is None:
                missing.add(("object", o["index"], o.get("name")))
            else:
                taken = set(id(p) for p in found)
                pool = [p for p in pool if id(p) not in taken]
        # A subject left as it was is already judged by its own check; it is not something added.
        for o in objects:
            if o["index"] in subjects:
                for b in o["parts"]:
                    q = Part(b, o)
                    hit = next((p for p in pool if same_part(p, q.center, q.size)), None)
                    if hit is not None:
                        pool.remove(hit)
        added = len({p.obj.get("index") for p in pool})
        # Lights and the camera are things too.
        now = [l for l in ctx.desc(f).get("lights", []) if l.get("visible", True) and id(l) not in ctx.claimed(f)]
        for l in lights:
            if l["index"] in subjects:
                continue
            n += 1
            same = next((m for m in now if light_same(l, m)), None)
            if same is None:
                missing.add(("light", l["index"], l.get("name")))
            else:
                now.remove(same)
        added += len([m for m in now if not any(light_same(m, l) for l in lights if l["index"] in subjects)])
        if start.get("camera") or ctx.desc(f).get("camera"):
            n += 1
            if not camera_same(start.get("camera"), ctx.desc(f).get("camera")):
                missing.add(("camera", -1, "the camera"))
        extras = max(extras, added)
        total = n if total is None else max(total, n)
    # A thing moved is both missing from its place and new at another: count it once.
    lost = max(len(missing), extras)
    penalty = c.get("penalty", 3.0)
    factor = max(0.0, 1.0 - penalty * lost / max(total, 1))
    said = "of the %d other things in the start scene, %d %s moved, changed or gone, and %d %s added" % (
        total, len(missing), "is" if len(missing) == 1 else "are", extras, "was" if extras == 1 else "were")
    if missing:
        said += " (%s)" % "; ".join("%s #%d %r" % m for m in sorted(missing, key=str)[:5])
    return factor, said + "; the score is multiplied by %s" % fmt(round(factor, 3))


# --- Shapes ------------------------------------------------------------------
# Judged on the solid the visible meshes make together (bench/geometry.py):
# points sampled where the task says there is material, or none.

def samples_of(spec, ctx):
    """The points one sampler names. Every sampler may give "except": boxes whose points are skipped."""
    import geometry
    pts = []
    if "box" in spec:
        lo, hi = spec["box"]
        n = spec.get("n", [5, 5, 5])
        pts = [(x, y, z) for x in geometry.frange(lo[0], hi[0], n[0]) for y in geometry.frange(lo[1], hi[1], n[1])
               for z in geometry.frange(lo[2], hi[2], n[2])]
    elif "ring" in spec:
        a = spec.get("angles", 72)
        angles = [360 * i / a for i in range(a)] if isinstance(a, int) else geometry.frange(*a)
        pts = geometry.ring_points(spec["ring"], spec["r"], spec["y"], angles)
    elif "arc" in spec:
        # Round a centre in the X-Y plane at each z: angles counter-clockwise from +X.
        cx, cy = spec["arc"]
        pts = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)), z)
               for r in spec["r"] for a in geometry.frange(*spec["angles"]) for z in spec["z"]]
    elif "points" in spec:
        pts = [tuple(p) for p in spec["points"]]
    for lo, hi in spec.get("except", []):
        pts = [p for p in pts if not all(lo[k] <= p[k] <= hi[k] for k in range(3))]
    if spec.get("exceptHandle"):
        h = ctx.handle()
        if h is not None:
            pts = [p for p in pts if not in_handle_zone(p, h, spec["exceptHandle"])]
    return pts


def in_handle_zone(p, handle, zone):
    """Whether p is in the slab round the handle's plane where a handle may be: zone gives its half-width, reach and heights."""
    theta, center = handle["angle"], handle["center"]
    ux, uz = math.cos(math.radians(theta)), math.sin(math.radians(theta))
    dx, dz = p[0] - center[0], p[2] - center[1]
    along, across = dx * ux + dz * uz, -dx * uz + dz * ux
    return along > 0 and abs(across) <= zone["halfWidth"] and along <= zone["reach"] and zone["y"][0] <= p[1] <= zone["y"][1]


def check_inside(c, ctx, frame):
    """Every sampled point is inside the solid ("solid") or outside it ("empty"); a sampler may say otherwise for its own points."""
    solid = ctx.solid()
    pts = [(p, spec.get("expect", c["expect"]) == "solid") for spec in c["samples"] for p in samples_of(spec, ctx)]
    bad = [(p, want) for p, want in pts if solid.inside(p) != want]
    allowed = int(c.get("allowMiss", 0) * len(pts))
    wants_solid = any(want for _, want in pts)
    note = "; %d open piece%s left out, having no inside" % (solid.open_pieces, "" if solid.open_pieces == 1 else "s") \
        if solid.open_pieces and wants_solid else ""
    if not solid.pieces and wants_solid:
        return False, "there is no closed solid in the scene" + note
    if len(bad) > allowed:
        p, want = bad[0]
        return False, "%d of %d sampled points are wrong, e.g. (%s) is %s%s" % (
            len(bad), len(pts), fmt([round(v, 3) for v in p]), "empty, not solid" if want else "solid, not empty", note)
    return True, "all %d sampled points are as they should be" % len(pts)


def check_teeth(c, ctx, frame):
    """Round a circle, the solid comes in count runs (teeth), evenly spaced, each of a width within range."""
    import geometry
    solid = ctx.solid()
    for y in c["y"]:
        runs = geometry.runs_round(solid, c["center"], c["r"], y, c.get("samples", 720))
        if ("atLeast" in c and len(runs) < c["atLeast"]) or ("count" in c and len(runs) != c["count"]):
            return False, "round radius %s at y=%s the solid comes in %d run%s, wanted %s teeth" % (
                fmt(c["r"]), fmt(y), len(runs), "" if len(runs) == 1 else "s",
                c["count"] if "count" in c else "%d or more" % c["atLeast"])
        if "width" in c:
            lo, hi = c["width"]
            off = [w for _, w in runs if not lo <= w <= hi]
            if off:
                return False, "at y=%s a tooth is %s° wide at radius %s, wanted %s to %s°" % (fmt(y), fmt(round(off[0], 1)), fmt(c["r"]), fmt(lo), fmt(hi))
        if "spacingWithin" in c:
            mids = sorted((a + w / 2) % 360 for a, w in runs)
            gaps = [(b - a) % 360 for a, b in zip(mids, mids[1:] + mids[:1])]
            step = 360 / len(runs)
            worst = max(abs(g - step) for g in gaps)
            if worst > c["spacingWithin"]:
                return False, "at y=%s the teeth are not evenly spaced: gaps between their middles %s°" % (
                    fmt(y), fmt([round(g, 1) for g in gaps]))
    return True, "round radius %s at y=%s: %d teeth" % (fmt(c["r"]), fmt(c["y"]), len(runs))


def find_handle(solid, c):
    """The direction (degrees from +X towards +Z) in which most solid stands out beyond the body, or None."""
    import geometry
    r0 = c["rBody"]
    counts = []
    radii = [r0 + 0.03 + 0.03 * i for i in range(int(c["reach"] / 0.03))]
    heights = geometry.frange(c["y"][0], c["y"][1], 12)
    for a in range(0, 360, 3):
        n = sum(1 for p in geometry.ring_points(c["center"], radii, heights, [a]) if solid.inside(p))
        counts.append((n, a))
    best = max(counts)
    if best[0] == 0:
        return None
    # The middle of the run of directions with any solid round the best one.
    hits = {a for n, a in counts if n > 0}
    lo = hi = best[1]
    while (lo - 3) % 360 in hits and (lo - 3) % 360 != best[1]:
        lo -= 3
    while (hi + 3) % 360 in hits and (hi + 3) % 360 != best[1]:
        hi += 3
    return {"angle": ((lo + hi) / 2) % 360, "center": c["center"]}


def check_handle(c, ctx, frame):
    """A handle stands out from the body and makes a closed loop with it: in the plane through the axis and the
    handle, an empty hole fully ringed by solid, at least minHole wide and tall, that a finger can pass through."""
    solid = ctx.solid()
    h = ctx.handle(c)
    if h is None:
        return False, "nothing stands out from the body's side between y=%s and %s" % (fmt(c["y"][0]), fmt(c["y"][1]))
    theta = math.radians(h["angle"])
    ux, uz = math.cos(theta), math.sin(theta)
    cx, cz = c["center"]
    step = c.get("step", 0.01)
    r_lo, r_hi = c["rBody"] - 0.1, c["rBody"] + c["reach"] + 0.1
    y_lo, y_hi = c["y"][0] - 0.1, c["y"][1] + 0.1
    nu, nv = int(round((r_hi - r_lo) / step)) + 1, int(round((y_hi - y_lo) / step)) + 1
    grid = [[solid.inside((cx + (r_lo + i * step) * ux, y_lo + j * step, cz + (r_lo + i * step) * uz))
             for j in range(nv)] for i in range(nu)]
    # Empty cells reachable from the edge of the window are open; the rest are holes.
    seen = [[False] * nv for _ in range(nu)]
    stack = [(i, j) for i in range(nu) for j in (0, nv - 1)] + [(i, j) for i in (0, nu - 1) for j in range(nv)]
    while stack:
        i, j = stack.pop()
        if not (0 <= i < nu and 0 <= j < nv) or seen[i][j] or grid[i][j]:
            continue
        seen[i][j] = True
        stack += [(i + 1, j), (i - 1, j), (i, j + 1), (i, j - 1)]
    holes, done = [], set()
    for i in range(nu):
        for j in range(nv):
            if grid[i][j] or seen[i][j] or (i, j) in done:
                continue
            cells, stack = [], [(i, j)]
            while stack:
                a, b = stack.pop()
                if (a, b) in done or not (0 <= a < nu and 0 <= b < nv) or grid[a][b]:
                    continue
                done.add((a, b))
                cells.append((a, b))
                stack += [(a + 1, b), (a - 1, b), (a, b + 1), (a, b - 1)]
            holes.append(cells)
    where = "the handle, at %s° from +X towards +Z," % fmt(round(h["angle"]))
    if not holes:
        return False, "%s has no hole through it: in its plane no empty space is ringed by solid" % where
    cells = max(holes, key=len)
    wide = (max(a for a, _ in cells) - min(a for a, _ in cells) + 1) * step
    tall = (max(b for _, b in cells) - min(b for _, b in cells) + 1) * step
    w, t = c["minHole"]
    if wide < w - step or tall < t - step:
        return False, "%s has a hole only %s wide and %s tall, wanted at least %s by %s" % (
            where, fmt(round(wide, 2)), fmt(round(tall, 2)), fmt(w), fmt(t))
    # A finger goes straight through the middle of the hole, square to its plane.
    a, b = cells[len(cells) // 2]
    r, y = r_lo + a * step, y_lo + b * step
    px, pz = cx + r * ux, cz + r * uz
    blocked = [s for s in [i * 0.02 - 0.3 for i in range(31)] if solid.inside((px - s * uz, y, pz + s * ux))]
    if blocked:
        return False, "%s has a hole %s wide and %s tall, but a finger through it at (%s) meets solid %s from its plane" % (
            where, fmt(round(wide, 2)), fmt(round(tall, 2)), fmt([round(px, 2), round(y, 2), round(pz, 2)]), fmt(round(blocked[0], 2)))
    return True, "%s has a hole %s wide and %s tall, ringed by solid, that a finger passes through" % (
        where, fmt(round(wide, 2)), fmt(round(tall, 2)))


CHECKS = {
    "count": check_count, "points": check_points, "range": check_range, "rests_on": check_rests_on,
    "grounded": check_grounded, "no_overlap": check_no_overlap, "evenly_spaced": check_evenly_spaced,
    "symmetric": check_symmetric, "filled": check_filled, "empty": check_empty,
    "colors_differ": check_colors_differ, "lights": check_lights, "camera_sees": check_camera_sees,
    "orbit": check_orbit, "animation": check_animation,
    "moved": check_moved, "shifted": check_shifted, "light_aims": check_light_aims, "unchanged": check_unchanged,
    "inside": check_inside, "teeth": check_teeth, "handle": check_handle,
}
WHOLE_RUN = {"orbit", "shifted", "unchanged"}  # checks that read many frames themselves
MULTIPLIERS = {"unchanged"}  # checks whose result multiplies the score instead of adding weight


# --- Scoring -----------------------------------------------------------------

def frames_needed(task):
    """Every frame some check reads, of the result or of the start scene."""
    out = set(task.get("frames", []) if isinstance(task.get("frames"), list) else frames_of(task.get("frames")))
    for c in task["checks"]:
        for f in frames_of(c.get("frames", c.get("frame"))):
            if f is not None:
                out.update({f, max(1, f - c.get("shift", 0))})
    return sorted(f for f in out if f is not None)


def reader(task, scene, omablend=None, blender=None):
    """Reads a finished scene of either arm through the neutral form."""
    import neutral
    return neutral.NeutralDescriber(os.path.abspath(scene), frames_needed(task), omablend or DEFAULT_OMABLEND, blender)


def measure(c, ctx):
    """A graded task's own check: a function of tasks/<id>/measure.py, giving a credit from 0 to 1 and what it measured."""
    if ctx.measures is None:
        import grading
        if not hasattr(ctx.describer, "neutral"):
            raise SceneUnreadable("a graded task is judged only through the neutral form")
        ctx.measures = grading.load(ctx.task, ctx.describer)
    return ctx.measures(c["fn"])


def load_task(task_id):
    path = os.path.join(BENCH, "tasks", task_id, "checks.json")
    if not os.path.exists(path):
        known = sorted(d for d in os.listdir(os.path.join(BENCH, "tasks")) if not d.startswith("."))
        raise KeyError("no task %r; the tasks are %s" % (task_id, ", ".join(known)))
    with open(path) as f:
        task = json.load(f)
    task["_dir"] = os.path.dirname(path)
    return task


def score(task, describer):
    ctx = Context(task, describer)
    results, total, got, factor = [], 0.0, 0.0, 1.0
    try:
        ctx.desc(None)
    except SceneUnreadable as e:
        return {"score": 0, "error": "the scene can't be read: %s" % e, "checks": []}
    passed = set()
    # A check runs after those it names in "after"; checks that multiply the score run last, once every
    # other check has found what is its own.
    by_id = {c["id"]: c for c in task["checks"]}

    def depth_of(c, seen=()):
        return 1 + max([depth_of(by_id[a], seen + (c["id"],)) for a in c.get("after", []) if a in by_id
                        and a not in seen] or [0])
    for c in sorted(task["checks"], key=lambda c: (c["type"] in MULTIPLIERS, depth_of(c))):
        fn = CHECKS.get(c["type"])
        if c["type"] in MULTIPLIERS or c.get("multiplies"):
            try:
                value, measured = measure(c, ctx) if c["type"] == "measure" else fn(c, ctx, None)
            except SceneUnreadable as e:
                value, measured = 0.0, "the scene can't be read: %s" % e
            factor *= value
            results.append({"id": c["id"], "passed": value >= 0.999, "weight": 0, "factor": round(value, 3),
                            "says": c["says"], "measured": measured})
            continue
        weight = c.get("weight", 1)
        total += weight
        if c["type"] == "measure":
            try:
                credit, measured = measure(c, ctx)
            except SceneUnreadable as e:
                credit, measured = 0.0, "the scene can't be read: %s" % e
            credit = max(0.0, min(1.0, credit))
            got += weight * credit
            results.append({"id": c["id"], "passed": credit >= 0.999, "credit": round(credit, 3), "weight": weight,
                            "says": c["says"], "measured": measured})
            continue
        before = [a for a in c.get("after", []) if a not in passed]
        if before:
            # A check that nothing else is there means nothing until what should be there is.
            results.append({"id": c["id"], "passed": False, "weight": weight, "says": c["says"],
                            "measured": "not judged: needs %s to pass first" % ", ".join(before)})
            continue
        try:
            unmet = [n for n in c.get("needs", []) if not ctx.select(n, None)]
        except SceneUnreadable:
            unmet = []
        if unmet:
            # A check that something is absent or tidy means nothing until what it is about is there.
            results.append({"id": c["id"], "passed": False, "weight": weight, "says": c["says"],
                            "measured": "not judged: no part matches %s" % ", ".join(ctx.name(n) for n in unmet)})
            continue
        try:
            if c["type"] in WHOLE_RUN:
                ok, measured = fn(c, ctx, None)
            else:
                ok, measured = True, ""
                for f in frames_of(c.get("frames", c.get("frame"))):
                    ok, measured = fn(c, ctx, f)
                    if f is not None:
                        measured = "frame %d: %s" % (f, measured)
                    if not ok:
                        break
                if ok and len(frames_of(c.get("frames"))) > 1:
                    measured = "at all %d frames; last, %s" % (len(frames_of(c.get("frames"))), measured)
        except SceneUnreadable as e:
            ok, measured = False, "the scene can't be read: %s" % e
        if ok:
            got += weight
            passed.add(c["id"])
        results.append({"id": c["id"], "passed": ok, "weight": weight, "says": c["says"], "measured": measured})
    # Report in the order checks.json gives.
    order = {c["id"]: i for i, c in enumerate(task["checks"])}
    results.sort(key=lambda r: order[r["id"]])
    return {"score": round(100 * factor * got / total, 1) if total else 0, "checks": results}


def report_text(task_id, scene, result):
    lines = ["%s  %s" % (task_id, scene)]
    if result.get("error"):
        lines.append("  %s" % result["error"])
    for r in result["checks"]:
        if "factor" in r:
            lines.append("  %s [x%s] %s\n         %s" % ("KEPT" if r["passed"] else "LOST", fmt(r["factor"]), r["says"], r["measured"]))
            continue
        verdict = "PASS" if r["passed"] else "PART %d%%" % round(100 * r["credit"]) if r.get("credit") else "FAIL"
        lines.append("  %s [%g] %s\n         %s" % (verdict, r["weight"], r["says"], r["measured"]))
    lines.append("score %g / 100" % result["score"])
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description="Score a scene against a benchmark task.")
    parser.add_argument("task", nargs="?")
    parser.add_argument("scene", nargs="?")
    parser.add_argument("--omablend", help="the omablend binary (default $OMABLEND, or build/omablend)")
    parser.add_argument("--blender", help="the blender binary (default $BLENDER, or the one on the PATH)")
    parser.add_argument("--through-describe", action="store_true", help="read an .omablend with `omablend describe`, not the neutral form")
    parser.add_argument("--describe-json", help="saved describe output: a file, or a directory of frame-<n>.json")
    parser.add_argument("--standin", action="store_true", help="read the scene with bench/tools/standin_describe.py")
    parser.add_argument("--all-references", action="store_true", help="score every task's reference.omablend")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if args.all_references:
        jobs = [(t, os.path.join(BENCH, "tasks", t, "reference.omablend"))
                for t in sorted(os.listdir(os.path.join(BENCH, "tasks")))
                if os.path.exists(os.path.join(BENCH, "tasks", t, "checks.json"))]
    elif args.task and args.scene:
        jobs = [(args.task, args.scene)]
    else:
        parser.error("give a task and a scene, or --all-references")
    out, unreadable = [], False
    for task_id, scene in jobs:
        try:
            task = load_task(task_id)
        except KeyError as e:
            print(e.args[0], file=sys.stderr)
            return 1
        if args.through_describe or args.describe_json or args.standin:
            describer = Describer(os.path.abspath(scene), args.omablend, args.describe_json, args.standin)
        else:
            describer = reader(task, scene, args.omablend, args.blender)
        result = score(task, describer)
        result.update({"task": task_id, "scene": os.path.abspath(scene)})
        unreadable = unreadable or bool(result.get("error"))
        out.append(result)
        if not args.json:
            print(report_text(task_id, scene, result))
            if len(jobs) > 1:
                print()
    if args.json:
        print(json.dumps(out[0] if len(out) == 1 else out, indent=1))
    elif len(jobs) > 1:
        print("\n".join("%-14s %g" % (r["task"], r["score"]) for r in out))
    return 1 if unreadable else 0


if __name__ == "__main__":
    sys.exit(main())
