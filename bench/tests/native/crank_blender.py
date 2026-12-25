"""The crank in Blender as a rig: the pin a child of a turning empty, the rod tracking the piston, drivers for the rest."""
import math
import sys

import bpy

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.frame_start, scene.frame_end, scene.render.fps = 1, 97, 24
hub = bpy.data.objects.new("Hub", None)
hub.location = (0, 0, 1)
scene.collection.objects.link(hub)
for frame, turn in ((1, 0), (97, 4 * math.pi)):
    hub.rotation_euler.y = turn
    hub.keyframe_insert("rotation_euler", index=1, frame=frame)
for bag in hub.animation_data.action.layers[0].strips[0].channelbags:
    for key in bag.fcurves[0].keyframe_points:
        key.interpolation = "LINEAR"
bpy.ops.mesh.primitive_cylinder_add(vertices=48, radius=0.06, depth=0.3, rotation=(math.pi / 2, 0, 0))
pin = bpy.context.object
pin.parent, pin.location = hub, (-0.4, 0, 0)


def box(name, size, at, shift=0.0):
    bpy.ops.mesh.primitive_cube_add(size=1, location=at)
    ob = bpy.context.object
    ob.name = name
    for v in ob.data.vertices:
        v.co = [c * s for c, s in zip(v.co, size)]
        v.co.x += shift
    return ob


def drive(ob, expression):
    d = ob.driver_add("location", 0).driver
    for name, kind in (("px", "LOC_X"), ("pz", "LOC_Z")):
        v = d.variables.new()
        v.name, v.type = name, "TRANSFORMS"
        v.targets[0].id, v.targets[0].transform_type = pin, kind
    d.expression = expression


piston = box("Piston", (0.5, 0.4, 0.4), (1.1, 0, 1))
drive(piston, "px + sqrt(2.25 - (pz - 1) * (pz - 1))")
rod = box("Rod", (1.5, 0.06, 0.1), (0, 0, 0), 0.75)
follow = rod.constraints.new("COPY_LOCATION")
follow.target = pin
track = rod.constraints.new("DAMPED_TRACK")
track.target, track.track_axis = piston, "TRACK_X"
block = box("Block", (0.4, 0.4, 0.4), (1.9, 0, 1))
drive(block, "max(1.7, (1.9 if frame >= 25 else px + sqrt(2.25 - (pz - 1) * (pz - 1))) + 0.25) + 0.2")
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[sys.argv.index("--") + 1])
