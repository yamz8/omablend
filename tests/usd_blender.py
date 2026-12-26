# What Blender makes of a .usda, for usdexport_tests to compare with the scene
# it was written from:
#   blender --background --factory-startup --python usd_blender.py -- in.usda out.json
# Everything is as Blender has it, Z up and with its own names for things.
import json
import sys

import bpy

source, target = sys.argv[-2:]


def load(**options):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    if bpy.ops.wm.usd_import(filepath=source, **options) != {"FINISHED"}:
        sys.exit("the import failed")
    bpy.context.view_layer.update()


def id_of(thing):
    # The object's own prim holds the id. Blender joins it with its mesh when
    # that is all it has, and otherwise makes the mesh a child of it.
    while thing and "omablend:id" not in thing:
        thing = thing.parent
    return thing["omablend:id"] if thing else ""


def values(attribute):
    first = attribute.data[0]
    field = next(name for name in ("vector", "color", "value") if hasattr(first, name))
    read = [getattr(entry, field) for entry in attribute.data]
    return [list(value) if hasattr(value, "__len__") else float(value) for value in read]


def picture(node):
    # The image behind an input, through whatever its numbers go by on the way:
    # its file, how it is read, and what it is multiplied by.
    found = {"scale": [1, 1, 1]}
    while node.type != "TEX_IMAGE":
        if node.type == "VECT_MATH":
            found["scale"] = list(node.inputs[1].default_value)
        node = next(entry for entry in node.inputs if entry.is_linked).links[0].from_node
    lies = node.inputs["Vector"].links[0].from_node
    return found | {"file": node.image.name, "size": list(node.image.size), "space": node.image.colorspace_settings.name,
                    "repeats": node.extension == "REPEAT", "by": lies.uv_map}


def material(slot):
    surface = next(node for node in slot.material.node_tree.nodes if node.type == "BSDF_PRINCIPLED")
    read = {}
    for name in ("Base Color", "Metallic", "Roughness", "IOR", "Alpha", "Coat Weight", "Coat Roughness",
                 "Transmission Weight", "Emission Color", "Emission Strength"):
        value = surface.inputs[name].default_value
        read[name] = list(value) if hasattr(value, "__len__") else value
    read["images"] = {name: picture(surface.inputs[name].links[0].from_node) for name in ("Base Color", "Roughness", "Normal")
                      if surface.inputs[name].is_linked}
    return read


load()
seen = sorted(id_of(thing) for thing in bpy.context.scene.objects if thing.type == "MESH")
load(import_visible_only=False)
meshes = {}
for thing in bpy.context.scene.objects:
    if thing.type != "MESH":
        continue
    mesh = thing.data
    crease = mesh.attributes.get("crease_edge")
    meshes[id_of(thing)] = {
        "world": [list(row) for row in thing.matrix_world],
        "points": [list(vertex.co) for vertex in mesh.vertices],
        "faces": [list(polygon.vertices) for polygon in mesh.polygons],
        "normals": [list(normal.vector) for normal in mesh.corner_normals],
        "attributes": {
            entry.name: {"on": entry.domain, "type": entry.data_type, "values": values(entry)}
            for entry in mesh.attributes
            if not entry.name.startswith(".") and entry.domain != "EDGE" and len(entry.data)
        },
        "creases": [[*sorted(edge.vertices), crease.data[edge.index].value] for edge in mesh.edges
                    if crease and crease.data[edge.index].value > 0],
        "material": material(thing.material_slots[0]),
    }
# Lights, cameras and places as time goes by.
scene = bpy.context.scene
frame_points = any(modifier.type in ("MESH_SEQUENCE_CACHE", "ARMATURE") for thing in scene.objects for modifier in thing.modifiers)
bones = sorted(bone.name for thing in scene.objects if thing.type == "ARMATURE" for bone in thing.data.bones)
frames = {}
for frame in range(scene.frame_start, scene.frame_end + 1):
    scene.frame_set(frame)
    things = {}
    for thing in scene.objects:
        kind = {"LIGHT": "light", "CAMERA": "camera", "MESH": "mesh"}.get(thing.type)
        if not kind:
            continue
        read = things[id_of(thing)] = {"world": [list(row) for row in thing.matrix_world]}
        data = thing.data
        if kind == "mesh" and frame_points:
            # As it is shown: its points in the world, and each corner's normal.
            shown = thing.evaluated_get(bpy.context.evaluated_depsgraph_get())
            read["points"] = [list(shown.matrix_world @ vertex.co) for vertex in shown.data.vertices]
            read["normals"] = [list(normal.vector) for normal in shown.data.corner_normals]
        if kind == "light":
            read |= {"type": data.type, "energy": data.energy, "color": list(data.color), "shadow": data.use_shadow}
            if data.type == "SPOT":
                read |= {"angle": data.spot_size, "blend": data.spot_blend}
        if kind == "camera":
            fit = data.sensor_height if data.sensor_fit == "VERTICAL" else data.sensor_width
            read |= {"lens": data.lens, "film": fit, "fit": data.sensor_fit, "near": data.clip_start, "far": data.clip_end,
                     "blurs": data.dof.use_dof, "focus": data.dof.focus_distance, "stop": data.dof.aperture_fstop}
    frames[frame] = things
with open(target, "w") as out:
    json.dump({"seen": seen, "meshes": meshes, "frames": frames, "bones": bones}, out)
