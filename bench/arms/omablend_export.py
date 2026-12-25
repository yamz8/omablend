"""Write an .omablend scene as the benchmark's neutral form (see bench/neutral.py), through `omablend`'s own
`describe` (where everything is at each frame) and `export` to OBJ (every evaluated mesh, at rest).

OBJ holds world coordinates at rest, so each mesh is first taken back into its object's own space by the
rest pose in the file, and then placed by the pose describe gives at each frame. Where a shape itself may
change over time (a Boolean, a recipe or a shape key in an animated scene) the scene is posed as at the frame
and exported again. An export has a mesh with bones as it is at rest, so what a skin does to it is worked out
here (skinned()), from the weights the file holds and the bones' poses that describe gives. Each result is checked against describe's own bounds, and a disagreement is an error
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


# A mesh that bends is written anew for every frame. More points than this in all would not fit the scorer's memory,
# and are refused with a sentence rather than by the system (blender_export.py has the same limit).
MOST_BENDING = 2500000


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


def times(a, b):
    return [[a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (a[r][3] if c == 3 else 0) for c in range(4)] for r in range(3)]


def inverse(m):
    a, b, c = m[0][:3], m[1][:3], m[2][:3]
    rows = [[b[1] * c[2] - b[2] * c[1], a[2] * c[1] - a[1] * c[2], a[1] * b[2] - a[2] * b[1]],
            [b[2] * c[0] - b[0] * c[2], a[0] * c[2] - a[2] * c[0], a[2] * b[0] - a[0] * b[2]],
            [b[0] * c[1] - b[1] * c[0], a[1] * c[0] - a[0] * c[1], a[0] * b[1] - a[1] * b[0]]]
    det = a[0] * rows[0][0] + a[1] * rows[1][0] + a[2] * rows[2][0]
    if abs(det) < 1e-18:
        raise ExportError("something a skin follows is scaled to nothing")
    rows = [[v / det for v in row] for row in rows]
    return [row + [-sum(row[k] * m[k][3] for k in range(3))] for row in rows]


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


# --- Skins -------------------------------------------------------------------

def bends(o):
    """The place of the skin that shapes an object among its modifiers, or None."""
    return next((i for i, m in enumerate(o.get("modifiers") or []) if m.get("type") == "skin" and m.get("enabled", True)), None)


def unbent(scene):
    """The scene with each skin, and what comes after it, taken off: the meshes as the bones find them."""
    out = copy.deepcopy(scene)
    for o in out["objects"]:
        k = bends(o)
        if k is not None:
            o["modifiers"] = [m for m in o["modifiers"][:k] if m.get("enabled", True)]
    return out


def mesh_in(scene, o):
    return scene["meshes"][o["mesh"]] if isinstance(o.get("mesh"), str) else o["mesh"]


def weights_of(omablend, scene):
    """For each object with a skin, by its place, the bones that hold each point of its mesh and how much: at most
    four of them, 1 in all. Modifiers before the skin carry the weights along, so those are applied first."""
    bare = unbent(scene)
    skinned_ones = [i for i, o in enumerate(scene["objects"]) if bends(o) is not None]
    ops = [{"op": "modifier", "object": i, "index": len(bare["objects"][i]["modifiers"]) - 1, "apply": True}
           for i in skinned_ones if bare["objects"][i]["modifiers"]]
    if ops:
        with tempfile.TemporaryDirectory() as tmp:
            path, todo = os.path.join(tmp, "bare.omablend"), os.path.join(tmp, "ops.json")
            for where, what in ((path, bare), (todo, ops)):
                with open(where, "w") as f:
                    json.dump(what, f)
            run([omablend, "edit", path, "--ops", todo])
            with open(path) as f:
                bare = json.load(f)
    out = {}
    for i in skinned_ones:
        o = scene["objects"][i]
        skin, mesh = o["modifiers"][bends(o)], mesh_in(bare, bare["objects"][i])
        values = {a["name"]: a["values"] for a in mesh.get("attributes", []) if a.get("on") == "point" and "values" in a}
        # The export leaves out the points no face uses.
        used = sorted({v for face in mesh["faces"] for v in face})
        held = []
        for v in used:
            most = sorted(((values[b["weights"]][v], -n) for n, b in enumerate(skin["bones"]) if b["weights"] in values
                           and values[b["weights"]][v] > 0), reverse=True)[:4]
            total = sum(w for w, _ in most)
            held.append([(-n, w / total) for w, n in most])
        out[i] = {"held": held, "bones": [b["bone"] for b in skin["bones"]], "volume": skin.get("method") == "volume",
                  "after": o["modifiers"][bends(o) + 1:]}
    return out


def ways_of(scene, now, i, bones):
    """What each bone of object i's skin does at a frame, from rest, in the object's own space."""
    place = {o.get("id"): n for n, o in enumerate(scene["objects"])}

    def shown(n):
        o = now["objects"][n]
        return pose(o["position"], o["rotation"], o["scale"])
    into, rest, out = inverse(shown(i)), pose(*rest_of(scene["objects"][i])), []
    for b in bones:
        n = place.get(b)
        out.append([[float(r == c) for c in range(4)] for r in range(3)] if n is None else
                   times(times(into, shown(n)), times(inverse(pose(*rest_of(scene["objects"][n]))), rest)))
    return out


def quaternion(m):
    t = m[0][0] + m[1][1] + m[2][2]
    if t > max(m[0][0], m[1][1], m[2][2]):
        q = [m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1], 1 + t]
    else:
        i = max(range(3), key=lambda k: m[k][k])
        j, k = (i + 1) % 3, (i + 2) % 3
        q = [0.0] * 4
        q[i], q[j], q[k], q[3] = 1 + m[i][i] - m[j][j] - m[k][k], m[i][j] + m[j][i], m[i][k] + m[k][i], m[k][j] - m[j][k]
    n = math.sqrt(sum(c * c for c in q))
    return [c / n for c in q]


def hamilton(a, b):
    return [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]]


def skinned(points, skin, ways, scale):
    """The points as the bones move them: the mean of where each bone would put a point, or for a skin that keeps
    its volume the mean of the motions as dual quaternions (Kavan et al. 2007), taken at the size it is drawn."""
    out = []
    if not skin["volume"]:
        for p, held in zip(points, skin["held"]):
            to = [0.0, 0.0, 0.0]
            for b, w in held:
                m = ways[b]
                for r in range(3):
                    to[r] += w * (m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3])
            out.append(to if held else list(p))
        return out
    drawn = [[ways[b][r][c] * scale[r] / (scale[c] if c < 3 else 1) for c in range(4)] for b in range(len(ways)) for r in range(3)]
    drawn = [drawn[i:i + 3] for i in range(0, len(drawn), 3)]
    motions = []
    for m in drawn:
        if any(abs(sum(m[r][a] * m[r][b] for r in range(3)) - (a == b)) > 1e-3 for a in range(3) for b in range(3)):
            raise ExportError("a skin that keeps its volume follows a bone that is scaled, which this can't read")
        q = quaternion(m)
        motions.append((q, [c / 2 for c in hamilton([m[0][3], m[1][3], m[2][3], 0], q)]))
    for p, held in zip(points, skin["held"]):
        if not held:
            out.append(list(p))
            continue
        first, q, d = motions[held[0][0]][0], [0.0] * 4, [0.0] * 4
        for b, w in held:
            if sum(x * y for x, y in zip(first, motions[b][0])) < 0:
                w = -w
            q = [x + w * y for x, y in zip(q, motions[b][0])]
            d = [x + w * y for x, y in zip(d, motions[b][1])]
        n, back = sum(c * c for c in q), [-q[0], -q[1], -q[2], q[3]]
        turned = hamilton(hamilton(q, [p[k] * scale[k] for k in range(3)] + [0]), back)
        moved = hamilton(d, back)
        out.append([(turned[k] + 2 * moved[k]) / n / scale[k] for k in range(3)])
    return out


def bent(omablend, scene, now, meshes, skins):
    """The meshes at a frame with their skins' work done, given them without."""
    out, after = dict(meshes), {}
    for i, skin in skins.items():
        if i not in meshes:
            continue
        mesh, scale = meshes[i], now["objects"][i]["scale"]
        if len(mesh["vertices"]) != len(skin["held"]):
            raise ExportError("the weights of %r don't fit its mesh" % now["objects"][i]["name"])
        points = skinned(mesh["vertices"], skin, ways_of(scene, now, i, skin["bones"]), scale)
        out[i] = dict(mesh, vertices=points)
        if any(m.get("enabled", True) for m in skin["after"]):
            after[i] = dict(kind="mesh", mesh={"vertices": points, "faces": mesh["faces"]}, modifiers=skin["after"])
    if after:
        # Modifiers after the skin work on the bent mesh, so the program is asked for what they make of it.
        still = posed(scene, now)
        for i, o in enumerate(still["objects"]):
            if i in after:
                o.pop("shapes", None)
                o.update(after[i])
        made = export_meshes(omablend, still, now)
        out.update({i: made[i] for i in after if i in made})
    return out


def rest_of(o):
    scale = o.get("scale", [1, 1, 1])
    return (o.get("position", [0, 0, 0]), o.get("rotation", [0, 0, 0]), scale)


def live(scene):
    """Whether a shape may differ from frame to frame by more than a skin."""
    moving = any(o.get("tracks") or o.get("drives") or o.get("follow") for o in scene["objects"])
    if any(t.get("channel", "").startswith("shape.") for o in scene["objects"] for t in o.get("tracks") or []) \
            or moving and any(not isinstance(w, (int, float)) for o in scene["objects"] for w in (o.get("shapes") or {}).values()):
        return True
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
        if d.get("shapes"):
            o["shapes"] = {k: v["weight"] for k, v in d["shapes"].items()}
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
    skins = weights_of(omablend, scene) if any(bends(o) is not None for o in scene["objects"]) else {}
    shared = None if live(scene) else export_meshes(omablend, unbent(scene), base)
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
    bending = 0
    for f in wanted:
        now = poses[f]
        meshes = shared
        if meshes is None:
            meshes = export_meshes(omablend, unbent(posed(scene, now)), now)
        if skins:
            meshes = bent(omablend, scene, now, meshes, skins)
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
            still = shared is not None and o["index"] not in skins
            faced = None if still else id(mesh["faces"]) if shared is not None else json.dumps([mesh["faces"], mesh["slots"]])
            key = (o["index"], None if still else hash(tuple(map(tuple, mesh["vertices"]))), faced)
            if key not in known:
                # A mesh that only bends has the same faces all along, which are named rather than written again.
                like = known.setdefault(("faces", o["index"], faced), len(data["meshes"]))
                known[key] = len(data["meshes"])
                bending += like != known[key] and len(mesh["vertices"])
                if bending > MOST_BENDING:
                    raise ExportError("%r bends with too many points to be read at every frame" % o["name"])
                data["meshes"].append(mesh if like == known[key] else {"vertices": mesh["vertices"], "like": like})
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
