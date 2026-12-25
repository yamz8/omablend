"""Write a tools/model.py scene as a .blend, inside Blender: see model.py, which runs this.

Everything is made the way a Blender scene has it, so that an agent who opens a start scene finds nothing odd:
Z up, shapes upright in their own space, plain rotations, parents with their inverse, keys on F-curves, array
modifiers, a Principled material for each object. (x, y, z) here is (x, -z, y) there.
"""

import json
import math
import sys

import bpy
from mathutils import Euler, Matrix, Vector


def place(p):
    return (p[0], -p[2], p[1])


def size(s):
    return (s[0], s[2], s[1])


def turn(r):
    """About Z, then X, then Y with Y up is about -Y, then X, then Z with Z up: Blender's order YXZ."""
    return (math.radians(r[0]), -math.radians(r[2]), math.radians(r[1]))


def level_turn(r):
    """The same for a camera or a light, which looks along its own -Z in both: its tilt starts a quarter turn up."""
    if abs(r[2]) > 1e-9:
        raise ValueError("a camera that rolls while it turns is not written")
    return (math.radians(r[0] + 90), 0.0, math.radians(r[1]))


def linear(hexed):
    c = [int(hexed[i:i + 2], 16) / 255 for i in (1, 3, 5)]
    return [v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in c] + [1.0]


def mesh_of(o):
    mesh = bpy.data.meshes.new(o["name"])
    mesh.from_pydata([place(v) for v in o["vertices"]], [], o["faces"])
    if o["kind"] in ("sphere", "torus"):
        mesh.shade_smooth()
    m = o["material"]
    mat = bpy.data.materials.new(o["name"])
    mat.use_nodes = True
    shader = next(n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    shader.inputs["Base Color"].default_value = linear(m["color"])
    shader.inputs["Metallic"].default_value = m["metallic"]
    shader.inputs["Roughness"].default_value = m["roughness"]
    shader.inputs["Transmission Weight"].default_value = m["transmission"]
    shader.inputs["Emission Color"].default_value = linear(m["color"]) if m["emission"] else (1, 1, 1, 1)
    shader.inputs["Emission Strength"].default_value = m["emission"]
    # The solid view shows this one.
    mat.diffuse_color = linear(m["color"])
    mesh.materials.append(mat)
    return mesh


def light_of(o):
    lamp = bpy.data.lights.new(o["name"], o["kind"].upper())
    lamp.energy = o["watts"]
    lamp.color = linear(o["color"])[:3]
    if o["kind"] == "spot":
        lamp.spot_size = math.radians(o["angle"])
    return lamp


def camera_of(o):
    cam = bpy.data.cameras.new(o["name"])
    cam.sensor_fit = "VERTICAL"
    cam.angle_y = math.radians(o["fov"])
    return cam


def skeleton_of(model, collection):
    """The model's bones as one armature, and the bone's name for each one's place in the list."""
    bones = {i: o for i, o in enumerate(model["objects"]) if o["kind"] == "bone"}
    if not bones:
        return None, {}

    def stands(position, rotation):
        return Matrix.Translation(place(position)) @ Euler(turn(rotation), "YXZ").to_matrix().to_4x4()
    data = bpy.data.armatures.new("Skeleton")
    ob = bpy.data.objects.new("Skeleton", data)
    collection.objects.link(ob)
    bpy.context.view_layer.objects.active = ob
    bpy.ops.object.mode_set(mode="EDIT")
    names = {}
    kinds = {kind for o in bones.values() for keys in o["keys"].values() for _, _, kind in keys}
    if len(kinds) > 1 or kinds - {"linear", "constant"}:
        raise ValueError("a skeleton's keys are all linear or all constant here, not %s" % sorted(kinds))
    held = kinds == {"constant"}
    for i, o in bones.items():
        b, rest = data.edit_bones.new(o["name"]), stands(o["position"], o["rotation"])
        b.head, b.tail = rest.translation, rest @ Vector((0, 0, o["length"]))
        names[i] = b.name
    bpy.ops.object.mode_set(mode="OBJECT")
    for i, o in bones.items():
        b, back = ob.pose.bones[names[i]], stands(o["position"], o["rotation"]).inverted()
        b.rotation_mode, before = "QUATERNION", None
        at = {c: {f: v for f, v, _ in keys} for c, keys in o["keys"].items()}
        for f in sorted(set().union(*at.values())):
            # Both channels are keyed at the same frames, or one of them never.
            now = stands(at.get("position", {}).get(f, o["position"]), at.get("rotation", {}).get(f, o["rotation"]))
            b.matrix = now @ back @ b.bone.matrix_local
            if before is not None:
                b.rotation_quaternion.make_compatible(before)
            before = b.rotation_quaternion.copy()
            b.keyframe_insert("location", frame=f)
            b.keyframe_insert("rotation_quaternion", frame=f)
    if ob.animation_data:
        for curve in curves_of(ob):
            for p in curve.keyframe_points:
                # Bones are posed at every frame or held from one key to the next; a smooth key would need its handles set.
                p.interpolation = "CONSTANT" if held else "LINEAR"
    return ob, names


def curves_of(ob):
    """Every F-curve of an object's action."""
    out = []
    for layer in ob.animation_data.action.layers:
        for strip in layer.strips:
            for bag in strip.channelbags:
                out += list(bag.fcurves)
    return out


def ease(keys, value_of, curve):
    """Give a curve's keys the easing asked for; "smooth" is Blender's own flat-ended curve wherever that is flat."""
    points = curve.keyframe_points
    for p, (_, _, kind) in zip(points, keys):
        p.interpolation = {"smooth": "BEZIER", "linear": "LINEAR", "constant": "CONSTANT"}[kind]
        p.handle_left_type = p.handle_right_type = "AUTO_CLAMPED"
    curve.update()
    if any(kind != "linear" and abs(p.handle_right[1] - p.co[1]) > 1e-5 for p, (_, _, kind) in zip(points, keys)):
        for i, p in enumerate(points):
            before = (p.co[0] - points[i - 1].co[0]) / 3 if i else 1
            after = (points[i + 1].co[0] - p.co[0]) / 3 if i + 1 < len(points) else 1
            p.handle_left_type = p.handle_right_type = "FREE"
            p.handle_left = (p.co[0] - before, p.co[1])
            p.handle_right = (p.co[0] + after, p.co[1])
            p.handle_left_type = p.handle_right_type = "ALIGNED"
        curve.update()


def main():
    source, out = sys.argv[sys.argv.index("--") + 1:]
    with open(source) as f:
        model = json.load(f)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.frame_start, scene.frame_end, scene.render.fps = model["first"], model["last"], model["fps"]
    scene.render.resolution_x, scene.render.resolution_y = model["width"], model["height"]
    made, rests = [], []
    skeleton, bones = skeleton_of(model, scene.collection)
    for o in model["objects"]:
        kind = o["kind"]
        if kind == "bone":
            made.append(skeleton)
            continue
        data = camera_of(o) if kind == "camera" else light_of(o) if "watts" in o else mesh_of(o)
        ob = bpy.data.objects.new(o["name"], data)
        scene.collection.objects.link(ob)
        ob.location = place(o["position"])
        # Shapes were turned upright with their vertices; a camera and a light look along their own -Z in both
        # programs, so theirs takes the quarter turn between the two worlds.
        if kind == "camera" or "watts" in o:
            r = Euler(turn(o["rotation"]), "YXZ").to_matrix() @ Matrix.Rotation(math.radians(90), 3, "X")
            ob.rotation_euler = r.to_euler("XYZ")
        elif "rotation" in o["keys"] or sum(abs(a) > 1e-9 for a in o["rotation"]) > 1:
            if "rotation" in o["keys"]:
                ob.rotation_mode = "YXZ"
                ob.rotation_euler = turn(o["rotation"])
            else:
                ob.rotation_euler = Euler(turn(o["rotation"]), "YXZ").to_matrix().to_euler("XYZ")
        else:
            ob.rotation_euler = turn(o["rotation"])
        ob.scale = size(o.get("scale", [1, 1, 1]))
        for count, offset in o.get("arrays", []):
            m = ob.modifiers.new("Array", "ARRAY")
            m.count = count
            m.use_relative_offset, m.use_constant_offset = False, True
            m.constant_offset_displace = [a / b for a, b in zip(place(offset), ob.scale)]
        for b, weights in o.get("skin", []):
            group = ob.vertex_groups.new(name=bones[b])
            for v, w in enumerate(weights):
                if w > 0:
                    group.add([v], w, "REPLACE")
        if o.get("skin"):
            ob.modifiers.new("Armature", "ARMATURE").object = skeleton
        if kind == "camera":
            scene.camera = ob
        made.append(ob)
    bpy.context.view_layer.update()
    rests = [ob.matrix_world.copy() for ob in made]
    for o, ob in zip(model["objects"], made):
        if o["parent"] is not None:
            ob.parent = made[o["parent"]]
            ob.matrix_parent_inverse = rests[o["parent"]].inverted()
    for o, ob in zip(model["objects"], made):
        if o["kind"] == "bone":
            continue
        for channel, keys in o["keys"].items():
            path = {"position": "location", "rotation": "rotation_euler", "scale": "scale"}[channel]
            as_here = {"position": place, "rotation": turn, "scale": size}[channel]
            if channel == "rotation" and (o["kind"] == "camera" or "watts" in o):
                as_here = level_turn
            for frame, value, _ in keys:
                setattr(ob, path, as_here(value))
                ob.keyframe_insert(path, frame=frame)
            for curve in curves_of(ob):
                if curve.data_path == path:
                    ease(keys, as_here, curve)
    scene.frame_set(model["first"])
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=out, compress=True)


main()
