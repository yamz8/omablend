"""The weathered post as Blender's nodes: blender -b --factory-startup -P weathered_post_blender.py -- out.blend"""
import sys
import bpy


def linear(code):
    c = [int(code[i:i + 2], 16) / 255 for i in (1, 3, 5)]
    return (*[x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c], 1)


bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.mesh.primitive_cube_add(size=1, location=(0, 0, 1.5))
post = bpy.context.object
post.scale = (1, 1, 3)
material = bpy.data.materials.new("Paint")
material.use_nodes = True
tree = material.node_tree
new, link = tree.nodes.new, tree.links.new


def math(op, a, b=0.0, c=0.0):
    node = new("ShaderNodeMath")
    node.operation = op
    for socket, value in zip(node.inputs, (a, b, c)):
        if isinstance(value, (int, float)):
            socket.default_value = value
        else:
            link(value, socket)
    return node.outputs[0]


def noise(scale, detail):
    node = new("ShaderNodeTexNoise")
    node.inputs["Scale"].default_value, node.inputs["Detail"].default_value = scale, detail
    link(place, node.inputs["Vector"])
    return node.outputs[0]


def over(share, below, color):
    node = new("ShaderNodeMix")
    node.data_type = "RGBA"
    link(share, node.inputs[0])
    if isinstance(below, tuple):
        node.inputs[6].default_value = below
    else:
        link(below, node.inputs[6])
    node.inputs[7].default_value = color
    return node.outputs[2]


def between(a, b):
    return math("MULTIPLY", math("GREATER_THAN", z, a), math("LESS_THAN", z, b))


place = new("ShaderNodeNewGeometry").outputs["Position"]
split = new("ShaderNodeSeparateXYZ")
link(place, split.inputs[0])
x, y, z = split.outputs
color = over(math("MINIMUM", z, 1), linear("#4a6b2f"), linear("#c9b79c"))
color = over(math("MULTIPLY", between(1.6, 2.1), math("GREATER_THAN", noise(7, 2), 0.56)), color, linear("#3b3b3b"))
color = over(between(2.3, 2.5), color, linear("#a02020"))
# On a side one of the two is 0.5, so the other says how near an edge is.
edge = math("SUBTRACT", 0.5, math("MINIMUM", math("ABSOLUTE", x), math("ABSOLUTE", y)))
color = over(math("LESS_THAN", edge, math("MULTIPLY_ADD", noise(8, 2), 0.16, -0.03)), color, linear("#efe8d8"))
link(color, tree.nodes["Principled BSDF"].inputs["Base Color"])
post.data.materials.append(material)
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[-1])
