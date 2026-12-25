"""The bracket in Blender, left live: Boolean modifiers whose cutters are arrays and mirrors, hidden from renders."""
import math
import sys

import bpy

bpy.ops.wm.read_factory_settings(use_empty=True)
cutters = bpy.data.collections.new("Cutters")
bpy.context.scene.collection.children.link(cutters)


def join(name, verts, faces, cutter=False, at=(0, 0, 0)):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    ob = bpy.data.objects.new(name, mesh)
    ob.location = at
    (cutters if cutter else bpy.context.scene.collection).objects.link(ob)
    ob.hide_render = cutter
    return ob


def prism(outline, low, high):
    n = len(outline)
    return ([(x, y, low) for x, y in outline] + [(x, y, high) for x, y in outline],
            [list(reversed(range(n))), list(range(n, 2 * n))] + [[i, (i + 1) % n, n + (i + 1) % n, n + i] for i in range(n)])


def circle(r, cx=0.0, n=96):
    return [(cx + r * math.cos(2 * math.pi * i / n), r * math.sin(2 * math.pi * i / n)) for i in range(n)]


def oblong(w, d):
    return [(-w / 2, -d / 2), (w / 2, -d / 2), (w / 2, d / 2), (-w / 2, d / 2)]


body = join("Bracket", *prism(oblong(2, 1.2), 0, 0.2))
boss = join("Boss", *prism(circle(0.3), 0.1, 0.7), cutter=True)
at = math.sqrt(0.09 - 0.0016)
slope = 0.4 / (0.55 - at)
side = [(0.2, 0.1), (0.55 + 0.1 / slope, 0.1), (0.2, 0.6 + slope * (at - 0.2))]
ribs = join("Rib", [(x, -y, z) for x in (-0.04, 0.04) for y, z in side],
            [[0, 1, 2], [5, 4, 3], [0, 3, 4, 1], [1, 4, 5, 2], [2, 5, 3, 0]], cutter=True)
ribs.modifiers.new("Both sides", "MIRROR").use_axis = (False, True, False)
tools = [("UNION", boss), ("UNION", ribs), ("DIFFERENCE", join("Bore", *prism(circle(0.15), -0.1, 0.8), cutter=True))]
for i in range(6):
    for r, low, high in ((0.05, -0.1, 0.3), (0.09, 0.12, 0.2001)):
        hole = join("Hole", *prism(circle(r, 0.45), low, high), cutter=True)
        hole.rotation_euler.z = math.radians(60 * i)
        tools.append(("DIFFERENCE", hole))
slots = join("Slot", *prism(oblong(0.2, 0.06), -0.1, 0.3), cutter=True, at=(-0.8, -0.42, 0))
for count, step in ((4, (0, 0.28, 0)), (2, (1.6, 0, 0))):
    a = slots.modifiers.new("Row", "ARRAY")
    a.count, a.use_relative_offset, a.use_constant_offset = count, False, True
    a.constant_offset_displace = step
tools += [("DIFFERENCE", slots), ("DIFFERENCE", join("Groove", *prism(oblong(2.2, 0.1), -0.1, 0.05), cutter=True))]
for how, tool in tools:
    m = body.modifiers.new(tool.name, "BOOLEAN")
    m.operation, m.object, m.solver = how, tool, "EXACT"
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[sys.argv.index("--") + 1])
