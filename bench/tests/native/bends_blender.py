"""A post that leans by a shape key and one that bends by a bone, for the benchmark's reader of .blend files."""

import math
import sys

import bpy

LEVELS = 9
points = [(x, y, 0.25 * i) for i in range(LEVELS) for x, y in ((-0.1, -0.1), (0.1, -0.1), (0.1, 0.1), (-0.1, 0.1))]
faces = [(3, 2, 1, 0), tuple(4 * LEVELS - 4 + i for i in range(4))]
for r in range(LEVELS - 1):
    faces += [(4 * r + i, 4 * r + (i + 1) % 4, 4 * r + 4 + (i + 1) % 4, 4 * r + 4 + i) for i in range(4)]

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.frame_start, scene.frame_end = 1, 11


def post(name, x):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(points, [], faces)
    ob = bpy.data.objects.new(name, mesh)
    ob.location.x = x
    scene.collection.objects.link(ob)
    return ob


shaped = post("Shaped", 6)
shaped.shape_key_add(name="Basis")
lean = shaped.shape_key_add(name="lean")
for v, p in zip(lean.data, points):
    v.co = (p[0] + 0.5 * p[2], p[1], p[2])
for frame, value in ((1, 0), (11, 1)):
    lean.value = value
    lean.keyframe_insert("value", frame=frame)

plain = post("Plain", 0)
rig = bpy.data.objects.new("Rig", bpy.data.armatures.new("Rig"))
scene.collection.objects.link(rig)
bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode="EDIT")
low, high = rig.data.edit_bones.new("Low"), rig.data.edit_bones.new("High")
low.head, low.tail, high.head, high.tail = (0, 0, 0), (0, 0, 1), (0, 0, 1), (0, 0, 2)
high.parent = low
bpy.ops.object.mode_set(mode="OBJECT")
for name, rows in (("Low", range(5)), ("High", range(5, LEVELS))):
    plain.vertex_groups.new(name=name).add([4 * r + i for r in rows for i in range(4)], 1, "REPLACE")
plain.modifiers.new("Armature", "ARMATURE").object = rig
bone = rig.pose.bones["High"]
bone.rotation_mode = "XYZ"
for frame, turn in ((1, 0), (11, 90)):
    bone.rotation_euler = (math.radians(turn), 0, 0)
    bone.keyframe_insert("rotation_euler", frame=frame)
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[sys.argv.index("--") + 1])
