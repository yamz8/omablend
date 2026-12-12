---
name: omablend
description: |
  Check, export and import Omablend 3D scenes (.omablend files) from the
  command line. Use for ANY request to inspect, validate, or convert an
  .omablend scene, to turn one into Wavefront OBJ, glTF (.glb) or STL for
  another 3D tool or a 3D printer, or to turn an OBJ into a scene.
---

# Omablend

Omablend is a small keyboard-driven 3D modeler. A scene is one `.omablend`
file: JSON listing objects, each with a name, the primitive it started as
(`kind`: cube, sphere, cylinder, cone, torus, plane, or `mesh` for one imported
from another tool), a position, a rotation in
degrees (Euler X, Y, Z), a scale, a colour, and its own polygon mesh. The scene
is Y up, and a primitive at scale 1 is one unit across.

```json
{
  "format": "omablend",
  "version": 2,
  "objects": [
    {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
     "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4",
     "mesh": {"vertices": [[-0.5, -0.5, -0.5], [0.5, -0.5, -0.5], ...],
              "faces": [[4, 5, 7, 6], [1, 0, 2, 3], ...]}}
  ]
}
```

The mesh is in the object's own space, before its transform. Each face lists
three or more vertex numbers, counting from 0, counter-clockwise as seen from
outside; quads and larger polygons are kept as they are. Leave `mesh` out and
the object gets its kind's primitive, which is also how version 1 files (which
had no meshes) open; a `mesh` object has no primitive and must carry its
mesh. A face that names a vertex that doesn't exist, or one vertex twice,
makes the file fail to open.

An object may also have `"visible": false`: it is hidden in the window's
viewport, but is still part of the scene and of every export. Leave it out
for a visible object.

An object's material is four more optional fields, each left out for its
default:

- `"metallic"`: 0 (default) to 1, from plastic to metal.
- `"roughness"`: 0 to 1, from mirror to matte; 0.6 by default.
- `"emission"`: 0 (default) up to 1000, how strongly the object glows in its
  own colour; 1 is its colour at full strength.
- `"shading"`: `"auto"` (default; faces meeting at under 40° are smoothed),
  `"flat"` (every face faceted) or `"smooth"` (smoothed across every edge).

A value of the wrong type or out of range makes the file fail to check,
naming the field.

You may write or edit the file directly. Then:

1. Check it: `omablend check scene.omablend --json` validates the file and lists
   its objects. A problem names the object by its number, counting from 1.
2. Export it when asked: `omablend export scene.omablend <out> --json`, the
   format named by the output's extension:
   - `.obj` writes each object as its own group, its transform applied and its
     faces as the polygons they are, and `scene.mtl` beside it with the
     colours, the roughness and metallic as `Pr` and `Pm`, and a glow as
     `Ke`. Normals follow each object's shading. `--json` reports the
     vertices, faces, and triangles.
   - `.glb` writes binary glTF 2.0 in one file: a node per object keeping its
     position, rotation and scale (not baked), triangles with normals as
     each object's shading has them, and a material per distinct colour and
     material, with its metallic, roughness and emissive factors (a glow over
     1 uses `KHR_materials_emissive_strength`). Y up, metres, as the scene is.
   - `.stl` writes binary STL for printing: the whole scene as one solid,
     transforms baked in, turned Z up. One scene unit is one STL unit, which
     slicers read as a millimetre, so scale the scene first if that matters.

To bring a model in: `omablend import model.obj model.omablend --json` reads a
Wavefront OBJ into a new scene. Each `o` (or `g`) group becomes an object
named after it, centred on its own middle, coloured by its material's `Kd`
when the `.mtl` is beside it. Texture coordinates, normals, lines and curves
are left out. It refuses a file with no faces, a face naming a missing
vertex, a vertex that isn't three numbers, or a file over 64 MB, and it won't
replace an existing scene unless given `--force`. A face that folds back on
itself (fewer than three distinct corners) can't be kept: the import goes
ahead without it, says how many on stderr, and reports `droppedFaces` in
`--json`.

## Working with the person

- `omablend scene.omablend` opens the scene in the window for them; it needs
  their desktop, so do not wait on it.
- Every command takes `--json`, exits 0 on success and 1 on failure, and writes
  errors to stderr. `omablend help <command>` lists a command's options.
