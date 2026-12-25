"""Write a .blend as the benchmark's neutral form (see bench/neutral.py). Runs inside Blender:

    blender --background --factory-startup -y scene.blend --python blender_export.py -- out.json [frame ...]

What counts is what F12 would draw, not what the file's viewport happened to show: an object hidden from
renders is hidden, one only hidden from the viewport is there, and modifiers are taken at their render
settings. Every kind of thing Blender makes a surface of is read after evaluation: modifiers, curves, text,
metaballs, linked duplicates, collection instances and geometry nodes. Nothing is saved over the file.

Blender is Z up and the neutral form Y up, so (x, y, z) becomes (x, z, -y): Blender's front view looks at
what the neutral form calls +Z.
"""

import json
import math
import sys

import bpy
from mathutils import Matrix, Vector

TO_Y_UP = Matrix(((1, 0, 0, 0), (0, 0, 1, 0), (0, -1, 0, 0), (0, 0, 0, 1)))
FROM_Y_UP = TO_Y_UP.inverted()


def srgb(linear):
    """A material's linear colour as the numbers a hex code would have."""
    out = []
    for c in list(linear)[:3]:
        c = max(0.0, c)
        out.append(round(12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055, 5))
    return out


def as_rendered():
    """Make the viewport's evaluation, the only one a script can read, the same as the render's."""
    for ob in bpy.data.objects:
        ob.hide_viewport = False
        ob.show_instancer_for_viewport = ob.show_instancer_for_render
        for m in ob.modifiers:
            m.show_viewport = m.show_render
            if hasattr(m, "render_levels") and hasattr(m, "levels"):
                m.levels = m.render_levels
    for c in bpy.data.collections:
        c.hide_viewport = c.hide_render

    def walk(layer):
        layer.hide_viewport = False
        for child in layer.children:
            walk(child)
    walk(bpy.context.view_layer.layer_collection)
    for ob in bpy.context.view_layer.objects:
        ob.hide_set(False)
    bpy.context.view_layer.update()


# --- Materials ---------------------------------------------------------------

def socket(node, *names):
    """An input's value and whether something more than a plain value drives it."""
    for name in names:
        s = node.inputs.get(name)
        if s is None:
            continue
        if not s.is_linked:
            return s.default_value, False
        source = s.links[0].from_node
        while source.type == "REROUTE" and source.inputs[0].is_linked:
            source = source.inputs[0].links[0].from_node
        if source.type in ("RGB", "VALUE"):
            return source.outputs[0].default_value, False
        return s.default_value, True
    return None, False


def number(node, default, *names):
    v, linked = socket(node, *names)
    return default if v is None or linked else float(v)


PLAIN = {"color": srgb((0.8, 0.8, 0.8)), "metallic": 0.0, "roughness": 0.5, "transmission": 0.0, "emission": 0.0,
         "textured": False}


def surface(node, depth=0):
    """What a shader node comes to, in the few numbers the benchmark judges."""
    out = dict(PLAIN)
    if node is None or depth > 6:
        return out
    if node.type in ("MIX_SHADER", "ADD_SHADER"):
        inputs = [s for s in node.inputs if s.type == "SHADER"]
        both = [surface(s.links[0].from_node, depth + 1) if s.is_linked else dict(PLAIN) for s in inputs]
        if node.type == "ADD_SHADER":
            base = max(both, key=lambda m: m["emission"] == 0)
            return dict(base, emission=sum(m["emission"] for m in both))
        k = number(node, 0.5, "Fac", "Factor")
        a, b = both
        mixed = {key: a[key] * (1 - k) + b[key] * k for key in ("metallic", "roughness", "transmission", "emission")}
        mixed["color"] = [x * (1 - k) + y * k for x, y in zip(a["color"], b["color"])]
        mixed["textured"] = a["textured"] or b["textured"]
        return mixed
    color, linked = socket(node, "Base Color", "Color")
    if color is not None:
        out["color"], out["textured"] = srgb(color), linked
    out["roughness"] = number(node, 0.5, "Roughness")
    if node.type == "BSDF_PRINCIPLED":
        out["metallic"] = number(node, 0.0, "Metallic")
        out["transmission"] = number(node, 0.0, "Transmission Weight", "Transmission")
        glow, _ = socket(node, "Emission Color", "Emission")
        out["emission"] = number(node, 0.0, "Emission Strength") * (max(list(glow)[:3]) if glow is not None else 1.0)
        # A thin alpha is the other usual way of making glass.
        out["transmission"] = max(out["transmission"], 1.0 - number(node, 1.0, "Alpha"))
    elif node.type in ("BSDF_GLASS", "BSDF_REFRACTION", "BSDF_TRANSPARENT"):
        out["transmission"] = 1.0
    elif node.type in ("BSDF_GLOSSY", "BSDF_ANISOTROPIC", "BSDF_METALLIC"):
        out["metallic"] = 1.0
    elif node.type == "EMISSION":
        out["emission"] = number(node, 1.0, "Strength")
    return out


def material(mat):
    if mat is None:
        return dict(PLAIN, name=None)
    tree = mat.node_tree
    if tree is None or not getattr(mat, "use_nodes", True):
        return dict(PLAIN, name=mat.name, color=srgb(mat.diffuse_color), metallic=float(mat.metallic),
                    roughness=float(mat.roughness))
    out = next((n for n in tree.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
    link = out.inputs["Surface"].links if out else ()
    found = surface(link[0].from_node) if link else dict(PLAIN, color=[0.0, 0.0, 0.0])
    return dict(found, name=mat.name)


# --- Shapes, a frame at a time -----------------------------------------------

# More points of bending meshes than this in all would not fit the scorer's memory (as in omablend_export.py).
MOST_BENDING = 2500000


class Shapes:
    """Every different mesh once; things that share a shape, or keep it over time, name the same one."""

    def __init__(self):
        self.list, self.known, self.faces, self.bending = [], {}, {}, 0

    def add(self, mesh):
        n = len(mesh.vertices)
        co = [0.0] * (n * 3)
        mesh.vertices.foreach_get("co", co)
        faces = [list(p.vertices) for p in mesh.polygons]
        slots = [p.material_index for p in mesh.polygons]
        faced = hash((n, tuple(map(tuple, faces)), tuple(slots)))
        key = hash((tuple(co), faced))
        if key not in self.known:
            # A mesh that bends has the same faces at every frame, which are named rather than written again.
            like = self.faces.setdefault(faced, len(self.list))
            self.known[key] = len(self.list)
            self.bending += like != len(self.list) and n
            if self.bending > MOST_BENDING:
                raise SystemExit("a mesh bends with too many points to be read at every frame")
            self.list.append(dict({"vertices": [[co[i * 3], co[i * 3 + 2], -co[i * 3 + 1]] for i in range(n)]},
                                  **({"faces": faces, "slots": slots} if like == len(self.list) else {"like": like})))
        return self.known[key]


def rows(m):
    return [[float(m[r][c]) for c in range(4)] for r in range(3)]


def turned(m):
    return TO_Y_UP @ m @ FROM_Y_UP


def direction(m, v):
    d = (m.to_3x3() @ Vector(v)).normalized()
    return [d.x, d.z, -d.y]


def point(v):
    return [v.x, v.z, -v.y]


def read_frame(scene, shapes, skipped):
    depsgraph = bpy.context.evaluated_depsgraph_get()
    objects, lights, seen = [], [], set()
    for inst in depsgraph.object_instances:
        ob = inst.object
        world = inst.matrix_world.copy()
        hidden = ob.original.hide_render or (inst.is_instance and inst.parent and inst.parent.original.hide_render)
        if hidden:
            continue
        if ob.type == "LIGHT":
            lamp = ob.data
            lights.append({"name": ob.name, "kind": lamp.type.lower(), "position": point(world.translation),
                           "direction": direction(world, (0, 0, -1)) if lamp.type != "POINT" else None,
                           "color": srgb(lamp.color), "strength": float(lamp.energy)})
            continue
        if ob.type in ("CAMERA", "EMPTY", "ARMATURE", "LATTICE", "LIGHT_PROBE", "SPEAKER"):
            continue
        mesh, made = None, False
        if isinstance(ob.data, bpy.types.Mesh):
            mesh = ob.data
        else:
            try:
                mesh, made = ob.to_mesh(), True
            except RuntimeError:
                pass
        if mesh is None or not mesh.polygons:
            if ob.type not in ("MESH",) and not (mesh is not None):
                skipped.add("%s (%s)" % (ob.name, ob.type.lower()))
            if made and mesh is not None:
                ob.to_mesh_clear()
            continue
        # A curve or a text is listed twice, as itself and as the mesh made of it.
        shape, spot = shapes.add(mesh), tuple(round(c, 6) for row in world for c in row)
        if ob.original.type != "MESH":
            if (ob.original.name, shape, spot) in seen:
                if made:
                    ob.to_mesh_clear()
                continue
            seen.add((ob.original.name, shape, spot))
        slots = [s.material for s in ob.material_slots] or list(mesh.materials) or [None]
        objects.append({"name": ob.name, "mesh": shape, "matrix": rows(turned(world)),
                        "materials": [material(m) for m in slots]})
        if made:
            ob.to_mesh_clear()
    camera = None
    if scene.camera:
        cam = scene.camera.evaluated_get(depsgraph)
        world = cam.matrix_world
        corners = cam.data.view_frame(scene=scene)
        ys = [c.y for c in corners]
        z = -corners[0].z
        camera = {"name": cam.name, "position": point(world.translation),
                  "right": direction(world, (1, 0, 0)), "up": direction(world, (0, 1, 0)),
                  "back": direction(world, (0, 0, 1)), "near": float(cam.data.clip_start)}
        if cam.data.type == "ORTHO":
            camera["orthoHeight"] = max(ys) - min(ys)
        else:
            camera["fovY"] = math.degrees(2 * math.atan((max(ys) - min(ys)) / 2 / z))
    return {"objects": objects, "lights": lights, "camera": camera}


def main():
    args = sys.argv[sys.argv.index("--") + 1:]
    out, frames = args[0], [int(a) for a in args[1:]]
    scene = bpy.context.scene
    as_rendered()
    r = scene.render
    shapes, skipped = Shapes(), set()
    data = {"neutral": 1, "source": "blender %s" % bpy.app.version_string,
            "first": scene.frame_start, "last": scene.frame_end, "fps": round(r.fps / r.fps_base, 4),
            "render": {"width": r.resolution_x * r.resolution_percentage // 100,
                       "height": r.resolution_y * r.resolution_percentage // 100},
            "frames": {}}
    for f in sorted(set(frames or [scene.frame_start]) | {scene.frame_start}):
        scene.frame_set(f)
        data["frames"][str(f)] = read_frame(scene, shapes, skipped)
    data["meshes"] = shapes.list
    data["notes"] = ["left out, having no surface: " + s for s in sorted(skipped)]
    with open(out, "w") as f:
        json.dump(data, f)


main()
