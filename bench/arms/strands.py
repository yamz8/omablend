"""Runs in Blender on a finished scene: where its hair goes, whatever grew it.

    blender -b --factory-startup -y [scene.blend] --python-exit-code 3 --python strands.py -- <out.json> <frame> [scene.usdc]

Hair is particle systems drawn as hair, with their children, and curves of hair, made by hand or by nodes, as a render
has them. Both programs' scenes are read by this one: Blender's as it is, Omablend's from its .usdc.

out     {"count": all strands, "strands": [[[x, y, z], ...], ...]}: at most `MOST` of them, evenly picked, root first, Y up
"""

import json
import sys

import bpy

MOST = 6000


def up(v):
    return [round(v.x, 5), round(v.z, 5), round(-v.y, 5)]


def main():
    args = sys.argv[sys.argv.index("--") + 1:]
    if len(args) > 2:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        bpy.ops.wm.usd_import(filepath=args[2])
    scene = bpy.context.scene
    # As many strands as a render draws, and not as many as the viewport does.
    for ob in scene.objects:
        for system in ob.particle_systems:
            s = system.settings
            s.display_percentage = 100
            s.child_percent, s.display_step = s.rendered_child_count, s.render_step
    scene.frame_set(int(args[1]))
    graph = bpy.context.evaluated_depsgraph_get()
    read = []
    for inst in graph.object_instances:
        ob = inst.object
        if ob.original.hide_render or (inst.is_instance and inst.parent and inst.parent.original.hide_render):
            continue
        world = inst.matrix_world.copy()
        if ob.type == "CURVES":
            data = ob.data
            at = data.attributes["position"].data
            read += [[up(world @ at[i].vector) for i in range(c.first_point_index, c.first_point_index + c.points_length)]
                     for c in data.curves if c.points_length > 1]
        elif ob.type == "CURVE" and ob.data.bevel_depth == 0 and not ob.data.bevel_object and ob.data.extrude == 0:
            read += [[up(world @ p.co.to_3d()) for p in s.points] for s in ob.data.splines if s.type == "POLY" and len(s.points) > 1]
        if inst.is_instance:
            continue
        for system in ob.particle_systems:
            s = system.settings
            if s.type != "HAIR" or s.render_type != "PATH":
                continue
            # What children grow between is drawn itself only where there are none.
            parents, children = len(system.particles), len(system.child_particles)
            steps = 2 ** s.render_step
            for i in range(parents if children else 0, parents + children):
                line = []
                for k in range(steps + 1):
                    p = system.co_hair(ob, particle_no=i, step=k)
                    if k > 0 and p.length_squared == 0:
                        break
                    line.append(up(p))
                if len(line) > 1:
                    read.append(line)
    count = len(read)
    if count > MOST:
        read = [read[i * count // MOST] for i in range(MOST)]
    with open(args[0], "w") as f:
        json.dump({"count": count, "strands": read}, f)


main()
