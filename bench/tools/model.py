"""A small scene description that can be written as an .omablend or as a .blend, so that a start scene, a
reference or a deliberately wrong answer is the same scene for both arms of the benchmark.

    model.py <scene.omablend> <out.blend>     the same scene for Blender

Coordinates are the neutral form's: Y up, degrees turned about Z, then X, then Y. The .blend gets everything
in Blender's own way: Z up, its own keys, parents, array modifiers and materials (tools/to_blend.py, which
runs inside Blender). The two are written apart and read back by separate exporters, so a mistake in either
shows as a difference between them.
"""

import copy
import json
import math
import os
import subprocess
import sys
import tempfile

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, BENCH)
import neutral  # noqa: E402

LIGHTS = ("sun", "point", "spot", "area")


# --- Shapes in their own space ------------------------------------------------

def box(w=1, h=1, d=1):
    x, y, z = w / 2, h / 2, d / 2
    v = [[-x, -y, -z], [x, -y, -z], [x, y, -z], [-x, y, -z], [-x, -y, z], [x, -y, z], [x, y, z], [-x, y, z]]
    return v, [[0, 3, 2, 1], [4, 5, 6, 7], [0, 1, 5, 4], [2, 3, 7, 6], [1, 2, 6, 5], [0, 4, 7, 3]]


def prism(outline, depth):
    """An outline in X-Y, counter-clockwise seen from +Z, given a depth along Z about 0."""
    n = len(outline)
    v = [[x, y, depth / 2] for x, y in outline] + [[x, y, -depth / 2] for x, y in outline]
    return v, [list(range(n)), [n + i for i in reversed(range(n))]] + [[i, n + i, n + (i + 1) % n, (i + 1) % n] for i in range(n)]


def upright(outline, height):
    """An outline of (x, z) given a height along Y about 0."""
    v, f = prism([(x, -z) for x, z in outline], height)
    if sum(a[0] * -b[1] + b[0] * a[1] for a, b in zip(outline, outline[1:] + outline[:1])) < 0:
        f = [list(reversed(face)) for face in f]
    return [[x, z, -y] for x, y, z in v], f


def cylinder(radius=0.5, height=1, n=48):
    """Round the Y axis."""
    return upright([(radius * math.cos(2 * math.pi * i / n), -radius * math.sin(2 * math.pi * i / n)) for i in range(n)], height)


def lathe(profile, n=48):
    """A closed profile of (radius, y) turned about the Y axis; the profile goes round once and closes on itself."""
    v, f, m = [], [], len(profile)
    for i in range(n):
        a = 2 * math.pi * i / n
        v += [[r * math.cos(a), y, r * math.sin(a)] for r, y in profile]
    for i in range(n):
        for j in range(m):
            f.append([i * m + j, i * m + (j + 1) % m, (i + 1) % n * m + (j + 1) % m, (i + 1) % n * m + j])
    return v, f


def sphere(radius=0.5, rings=12, n=24):
    v = [[0, radius, 0], [0, -radius, 0]]
    for r in range(1, rings):
        t = math.pi * r / rings
        v += [[radius * math.sin(t) * math.cos(2 * math.pi * i / n), radius * math.cos(t),
               radius * math.sin(t) * math.sin(2 * math.pi * i / n)] for i in range(n)]
    f = [[0, 2 + (i + 1) % n, 2 + i] for i in range(n)]
    for r in range(rings - 2):
        f += [[2 + r * n + i, 2 + r * n + (i + 1) % n, 2 + (r + 1) * n + (i + 1) % n, 2 + (r + 1) * n + i] for i in range(n)]
    last = 2 + (rings - 2) * n
    return v, f + [[1, last + i, last + (i + 1) % n] for i in range(n)]


class Model:
    def __init__(self, first=1, last=120, fps=24, width=1920, height=1080):
        self.first, self.last, self.fps, self.width, self.height = first, last, fps, width, height
        self.objects = []

    def add(self, name, shape, position=(0, 0, 0), rotation=(0, 0, 0), color="#b8bcc4", scale=(1, 1, 1), parent=None,
            keys=None, arrays=(), kind="mesh", **material):
        """Adds a thing and gives its place in the list. keys: {"position": [(frame, value, ease), ...], ...}."""
        self.objects.append({"name": name, "kind": kind, "vertices": shape[0], "faces": shape[1],
                             "position": list(position), "rotation": list(rotation), "scale": list(scale),
                             "parent": parent, "keys": keys or {}, "arrays": [list(a) for a in arrays],
                             "material": dict({"color": color, "metallic": 0, "roughness": 0.6, "transmission": 0,
                                               "emission": 0}, **material)})
        return len(self.objects) - 1

    def bone(self, name, position, rotation=(0, 0, 0), length=0.2, keys=None):
        """A bone along its own Y axis, with no parent: keys say where it is in the scene."""
        self.objects.append({"name": name, "kind": "bone", "position": list(position), "rotation": list(rotation),
                             "length": length, "parent": None, "keys": keys or {}})
        return len(self.objects) - 1

    def skin(self, mesh, held):
        """Has a mesh follow bones: {bone's place in the list: how much it holds each point}, 1 in all at a point.
        It is made round the bones as they are placed, and moves as their keys have them."""
        self.objects[mesh]["skin"] = [[b, [round(w, 5) for w in weights]] for b, weights in held.items()]

    def light(self, name, kind, position, rotation=(0, 0, 0), strength=1.0, color="#ffffff", angle=45):
        self.objects.append({"name": name, "kind": kind, "position": list(position), "rotation": list(rotation),
                             "strength": strength, "color": color, "angle": angle, "parent": None, "keys": {}})
        return len(self.objects) - 1

    def camera(self, position, rotation, fov=50, name="Camera"):
        self.objects.append({"name": name, "kind": "camera", "position": list(position), "rotation": list(rotation),
                             "fov": fov, "parent": None, "keys": {}})
        return len(self.objects) - 1

    def copy(self):
        return copy.deepcopy(self)

    def named(self, name):
        return [o for o in self.objects if o["name"] == name]

    # --- Writing it ---

    def write_omablend(self, path):
        objects, meshes = [], {}
        for i, o in enumerate(self.objects):
            out = {"name": o["name"], "kind": o["kind"], "position": o["position"], "rotation": o["rotation"],
                   "scale": o.get("scale", [1, 1, 1])}
            if o["kind"] in LIGHTS:
                out.update(color=o["color"], light={"strength": o["strength"]})
                if o["kind"] == "spot":
                    out["light"]["angle"] = o["angle"]
            elif o["kind"] == "camera":
                out.update(color="#ffffff", camera={"fov": o["fov"], "active": True})
            elif o["kind"] == "bone":
                out.update(color="#b8bcc4", length=o["length"], id="bone%04d" % i)
            else:
                m = o["material"]
                out["color"] = m["color"]
                out.update({k: m[k] for k in ("metallic", "roughness", "transmission", "emission")})
                if o["kind"] == "mesh":
                    meshes["bench%03d" % i] = {"vertices": [[round(c, 6) for c in v] for v in o["vertices"]], "faces": o["faces"]}
                    out["mesh"] = "bench%03d" % i
                if o.get("skin"):
                    meshes[out["mesh"]]["attributes"] = [{"name": "weight:%d" % b, "on": "point", "type": "number", "values": w}
                                                         for b, w in o["skin"]]
                    out["modifiers"] = [{"type": "skin", "method": "linear",
                                         "bones": [{"bone": "bone%04d" % b, "weights": "weight:%d" % b} for b, _ in o["skin"]]}]
                if o["arrays"]:
                    out["modifiers"] = [{"type": "array", "count": n, "offset": offset} for n, offset in o["arrays"]]
            if o["parent"] is not None:
                out["parent"] = o["parent"]
            if o["keys"]:
                out["tracks"] = [{"channel": c, "keys": [{"frame": f, "value": v, "ease": e} for f, v, e in keys]}
                                 for c, keys in o["keys"].items()]
            objects.append(out)
        data = {"format": "omablend", "version": 3, "render": {"width": self.width, "height": self.height},
                "animation": {"first": self.first, "last": self.last, "fps": self.fps}, "objects": objects}
        if meshes:
            data["meshes"] = meshes
        with open(path, "w") as f:
            json.dump(data, f)
            f.write("\n")

    def write_blend(self, path, blender=None):
        for o in self.objects:
            if o["kind"] in LIGHTS:
                o["watts"] = neutral.watts(o["kind"], o["strength"])
        with tempfile.TemporaryDirectory() as tmp:
            source = os.path.join(tmp, "model.json")
            with open(source, "w") as f:
                json.dump(self.__dict__, f)
            result = subprocess.run([blender or neutral.DEFAULT_BLENDER, "--background", "--factory-startup",
                                     "--python-exit-code", "3", "--python", os.path.join(BENCH, "tools", "to_blend.py"),
                                     "--", source, os.path.abspath(path)], capture_output=True, text=True)
        if result.returncode != 0:
            raise RuntimeError("Blender could not write %s: %s" % (path, (result.stderr or result.stdout)[-2000:]))

    def write(self, path, blender=None):
        if path.endswith(".blend"):
            self.write_blend(path, blender)
        else:
            self.write_omablend(path)


def primitives(omablend):
    """Omablend's own primitives, each as (vertices, faces), read once from an export."""
    probe = Model()
    kinds = ["cube", "sphere", "cylinder", "cone", "torus", "plane"]
    for k in kinds:
        probe.add(k, ([], []), kind=k)
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "probe.omablend")
        probe.write_omablend(path)
        data = neutral.read(path, (), omablend)
    return {k: (data["meshes"][o["mesh"]]["vertices"], data["meshes"][o["mesh"]]["faces"])
            for k, o in zip(kinds, data["frames"]["1"]["objects"])}


def from_omablend(path, omablend=None):
    """An .omablend as a Model: what the benchmark's start scenes use of the format, and an error at anything else."""
    with open(path) as f:
        data = json.load(f)
    shapes = primitives(omablend or neutral.DEFAULT_OMABLEND)
    a, r = data.get("animation", {}), data.get("render", {})
    out = Model(a.get("first", 1), a.get("last", 120), a.get("fps", 24), r.get("width", 1920), r.get("height", 1080))
    for o in data["objects"]:
        keys = {t["channel"]: [(k["frame"], k["value"], k.get("ease", "smooth")) for k in t["keys"]] for t in o.get("tracks", [])}
        if set(keys) - {"position", "rotation", "scale"} or o.get("visible") is False or o.get("parts"):
            raise ValueError("%r uses something this converter doesn't know" % o["name"])
        if o["kind"] in LIGHTS:
            light = o.get("light", {})
            out.light(o["name"], o["kind"], o["position"], o["rotation"], light.get("strength", 1 if o["kind"] == "sun" else 10),
                      o["color"], light.get("angle", 45))
        elif o["kind"] == "camera":
            out.camera(o["position"], o["rotation"], o.get("camera", {}).get("fov", 50), o["name"])
        else:
            mesh = o.get("mesh")
            if isinstance(mesh, str):
                mesh = data["meshes"][mesh]
            arrays = []
            for m in o.get("modifiers", []):
                if m["type"] != "array":
                    raise ValueError("%r has a %s modifier, which this converter doesn't know" % (o["name"], m["type"]))
                arrays.append([m["count"], m["offset"]])
            out.add(o["name"], (mesh["vertices"], mesh["faces"]) if mesh else shapes[o["kind"]], o["position"], o["rotation"],
                    o["color"], o["scale"], o.get("parent"), keys, arrays, "mesh" if mesh else o["kind"],
                    **{k: o[k] for k in ("metallic", "roughness", "transmission", "emission") if k in o})
        out.objects[-1].update(keys=keys, parent=o.get("parent"))
    return out


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    from_omablend(sys.argv[1]).write(sys.argv[2])
