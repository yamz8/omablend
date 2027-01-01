"""The tablecloth with Blender's own cloth: blender -b --factory-startup -P tablecloth_blender.py -- out.blend"""
import bpy,sys
bpy.ops.wm.read_factory_settings(use_empty=True)
def mat(n,h):
    m=bpy.data.materials.new(n); m.use_nodes=True
    c=[int(h[i:i+2],16)/255 for i in (0,2,4)]; l=[x/12.92 if x<=.04045 else ((x+.055)/1.055)**2.4 for x in c]
    m.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value=(*l,1); return m
w=mat("Wood","8a5a3c"); r=mat("Cloth","b03a2e")
for n,rad,h,z in (("Top",.6,.04,.73),("Leg",.05,.68,.37),("Foot",.3,.03,.015)):
    bpy.ops.mesh.primitive_cylinder_add(vertices=64,radius=rad,depth=h,location=(0,0,z)); o=bpy.context.object; o.name=n; o.data.materials.append(w)
    o.modifiers.new("C","COLLISION"); o.collision.thickness_outer=.004
bpy.ops.mesh.primitive_grid_add(x_subdivisions=64,y_subdivisions=64,size=1.6,location=(0,0,.77)); o=bpy.context.object; o.name="Cloth"; o.data.materials.append(r)
m=o.modifiers.new("Cloth","CLOTH"); m.settings.quality=8; m.collision_settings.use_self_collision=True; m.collision_settings.self_distance_min=.004; m.collision_settings.distance_min=.004
s=bpy.context.scene; s.frame_end=100; m.point_cache.frame_end=100
for f in range(1,101): s.frame_set(f)
bpy.ops.object.modifier_apply(modifier="Cloth"); s.frame_set(1)
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[-1])
