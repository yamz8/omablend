"""Write an .omablend scene as the benchmark's neutral form (see bench/neutral.py), through `omablend`'s own
`describe` (where everything is at each frame) and `export` to OBJ (every evaluated mesh, at rest).

OBJ holds world coordinates at rest, so each mesh is first taken back into its object's own space by the
rest pose in the file, and then placed by the pose describe gives at each frame. Where a shape itself may
change over time (a Boolean or a recipe in an animated scene) the scene is posed as at the frame and
exported again. Each result is checked against describe's own bounds, and a disagreement is an error
rather than a wrong score.
"""

import copy
import json
import math
import os
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor

AGREE = 0.002


class ExportError(Exception):
    pass


def run(args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=300)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise ExportError("could not run %s: %s" % (args[0], e))
    if result.returncode != 0:
        raise ExportError("%s failed: %s" % (args[1], result.stderr.strip() or result.stdout.strip()))
    return result.stdout


# --- Small matrices: three rows of four ---------------------------------------

def pose(position, rotation, scale):
    """The matrix of a place, a turn (about Z, then X, then Y) and a size."""
    rx, ry, rz = (math.radians(a) for a in rotation)
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    turn = [[cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx], [cx * sz, cx * cz, -sx],
            [-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx]]
    return [[turn[r][c] * scale[c] for c in range(3)] + [position[r]] for r in range(3)]


def apply(m, p):
    return [m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] for r in range(3)]


def unpose(position, rotation, scale, p):
    turn = pose([0, 0, 0], rotation, [1, 1, 1])
    d = [p[k] - position[k] for k in range(3)]
    return [(turn[0][c] * d[0] + turn[1][c] * d[1] + turn[2][c] * d[2]) / (scale[c] or 1e-9) for c in range(3)]


# --- OBJ ---------------------------------------------------------------------

def read_obj(path):
    """Each group: its name, world vertices, faces and the material name of each face."""
    positions, groups, using = [], [], None
    with open(path) as f:
        for line in f:
            if line.startswith("o "):
                groups.append({"name": line[2:].rstrip("\n"), "faces": [], "uses": []})
            elif line.startswith("v "):
                positions.append([float(x) for x in line.split()[1:4]])
            elif line.startswith("usemtl "):
                using = line[7:].rstrip("\n")
            elif line.startswith("f ") and groups:
                groups[-1]["faces"].append([int(t.split("/")[0]) - 1 for t in line.split()[1:]])
                groups[-1]["uses"].append(using)
    for g in groups:
        used = sorted({v for face in g["faces"] for v in face})
        local = {v: i for i, v in enumerate(used)}
        g["vertices"] = [positions[v] for v in used]
        g["faces"] = [[local[v] for v in face] for face in g["faces"]]
    return groups


def read_mtl(path):
    out, now = {}, None
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                word, _, rest = line.strip().partition(" ")
                if word == "newmtl":
                    now = out.setdefault(rest, {})
                elif now is not None and word in ("Kd", "Pr", "Pm"):
                    now[word] = [float(x) for x in rest.split()]
    return out


def hexed(color):
    c = (color or "#ffffff").lstrip("#")
    return [int(c[i:i + 2], 16) / 255 for i in (0, 2, 4)]


def neutral_material(m, name):
    return {"name": name, "color": hexed(m.get("color")), "metallic": m.get("metallic", 0) or 0,
            "roughness": m.get("roughness", 0.6), "transmission": m.get("transmission", 0) or 0,
            "emission": m.get("emission", 0) or 0, "textured": bool(m.get("texture"))}


def materials_of(obj):
    """The object's own material and then its parts', as describe has them at a frame."""
    own = neutral_material(obj.get("material") or {}, None)
    return [own] + [neutral_material(m, m["name"]) for m in obj.get("materials") or [] if m.get("name") is not None]


def slot_of(obj, uses, mtl):
    """Which of materials_of() an OBJ material name stands for: by name, or by look where a name was changed."""
    choices = materials_of(obj)
    if len(choices) == 1:
        return 0
    look = mtl.get(uses, {})

    def distance(i):
        m = choices[i]
        d = math.dist(m["color"], look.get("Kd", m["color"]))
        d += abs(m["roughness"] - look.get("Pr", [m["roughness"]])[0]) + abs(m["metallic"] - look.get("Pm", [m["metallic"]])[0])
        named = m["name"] is not None and (uses == m["name"] or uses.startswith(m["name"].replace(" ", "_")))
        return (round(d, 3), not named, i)
    return min(range(len(choices)), key=distance)


# --- The scene ---------------------------------------------------------------

LIGHTS = ("sun", "point", "spot", "area")


def is_mesh(o):
    return o.get("kind") not in LIGHTS + ("camera",)


def export_meshes(omablend, scene, described):
    """Every mesh object's mesh in its own space by its place in the scene, from an OBJ of the scene as it rests."""
    # Numbered names say which group is whose: a file refers to objects by id or place, never by name.
    numbered = copy.deepcopy(scene)
    for i, o in enumerate(numbered["objects"]):
        o["name"] = "bench%d" % i
    with tempfile.TemporaryDirectory() as tmp:
        path, out = os.path.join(tmp, "numbered.omablend"), os.path.join(tmp, "scene.obj")
        with open(path, "w") as f:
            json.dump(numbered, f)
        run([omablend, "export", path, out])
        groups = read_obj(out) if os.path.exists(out) else []
        mtl = read_mtl(os.path.join(tmp, "scene.mtl"))
    meshes = {}
    for g in groups:
        i = int(g["name"][len("bench"):])
        rest, slots = rest_of(scene["objects"][i]), {}
        for used in set(g["uses"]):
            slots[used] = slot_of(described["objects"][i], used, mtl)
        meshes[i] = {"vertices": [unpose(*rest, p) for p in g["vertices"]], "faces": g["faces"],
                     "slots": [slots[u] for u in g["uses"]]}
    return meshes


def rest_of(o):
    scale = o.get("scale", [1, 1, 1])
    return (o.get("position", [0, 0, 0]), o.get("rotation", [0, 0, 0]), scale)


def live(scene):
    """The objects whose shape may differ from frame to frame."""
    moving = any(o.get("tracks") or o.get("drives") or o.get("follow") for o in scene["objects"])
    return moving and any(m.get("type") in ("boolean", "recipe") and m.get("enabled", True)
                          for o in scene["objects"] for m in o.get("modifiers") or [])


def posed(scene, described):
    """The scene standing still as it is at one frame."""
    still = copy.deepcopy(scene)
    for o, d in zip(still["objects"], described["objects"]):
        for key in ("tracks", "drives", "follow"):
            o.pop(key, None)
        o["position"], o["rotation"], o["scale"] = d["position"], d["rotation"], d["scale"]
        if isinstance(o.get("numbers"), dict) and isinstance(d.get("numbers"), dict):
            o["numbers"] = {k: (v.get("value") if isinstance(v, dict) else v) for k, v in d["numbers"].items()}
    return still


def agrees(o, mesh, matrix):
    pts = [apply(matrix, p) for p in mesh["vertices"]]
    if not pts or not o.get("bounds"):
        return True
    span = max(1.0, max(o["bounds"]["size"]))
    return all(abs(min(p[k] for p in pts) - o["bounds"]["min"][k]) <= AGREE * span
               and abs(max(p[k] for p in pts) - o["bounds"]["max"][k]) <= AGREE * span for k in range(3))


def export(scene_path, frames, omablend):
    scene_path = os.path.abspath(scene_path)
    base = json.loads(run([omablend, "describe", scene_path, "--json"]))
    animation = base.get("animation") or {}
    first = animation.get("first", 1)
    with open(scene_path) as f:
        scene = json.load(f)
    if len(scene.get("objects", [])) != len(base["objects"]):
        raise ExportError("describe lists %d objects, the file %d" % (len(base["objects"]), len(scene.get("objects", []))))
    shared = None if live(scene) else export_meshes(omablend, scene, base)
    render = scene.get("render") or {}
    data = {"neutral": 1, "source": run([omablend, "--version"]).strip(), "first": first,
            "last": animation.get("last", 120), "fps": animation.get("fps", 24),
            "render": {"width": render.get("width", 1920), "height": render.get("height", 1080)},
            "frames": {}, "meshes": [], "notes": []}
    known = {}
    wanted = sorted(set(frames or [first]) | {first})

    def described(f):
        return base if f == base.get("frame", first) else json.loads(run([omablend, "describe", scene_path, "--json", "--frame", str(f)]))
    with ThreadPoolExecutor(2) as pool:
        poses = dict(zip(wanted, pool.map(described, wanted)))
    for f in wanted:
        now = poses[f]
        meshes = shared
        if meshes is None:
            meshes = export_meshes(omablend, posed(scene, now), now)
        objects = []
        for o in now["objects"]:
            if not is_mesh(o) or not o.get("visible", True):
                continue
            mesh = meshes.get(o["index"])
            if mesh is None:
                if o.get("faces"):
                    raise ExportError("the export leaves out %r, which can be seen" % o["name"])
                continue
            if not mesh["faces"]:
                continue
            matrix = pose(o["position"], o["rotation"], o["scale"])
            if not agrees(o, mesh, matrix):
                raise ExportError("%r at frame %d is not where describe has it" % (o["name"], f))
            key = (o["index"], None if shared is not None else json.dumps(mesh))
            if key not in known:
                known[key] = len(data["meshes"])
                data["meshes"].append(mesh)
            objects.append({"name": o["name"], "place": o["index"], "mesh": known[key], "matrix": matrix, "materials": materials_of(o)})
        lights = [{"name": l["name"], "place": l["index"], "kind": l["kind"], "position": l["position"], "direction": l.get("direction"),
                   "color": hexed(l.get("color")), "strength": l.get("strength") or 0}
                  for l in now.get("lights", []) if l.get("visible", True)]
        camera, c = None, now.get("camera")
        if c:
            m = pose([0, 0, 0], c["rotation"], [1, 1, 1])
            camera = {"name": c.get("name"), "position": c["position"], "right": [m[r][0] for r in range(3)],
                      "up": [m[r][1] for r in range(3)], "back": [m[r][2] for r in range(3)],
                      "fovY": c["fieldOfView"], "near": (c.get("clip") or [0.05])[0]}
        data["frames"][str(f)] = {"objects": objects, "lights": lights, "camera": camera}
    return data
