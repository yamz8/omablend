"""The neutral form of a finished scene: what both arms' results are turned into before anything is judged.

    neutral.py <scene.omablend | scene.blend> <out.json> [--frames 1,12,40-60]

One JSON object, Y up, in scene units (a Blender unit and an Omablend unit are both 1):

    first, last, fps, render {width, height}, source (which program wrote it), notes
    meshes   [{vertices, faces, slots}]: each different evaluated mesh in its object's own space,
             modifiers applied; slots says which of the object's materials each face wears. A mesh that bends
             is one for each frame, and those after its first are {vertices, like}, with that mesh's faces
    frames   {"<n>": {objects, lights, camera}} for each frame asked for, and the first:
      objects  [{name, mesh, matrix (3 rows of 4), materials}], only those a render shows
               materials [{name, color (sRGB 0 to 1), metallic, roughness, transmission, emission, textured}]
      lights   [{name, kind, position, direction, color, strength}], strength in the program's own unit
      camera   {position, right, up, back, fovY or orthoHeight, near}
    An object or a light of an .omablend also has its place in the file, for the start scenes' sake.

arms/omablend_export.py and arms/blender_export.py write it; everything after that is one code for both.
Names are carried only so that a message can say which thing it means: nothing is judged by them.
"""

import argparse
import json
import math
import os
import subprocess
import sys
import tempfile

BENCH = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, BENCH)
sys.path.insert(0, os.path.join(BENCH, "arms"))
import geometry  # noqa: E402

DEFAULT_OMABLEND = os.environ.get("OMABLEND") or os.path.normpath(os.path.join(BENCH, "..", "build", "omablend"))
DEFAULT_BLENDER = os.environ.get("BLENDER", "blender")


class Unreadable(Exception):
    pass


def read(path, frames=(), omablend=None, blender=None):
    """The neutral form of a scene file, whichever program wrote it (or a saved neutral .json)."""
    if not os.path.exists(path):
        raise Unreadable("no file at %s" % path)
    if path.endswith(".json"):
        with open(path) as f:
            return json.load(f)
    if path.endswith(".blend"):
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "neutral.json")
            args = [blender or DEFAULT_BLENDER, "--background", "--factory-startup", "-y", os.path.abspath(path),
                    "--python-exit-code", "3", "--python", os.path.join(BENCH, "arms", "blender_export.py"), "--", out]
            try:
                result = subprocess.run(args + [str(f) for f in frames], capture_output=True, text=True, timeout=600)
            except (OSError, subprocess.TimeoutExpired) as e:
                raise Unreadable("could not run %s: %s" % (args[0], e))
            if not os.path.exists(out):
                said = (result.stderr.strip() or result.stdout.strip()).splitlines()[-6:]
                raise Unreadable("Blender could not read the scene: %s" % " / ".join(said))
            with open(out) as f:
                return json.load(f)
    import omablend_export
    try:
        return omablend_export.export(path, list(frames), omablend or DEFAULT_OMABLEND)
    except omablend_export.ExportError as e:
        raise Unreadable(str(e))
    except ValueError as e:
        raise Unreadable("%s is not JSON: %s" % (path, e))


# --- Pieces ------------------------------------------------------------------

def split(vertices, faces):
    """The connected pieces of one mesh, as lists of face numbers.

    Faces that share vertices belong together. Two separate solids of one object that only touch stay two,
    but surfaces left open, whose seam was written with vertices of its own, are joined where they meet."""
    parent = list(range(len(vertices)))

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x
    for face in faces:
        for v in face[1:]:
            a, b = find(face[0]), find(v)
            if a != b:
                parent[a] = b
    groups = {}
    for i, face in enumerate(faces):
        groups.setdefault(find(face[0]), []).append(i)
    whole, loose = [], []
    for g in groups.values():
        (whole if closed(faces, g) else loose).append(g)
    if len(loose) > 1:
        spots, joined = {}, list(range(len(loose)))

        def root(x):
            while joined[x] != x:
                x = joined[x]
            return x
        for n, g in enumerate(loose):
            for i in g:
                for v in faces[i]:
                    key = tuple(int(round(c / geometry.WELD)) for c in vertices[v])
                    a, b = root(spots.setdefault(key, n)), root(n)
                    joined[b] = a
        merged = {}
        for n, g in enumerate(loose):
            merged.setdefault(root(n), []).extend(g)
        loose = list(merged.values())
    return whole + loose


def closed(faces, group):
    edges = {}
    for i in group:
        f = faces[i]
        for a, b in zip(f, f[1:] + f[:1]):
            e = (a, b) if a < b else (b, a)
            edges[e] = edges.get(e, 0) + 1
    return all(n % 2 == 0 for n in edges.values())


class Shape:
    """One piece in its object's own space, shared by every place and frame it is seen at."""

    def __init__(self, vertices, faces, slots, group):
        used = sorted({v for i in group for v in faces[i]})
        local = {v: n for n, v in enumerate(used)}
        self.points = [vertices[v] for v in used]
        self.faces = [[local[v] for v in faces[i]] for i in group]
        self.slots = [slots[i] if i < len(slots) else 0 for i in group]
        self._cut = self._closed = None

    # A mesh that bends is a shape for every frame, and few checks need all of this of each.
    def _triangulate(self):
        if self._cut is None:
            triangles, owner = [], []
            for n, f in enumerate(self.faces):
                for a, b, c in geometry.ear_clip([self.points[v] for v in f]):
                    triangles.append((f[a], f[b], f[c]))
                    owner.append(n)
            self._cut = triangles, owner
        return self._cut

    @property
    def triangles(self):
        return self._triangulate()[0]

    @property
    def owner(self):
        """The face each triangle is of."""
        return self._triangulate()[1]

    @property
    def closed(self):
        if self._closed is None:
            welded = {}
            same = [welded.setdefault(tuple(int(round(c / geometry.WELD)) for c in p), len(welded)) for p in self.points]
            self._closed = closed([[same[v] for v in f] for f in self.faces], range(len(self.faces)))
        return self._closed


class Piece:
    """One separate piece of a visible object at one frame, in the world."""

    def __init__(self, shape, matrix, obj, index):
        self.shape, self.matrix, self.obj, self.index = shape, matrix, obj, index
        m = matrix
        self.points = [[m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] for r in range(3)] for p in shape.points]
        self.min = [min(p[k] for p in self.points) for k in range(3)]
        self.max = [max(p[k] for p in self.points) for k in range(3)]
        self.size = [b - a for a, b in zip(self.min, self.max)]
        self.center = [(a + b) / 2 for a, b in zip(self.min, self.max)]
        self._mass = None

    @property
    def name(self):
        return self.obj["name"]

    def _measure(self):
        """Volume and centre of mass, from the tetrahedra each triangle makes with the piece's middle."""
        if self._mass is None:
            o, total, moment = self.center, 0.0, [0.0, 0.0, 0.0]
            for t in self.shape.triangles:
                a, b, c = (geometry.sub(self.points[v], o) for v in t)
                v = geometry.dot(a, geometry.cross(b, c)) / 6
                total += v
                for k in range(3):
                    moment[k] += v * (a[k] + b[k] + c[k]) / 4
            if not self.shape.closed or abs(total) < 1e-12:
                self._mass = (None, self.center)
            else:
                self._mass = (abs(total), [o[k] + moment[k] / total for k in range(3)])
        return self._mass

    @property
    def volume(self):
        return self._measure()[0]

    @property
    def middle(self):
        """The centre of mass, which doesn't depend on which way the piece is turned."""
        return self._measure()[1]

    def reach(self, axis):
        """The lowest and highest the piece comes along a direction (a unit vector)."""
        along = [geometry.dot(p, axis) for p in self.points]
        return min(along), max(along)

    def material(self):
        """The material most of the piece's surface wears."""
        area = {}
        for t, owner in zip(self.shape.triangles, self.shape.owner):
            a, b, c = (self.points[v] for v in t)
            n = geometry.cross(geometry.sub(b, a), geometry.sub(c, a))
            slot = self.shape.slots[owner]
            area[slot] = area.get(slot, 0.0) + math.sqrt(geometry.dot(n, n)) / 2
        slot = max(area, key=area.get) if area else 0
        mats = self.obj["materials"]
        return mats[min(slot, len(mats) - 1)]

    def solid(self):
        if not hasattr(self, "_solid"):
            self._solid = geometry.Piece([tuple(self.points[v] for v in t) for t in self.shape.triangles])
        return self._solid

    def label(self):
        return "%r at (%s)" % (self.name, ", ".join("%.3f" % c for c in self.center))


class Scene:
    """A neutral scene, its pieces worked out once per frame."""

    def __init__(self, data):
        self.data = data
        self.first, self.last, self.fps = data["first"], data["last"], data["fps"]
        self._shapes, self._pieces, self._whole = {}, {}, {}
        for m in data["meshes"]:
            if "like" in m:
                m.update({k: data["meshes"][m["like"]][k] for k in ("faces", "slots")})

    def frame(self, n=None):
        n = self.first if n is None else n
        try:
            return self.data["frames"][str(n)]
        except KeyError:
            raise Unreadable("frame %s was not read from the scene" % n)

    def shapes(self, mesh):
        if mesh not in self._shapes:
            m = self.data["meshes"][mesh]
            groups = self._whole.get(m.get("like"))
            if groups is None:
                groups = split(m["vertices"], m["faces"])
                # Pieces that are closed by their faces alone are the same ones however the mesh bends.
                if all(closed(m["faces"], g) for g in groups):
                    self._whole[mesh] = groups
            self._shapes[mesh] = [Shape(m["vertices"], m["faces"], m["slots"], g) for g in groups]
        return self._shapes[mesh]

    def pieces(self, n=None):
        n = self.first if n is None else n
        if n not in self._pieces:
            self._pieces[n] = [Piece(s, o["matrix"], o, i) for i, o in enumerate(self.frame(n)["objects"])
                               for s in self.shapes(o["mesh"])]
        return self._pieces[n]

    def solid(self, n=None):
        """Every closed piece together, for asking whether a point is inside anything."""
        s = geometry.Solid([])
        for p in self.pieces(n):
            if p.shape.closed:
                s.pieces.append(p.solid())
                s.names.append(p.name)
            else:
                s.open_pieces += 1
        return s

    def camera(self, n=None):
        return self.frame(n)["camera"]

    def lights(self, n=None):
        return [l for l in self.frame(n)["lights"] if (l.get("strength") or 0) > 0]


# --- For the first seventeen tasks' checks -----------------------------------

def watts(kind, strength):
    """The power a start scene's light has in its .blend, for its strength in the .omablend: about as bright from
    a few units away. tools/to_blend.py writes it, and a light of the start is known again by it."""
    return strength * {"sun": 1.0, "point": 40.0, "spot": 40.0, "area": 60.0}[kind]


class NeutralDescriber:
    """The neutral form as score.py's older checks read a scene: the fields of `describe` they use, made here."""

    def __init__(self, path, frames=(), omablend=None, blender=None):
        self.scene, self.omablend, self.blender, self.frames = path, omablend, blender, frames
        self.cache, self._neutral, self._solid = {}, None, None

    def beside(self, path):
        """The task's start scene. The two arms' start files hold the same scene (a test says so), and the checks
        name its objects by their place in the .omablend, so that one is read for both; only the lights' strength
        is in each program's own unit."""
        start = NeutralDescriber(path, self.frames, self.omablend, self.blender)
        if self.scene.endswith(".blend"):
            for frame in start.neutral.data["frames"].values():
                for l in frame["lights"]:
                    l["strength"] = watts(l["kind"], l["strength"])
        return start

    @property
    def neutral(self):
        if self._neutral is None:
            self._neutral = Scene(read(self.scene, self.frames, self.omablend, self.blender))
        return self._neutral

    def solid(self):
        if self._solid is None:
            self._solid = self.neutral.solid()
        return self._solid

    def get(self, frame=None):
        if frame not in self.cache:
            s = self.neutral
            now = s.frame(frame)
            by_object = {}
            for p in s.pieces(frame):
                part = {"min": p.min, "max": p.max, "size": p.size, "center": p.center}
                if p.volume is not None:
                    part["volume"] = p.volume
                by_object.setdefault(p.index, []).append(part)
            flat = {i for i, parts in by_object.items() if all(min(q["size"]) < 1e-6 for q in parts)}
            objects = [{"index": o.get("place", i), "name": o["name"], "kind": "plane" if i in flat else "mesh",
                        "visible": True, "parts": by_object.get(i, []),
                        "material": {"color": "#%02x%02x%02x" % tuple(max(0, min(255, round(255 * c)))
                                                                    for c in o["materials"][0]["color"])}}
                       for i, o in enumerate(now["objects"])]
            n = len(objects)
            lights = [dict(l, index=l.get("place", n + i), visible=True) for i, l in enumerate(now["lights"])]
            objects += [{"index": l["index"], "name": l["name"], "kind": l["kind"], "visible": True, "parts": [],
                         "position": l["position"]} for l in lights]
            c = now["camera"]
            camera = dict(c, basis=[c["right"], c["up"], c["back"]], fieldOfView=c.get("fovY", 50)) if c else None
            self.cache[frame] = {"ok": True, "frame": s.first if frame is None else frame, "objects": objects,
                                 "lights": lights, "camera": camera, "render": s.data["render"],
                                 "animation": {"first": s.first, "last": s.last, "fps": s.fps}}
        return self.cache[frame]


def parse_frames(text):
    out = []
    for bit in (text or "").split(","):
        if bit:
            a, _, b = bit.partition("-")
            out += range(int(a), int(b or a) + 1)
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("scene")
    p.add_argument("out")
    p.add_argument("--frames", help="such as 1,12,40-60; the first is always there")
    p.add_argument("--omablend")
    p.add_argument("--blender")
    args = p.parse_args()
    try:
        data = read(args.scene, parse_frames(args.frames), args.omablend, args.blender)
    except Unreadable as e:
        print(e, file=sys.stderr)
        return 1
    with open(args.out, "w") as f:
        json.dump(data, f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
