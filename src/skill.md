---
name: omablend
description: |
  Check and export Omablend 3D scenes (.omablend files) from the command line.
  Use for ANY request to inspect, validate, or convert an .omablend scene, or to
  turn one into a Wavefront OBJ for another 3D tool.
---

# Omablend

Omablend is a small keyboard-driven 3D modeler. A scene is one `.omablend`
file: JSON listing objects, each with a name, the primitive it started as
(`kind`: cube, sphere, cylinder, cone, torus, plane), a position, a rotation in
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
had no meshes) open. A face that names a vertex that doesn't exist, or one
vertex twice, makes the file fail to open.

An object may also have `"visible": false`: it is hidden in the window's
viewport, but is still part of the scene and of every export. Leave it out
for a visible object.

You may write or edit the file directly. Then:

1. Check it: `omablend check scene.omablend --json` validates the file and lists
   its objects. A problem names the object by its number, counting from 1.
2. Export it when asked: `omablend export scene.omablend scene.obj --json`
   writes the OBJ, with each object as its own group, its transform applied and
   its faces as the polygons they are, and `scene.mtl` beside it with the
   colours. `--json` reports the vertices, faces, and the triangles they make.

## Working with the person

- `omablend scene.omablend` opens the scene in the window for them; it needs
  their desktop, so do not wait on it.
- Every command takes `--json`, exits 0 on success and 1 on failure, and writes
  errors to stderr. `omablend help <command>` lists a command's options.
