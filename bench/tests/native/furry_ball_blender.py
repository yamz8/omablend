"""The furry ball with Blender's hair curves: blender -b --factory-startup -P furry_ball_blender.py -- out.blend"""
import math
import random
import sys
import bpy
from mathutils import Vector

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.mesh.primitive_uv_sphere_add(segments=96, ring_count=48, radius=0.5, location=(0, 0, 1))
ball = bpy.context.object
chance, count, steps = random.Random(1), 12000, 6
points = []
for i in range(count):
    up, turn = (i + 0.5) / count, i * 2.399963229728653
    out = math.sqrt(1 - up * up)
    normal = Vector((out * math.cos(turn), out * math.sin(turn), up))
    along = Vector((1, 0, 0)) - normal * normal.x
    along = along.normalized() if along.length > 1e-3 else Vector((0, 0, 1))
    step, at = chance.uniform(0.1, 0.2) / steps, normal * 0.5
    points.append(at.copy())
    for k in range(steps):
        normal = at.normalized()
        at = at + ((along - normal * along.dot(normal)).normalized() + normal * 0.4).normalized() * step
        points.append(at.copy())
data = bpy.data.hair_curves.new("Fur")
data.add_curves([steps + 1] * count)
data.position_data.foreach_set("vector", [c for p in points for c in p])
fur = bpy.data.objects.new("Fur", data)
fur.parent = ball
bpy.context.scene.collection.objects.link(fur)
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[-1])
