#!/usr/bin/env python3
"""A stand-in for `omablend describe --json`, built from commands that exist today.

`describe` is being written while this benchmark is; until it lands, this
script lets the scorer be checked end to end against real scenes. It reads the
scene file itself for the transforms, lights, camera and keys, poses every
animated object at the frame asked for (constant, linear and smooth eases as
src/animation.cpp has them), writes that pose to a temporary scene with no
tracks, and asks `omablend export` for an OBJ of it, whose groups are each mesh
object with its modifiers and transform applied. The connected pieces of each
group are the object's "parts".

It prints the subset of describe's contract the scorer reads, plus
"standin": true, and nothing the contract doesn't promise (so the scorer's
fallbacks for what describe may not give, such as the render size, are what
it is tested with). It does not do what the real command will: it does not carry
children with an animated parent (it refuses such a scene rather than get it
wrong), and it fills none of the per-object relations (onFloor, restsOn,
inCameraView) nor "relations", because the scorer computes those itself.

    standin_describe.py <scene.omablend> [--frame n] [--omablend path]
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_OMABLEND = os.path.normpath(os.path.join(HERE, "..", "..", "build", "omablend"))
NON_MESH = {"sun", "point", "spot", "camera"}
POSE_CHANNELS = {"position", "rotation", "scale", "visible"}


def smooth(t):
    return t * t * (3 - 2 * t)


def value_at(keys, frame):
    """The value of one track at a frame, as src/animation.cpp evaluates it."""
    if frame <= keys[0]["frame"]:
        return keys[0]["value"]
    if frame >= keys[-1]["frame"]:
        return keys[-1]["value"]
    for a, b in zip(keys, keys[1:]):
        if a["frame"] <= frame <= b["frame"]:
            ease = a.get("ease", "smooth")
            if ease == "constant" or frame == a["frame"]:
                return a["value"]
            t = (frame - a["frame"]) / (b["frame"] - a["frame"])
            if ease == "smooth":
                t = smooth(t)
            if isinstance(a["value"], list):
                return [x + (y - x) * t for x, y in zip(a["value"], b["value"])]
            return a["value"] + (b["value"] - a["value"]) * t
    return keys[-1]["value"]


def pose(scene, frame):
    """The scene with every object's rest pose set to how it is shown at frame."""
    objects = scene.get("objects", [])
    animated = set()
    for i, obj in enumerate(objects):
        for track in obj.get("tracks", []):
            if track["channel"] in POSE_CHANNELS:
                animated.add(i)
    for i, obj in enumerate(objects):
        if obj.get("parent") in animated:
            raise SystemExit("standin_describe: object %d is a child of an animated object; "
                             "the stand-in does not carry children, use the real describe" % i)
    posed = json.loads(json.dumps(scene))
    for obj in posed.get("objects", []):
        for track in obj.pop("tracks", []):
            channel = track["channel"]
            if channel not in POSE_CHANNELS:
                continue
            value = value_at(track["keys"], frame)
            if channel == "visible":
                obj["visible"] = bool(round(value))
            else:
                obj[channel] = value
    return posed


def run(omablend, *args):
    result = subprocess.run([omablend, *args], capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit("standin_describe: omablend %s failed: %s" % (args[0], result.stderr.strip()))
    return result.stdout


def parse_obj(path):
    """Each "o" group of the OBJ as a list of vertex positions and faces (0-based, global)."""
    vertices, groups = [], []
    with open(path) as f:
        for line in f:
            if line.startswith("o "):
                groups.append({"name": line[2:].strip(), "faces": []})
            elif line.startswith("v "):
                vertices.append([float(x) for x in line.split()[1:4]])
            elif line.startswith("f ") and groups:
                groups[-1]["faces"].append([int(tok.split("/")[0]) - 1 for tok in line.split()[1:]])
    return vertices, groups


def box(points):
    lo = [min(p[k] for p in points) for k in range(3)]
    hi = [max(p[k] for p in points) for k in range(3)]
    return {"min": lo, "max": hi, "size": [hi[k] - lo[k] for k in range(3)],
            "center": [(hi[k] + lo[k]) / 2 for k in range(3)]}


def parts_of(vertices, faces):
    """Bounds of each connected piece: faces sharing a vertex are one piece."""
    parent = {}

    def find(v):
        while parent.setdefault(v, v) != v:
            parent[v] = parent[parent[v]]
            v = parent[v]
        return v

    for face in faces:
        for v in face[1:]:
            a, b = find(face[0]), find(v)
            if a != b:
                parent[a] = b
    pieces = {}
    for v in parent:
        pieces.setdefault(find(v), []).append(vertices[v])
    boxes = [box(points) for points in pieces.values()]
    boxes.sort(key=lambda b: tuple(round(c, 6) for c in b["center"]))
    return boxes


def describe(path, frame=None, omablend=DEFAULT_OMABLEND):
    with open(path) as f:
        scene = json.load(f)
    run(omablend, "check", path, "--json")
    animation = {"first": 1, "last": 120, "fps": 24}
    animation.update(scene.get("animation", {}))
    if frame is None:
        frame = animation["first"]
    posed = pose(scene, frame)
    objects = posed.get("objects", [])
    meshes = [i for i, o in enumerate(objects) if o.get("kind") not in NON_MESH]
    groups, vertices = [], []
    if meshes:
        with tempfile.TemporaryDirectory() as tmp:
            scene_path = os.path.join(tmp, "posed.omablend")
            with open(scene_path, "w") as f:
                json.dump(posed, f)
            obj_path = os.path.join(tmp, "posed.obj")
            run(omablend, "export", scene_path, obj_path, "--json")
            vertices, groups = parse_obj(obj_path)
    if len(groups) != len(meshes):
        raise SystemExit("standin_describe: the OBJ has %d groups for %d mesh objects" % (len(groups), len(meshes)))
    group_of = dict(zip(meshes, groups))

    out_objects, lights, camera = [], [], None
    cameras = [i for i, o in enumerate(objects) if o.get("kind") == "camera"]
    active = next((i for i in cameras if objects[i].get("camera", {}).get("active")), cameras[0] if cameras else None)
    animated_count = sum(1 for o in scene.get("objects", []) if o.get("tracks"))
    all_points = []
    for i, o in enumerate(objects):
        ref = {"index": i, "name": o.get("name", "")}
        entry = {
            "index": i, "name": o.get("name", ""), "kind": o.get("kind"),
            "parent": None if o.get("parent") is None else {"index": o["parent"], "name": objects[o["parent"]].get("name", "")},
            "visible": o.get("visible", True),
            "position": o.get("position", [0, 0, 0]), "rotation": o.get("rotation", [0, 0, 0]),
            "scale": o.get("scale", [1, 1, 1]) if o.get("kind") not in NON_MESH else [1, 1, 1],
            "bounds": None, "parts": [],
            "animated": bool(scene["objects"][i].get("tracks")),
        }
        if i in group_of:
            g = group_of[i]
            used = sorted({v for face in g["faces"] for v in face})
            points = [vertices[v] for v in used]
            entry["bounds"] = box(points) if points else None
            entry["parts"] = parts_of(vertices, g["faces"])
            entry["vertices"], entry["faces"] = len(used), len(g["faces"])
            entry["material"] = {"color": o.get("color", "#b8bcc4"), "metallic": o.get("metallic", 0),
                                 "roughness": o.get("roughness", 0.6), "emission": o.get("emission", 0),
                                 "shading": o.get("shading", "auto")}
            entry["modifiers"] = o.get("modifiers", [])
            if entry["visible"]:
                all_points += points
        if o.get("kind") in {"sun", "point", "spot"} and entry["visible"]:
            lights.append({"index": i, "name": ref["name"], "kind": o["kind"],
                           "strength": o.get("light", {}).get("strength", 1 if o["kind"] == "sun" else 10)})
        if i == active:
            camera = dict(ref, position=entry["position"], rotation=entry["rotation"],
                          fieldOfView=o.get("camera", {}).get("fov", 50))
        out_objects.append(entry)
    return {
        "ok": True, "standin": True, "file": os.path.abspath(path), "frame": frame,
        "units": "scene units; Y is up",
        "bounds": box(all_points) if all_points else None,
        "objects": out_objects, "camera": camera, "lights": lights,
        "animation": {"first": animation["first"], "last": animation["last"], "fps": animation["fps"],
                      "animatedObjects": animated_count},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("scene")
    parser.add_argument("--frame", type=int)
    parser.add_argument("--omablend", default=os.environ.get("OMABLEND", DEFAULT_OMABLEND))
    args = parser.parse_args()
    json.dump(describe(args.scene, args.frame, args.omablend), sys.stdout, indent=1)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
