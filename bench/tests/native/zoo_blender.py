"""Everything the Blender exporter has to see through: what a render shows, whatever the file's viewport shows."""
import math
import sys

import bpy

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def cube(name, at, size=1.0, link=True):
    bpy.ops.mesh.primitive_cube_add(size=size, location=at)
    ob = bpy.context.object
    ob.name = name
    if not link:
        scene.collection.objects.unlink(ob)
    return ob


def material(name, **inputs):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    shader = next(n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    for key, value in inputs.items():
        shader.inputs[key.replace("_", " ")].default_value = value
    return m


# Shown and hidden, each way Blender has of it.
cube("plain", (0, 0, 0.5))
cube("hidden from renders", (2, 0, 0.5)).hide_render = True
cube("hidden in the viewport only", (4, 0, 0.5)).hide_viewport = True
cube("eye closed", (6, 0, 0.5)).hide_set(True)
off = bpy.data.collections.new("off")
off.hide_render = True
scene.collection.children.link(off)
off.objects.link(cube("in a hidden collection", (8, 0, 0.5), link=False))

# Instances, a parent that is turned and stretched, a mirrored scale.
kit = bpy.data.collections.new("kit")
kit.objects.link(cube("in the kit", (0, 0, 0), 0.5, link=False))
stand = bpy.data.objects.new("kit stand", None)
stand.instance_type, stand.instance_collection, stand.location = "COLLECTION", kit, (0, 3, 1)
scene.collection.objects.link(stand)
parent = cube("parent", (3, 3, 1))
parent.rotation_euler.z, parent.scale = math.radians(90), (1, 1, 2)
child = cube("child", (1, 0, 0), 0.4)
child.parent = parent
cube("mirrored", (6, 3, 0.5)).scale.x = -2

# Modifiers as rendered, curves, text, metaballs.
ball = cube("smoothed", (0, 6, 1))
s = ball.modifiers.new("s", "SUBSURF")
s.levels, s.render_levels = 0, 3
cube("array off in renders", (3, 6, 0.5)).modifiers.new("a", "ARRAY").show_render = False
curve = bpy.data.curves.new("tube", "CURVE")
curve.dimensions, curve.bevel_depth, curve.use_fill_caps = "3D", 0.1, True
line = curve.splines.new("POLY")
line.points.add(1)
line.points[0].co, line.points[1].co = (0, 0, 0, 1), (0, 0, 2, 1)
tube = bpy.data.objects.new("tube", curve)
tube.location = (6, 6, 0)
scene.collection.objects.link(tube)
text = bpy.data.curves.new("text", "FONT")
text.body, text.extrude = "I", 0.05
words = bpy.data.objects.new("text", text)
words.location = (8, 6, 0)
scene.collection.objects.link(words)

# Looks.
for i, (name, m) in enumerate({
        "brass": material("brass", Base_Color=(0.4342, 0.2664, 0.0953, 1), Metallic=1.0, Roughness=0.25),
        "glass": material("glass", Transmission_Weight=1.0, Roughness=0.0, Base_Color=(1, 1, 1, 1)),
        "glow": material("glow", Emission_Strength=3.0)}.items()):
    cube(name, (2 * i, 9, 0.5)).data.materials.append(m)

# A move that ends at frame 11, and a camera that looks along +Y with a portrait picture.
mover = cube("mover", (0, 12, 0.5))
mover.keyframe_insert("location", frame=1)
mover.location.x = 5
mover.keyframe_insert("location", frame=11)
shy = cube("shy", (8, 12, 0.5))
shy.keyframe_insert("hide_render", frame=1)
shy.hide_render = True
shy.keyframe_insert("hide_render", frame=5)
cam = bpy.data.cameras.new("cam")
cam.sensor_width, cam.lens = 36, 18
eye = bpy.data.objects.new("cam", cam)
eye.location, eye.rotation_euler = (0, -10, 2), (math.pi / 2, 0, 0)
scene.collection.objects.link(eye)
scene.camera = eye
scene.render.resolution_x, scene.render.resolution_y = 500, 1000
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[sys.argv.index("--") + 1])
