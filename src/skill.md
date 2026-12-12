---
name: omablend
description: |
  Check and export Omablend 3D scenes (.omablend files) from the command line.
  Use for ANY request to inspect, validate, or convert an .omablend scene, or to
  turn one into a Wavefront OBJ for another 3D tool.
---

# Omablend

Omablend is a small keyboard-driven 3D scene modeler. A scene is one
`.omablend` file: JSON listing primitives (cube, sphere, cylinder, cone, torus,
plane), each with a name, a position, a rotation in degrees (Euler X, Y, Z), a
scale, and a colour. The scene is Y up, and a primitive at scale 1 is one unit
across.

```json
{
  "format": "omablend",
  "version": 1,
  "objects": [
    {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
     "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4"}
  ]
}
```

You may write or edit the file directly. Then:

1. Check it: `omablend check scene.omablend --json` validates the file and lists
   its objects. A problem names the object by its number, counting from 1.
2. Export it when asked: `omablend export scene.omablend scene.obj --json`
   writes the OBJ, with each object as its own group and its transform applied,
   and `scene.mtl` beside it with the colours.

## Working with the person

- `omablend scene.omablend` opens the scene in the window for them; it needs
  their desktop, so do not wait on it.
- Every command takes `--json`, exits 0 on success and 1 on failure, and writes
  errors to stderr. `omablend help <command>` lists a command's options.
