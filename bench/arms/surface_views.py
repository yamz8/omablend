"""Runs in Blender on a finished scene: what colour its surfaces are, whatever lights it has.

    blender -b --factory-startup -y [scene.blend] --python-exit-code 3 --python surface_views.py -- <out.json> <asked.json> [scene.glb]

Every shader is made to shine with its own base colour, whatever that colour is made by, and the scene is seen straight
from the sides asked for. Both programs' scenes are read by this one: Blender's as it is, Omablend's from its .glb.

asked   {"frame": 1, "views": [{"from": [x, y, z], "up": [x, y, z], "at": [x, y, z], "across": 2, "pixels": 200}]}, Y up
out     {"views": [{"pixels": n, "colors": [r, g, b, ...]}]}: sRGB from 0 to 1, rows from the top, -1 where nothing is
"""

import json
import math
import os
import sys
import tempfile

import bpy
import mathutils


def point(v):
    return mathutils.Vector((v[0], -v[2], v[1]))


def shine(tree, done):
    """Each shader of a node tree, and of the groups in it, as a light of its base colour."""
    if tree is None or tree.name in done:
        return
    done.add(tree.name)
    for node in list(tree.nodes):
        if node.type == "GROUP":
            shine(node.node_tree, done)
            continue
        out = next((s for s in node.outputs if s.type == "SHADER"), None)
        if out is None or node.type in ("MIX_SHADER", "ADD_SHADER", "GROUP_INPUT", "EMISSION", "BSDF_TRANSPARENT"):
            continue
        base = node.inputs.get("Base Color") or node.inputs.get("Color")
        if base is None:
            continue
        light = tree.nodes.new("ShaderNodeEmission")
        if base.is_linked:
            tree.links.new(base.links[0].from_socket, light.inputs["Color"])
        else:
            light.inputs["Color"].default_value = base.default_value
        for link in list(out.links):
            tree.links.new(light.outputs[0], link.to_socket)


def main():
    args = sys.argv[sys.argv.index("--") + 1:]
    with open(args[1]) as f:
        asked = json.load(f)
    if len(args) > 2:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        bpy.ops.import_scene.gltf(filepath=args[2])
    scene = bpy.context.scene
    scene.frame_set(asked.get("frame", scene.frame_start))
    done = set()
    for material in bpy.data.materials:
        if material.node_tree:
            shine(material.node_tree, done)
    plain = bpy.data.materials.new("No material")
    plain.use_nodes = True
    plain.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.8, 0.8, 0.8, 1)
    shine(plain.node_tree, done)
    for ob in scene.objects:
        if ob.type == "LIGHT":
            ob.hide_render = True
        elif ob.type == "MESH" and not any(s.material for s in ob.material_slots):
            ob.data.materials.clear()
            ob.data.materials.append(plain)

    render = scene.render
    render.engine = "CYCLES"
    scene.cycles.device, scene.cycles.samples, scene.cycles.use_denoising = "CPU", 16, False
    scene.cycles.max_bounces = 0
    scene.cycles.transparent_max_bounces = 8
    scene.cycles.film_exposure = 1
    render.film_transparent, render.resolution_percentage, render.use_border = True, 100, False
    render.use_compositing = render.use_sequencer = render.use_motion_blur = False
    render.image_settings.file_format, render.image_settings.color_mode, render.image_settings.color_depth = "PNG", "RGBA", "16"
    shown = scene.view_settings
    scene.display_settings.display_device = "sRGB"
    shown.view_transform, shown.look, shown.exposure, shown.gamma, shown.use_curve_mapping = "Standard", "None", 0, 1, False
    eye = bpy.data.objects.new("Judge", bpy.data.cameras.new("Judge"))
    scene.collection.objects.link(eye)
    eye.data.type, eye.data.clip_start, eye.data.clip_end = "ORTHO", 0.001, 1000
    scene.camera = eye

    views = []
    with tempfile.TemporaryDirectory() as folder:
        for i, view in enumerate(asked["views"]):
            back = point(view["from"]).normalized()
            up = point(view["up"])
            right = up.cross(back).normalized()
            turn = mathutils.Matrix((right, back.cross(right), back)).transposed().to_4x4()
            eye.matrix_world = mathutils.Matrix.Translation(point(view["at"]) + back * 50) @ turn
            n = view.get("pixels", 200)
            eye.data.ortho_scale, render.resolution_x, render.resolution_y = view["across"], n, n
            render.filepath = os.path.join(folder, "%d.png" % i)
            bpy.ops.render.render(write_still=True)
            image = bpy.data.images.load(render.filepath)
            image.colorspace_settings.name = "Non-Color"
            raw, colors = list(image.pixels), []
            for y in range(n - 1, -1, -1):
                for x in range(n):
                    k = 4 * (y * n + x)
                    colors += [round(c, 4) for c in raw[k:k + 3]] if raw[k + 3] > 0.5 else [-1, -1, -1]
            views.append({"pixels": n, "colors": colors})
    with open(args[0], "w") as f:
        json.dump({"views": views}, f)


main()
