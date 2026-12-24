# Where Omablend is going

The goal: a 3D studio where a person and their agents do together what people
do in Blender today, on the same scene at the same time, and where an agent's
work can be trusted because it can be checked.

Two rules decide the order. Foundations come before the features that stand
on them, because sculpting, rigging or nodes built on today's mesh would be
built twice. That a thing takes long is a reason to start it, not to leave it
out. And every feature arrives in the command line, in `describe` and
in the window together, or it isn't done.

## What stands in the way

Measured in December 2026 on a four-core laptop, next to Blender 5.3:

| | Omablend | Blender |
|---|---|---|
| Turning the view in edit mode, 100k faces | 16 ms a frame (was 1.5 s) | not measured |
| Turning the view in edit mode, 1M faces | 22 to 25 ms a frame (was 10.8 s) | not measured |
| Dragging one vertex, 500k faces | 34 ms a frame | not measured |
| Dragging one vertex, 1M faces | 24 ms a frame, or 34 ms from close up | not measured |
| Bevelling every edge, 100k faces | 3.9 s with loading and saving | 1.1 s, the bevel alone |
| Union of two 100k-face meshes | 6.0 s with loading and saving | 0.34 s with Manifold, the union alone |
| Moving one object, 1M faces, and saving | 8.2 s | 0.6 s |
| Moving 10,000 objects in one batch | 0.9 s, the whole run (was 47 s) | 1.9 s, the whole run |
| Faces a modifier may make | 250,000 | no such limit |

The causes: some operations on a large mesh still build it anew, and a scene
is one text file written whole.

## 1. Foundations

1. **Meshes made for size.** Flat arrays, stored edges, named attributes on
   points, edges, faces and corners, work spread over threads. Done when 1M
   faces can be edited at 30 frames a second. Unlocks UVs, weights, shape
   keys, creases, vertex colours, sculpting. Here so far: flat arrays, threads
   for shading and picking, an edit overlay the graphics card draws, drags
   that work out only what moved, very large meshes drawn in blocks, and
   attributes that every edit and modifier carries. Dragging a vertex of 1M
   faces is there; operations such as a bevel on so many are not.
2. **Things that are shared and have lasting names.** Meshes, materials and
   collections apart from the objects that use them, each with an id kept in
   the file. Done when 10,000 copies of a chair cost one chair. Unlocks
   instancing, asset libraries, comparing two versions of a scene. Here so
   far: lasting ids, linked copies, and files, glTF exports and large traced renders
   that hold a shared mesh once. The window still draws each copy on its own,
   and there are no collections.
3. **A graph that works out only what changed.** Modifiers, constraints,
   drivers, simulations and nodes as one kind of thing. A lathe or a boolean
   stays adjustable after it is made.
4. **One list of operations.** The command line, the window, the help and undo
   made from it, each change recorded with who made it. Plugins add to it.

## 2. What people do in Blender

- **Looks:** traced renders and glass are here; next, tracing in the viewport,
  shared and several materials per object, clear coat, skin, fog, procedural
  textures, passes, a GPU tracer.
- **Shape:** UV unwrapping (here), live booleans (Manifold), bevel, solidify,
  curves, text, knife, bridge, geometry nodes, sculpting, remeshing.
- **Motion:** curve editing, bones, skinning, inverse kinematics, shape keys,
  constraints, rigid bodies (Jolt), then cloth, hair and particles.
- **Exchange:** USD, FBX (ufbx), textures and skins from glTF, `.blend` through
  an installed Blender.

## 3. What Blender with an agent bolted on can't do well

- **Promises a scene keeps.** "The cup rests on the tray", "the seat is 45 cm
  high": saved with the scene and checked after every change, whoever made it.
- **Changes you can read.** "Moved 3, recoloured 1, broke 1 contact", with
  before and after pictures, for every edit.
- **Branches.** Several agents try variants at once; the person compares them
  side by side and takes parts of each.
- **Checking its own work.** Pictures from unseen sides, exact contact and
  collision, watertightness, stability, likeness to a reference picture.
- **A harder benchmark.** Today's is passed at 100 by every model, so it no
  longer tells better from worse. Scenes with characters, rooms, mechanisms
  and motion, scored against Blender driven by the same agent.

## Unreal and other engines

In scope, after the foundations it stands on. First a USD and glTF export that
Unreal takes without repair: materials, skins, animation, collision and
levels of detail. Then a live link, so a change here shows in an open Unreal
level, and a walk through the scene in real time in Omablend itself.

## Drawing many objects

A trial on a laptop's Intel UHD 620 in December 2026, the view turning, with
a ball of 768 triangles. The screen holds it to 16 ms a frame at best:

| | First picture | A frame | Memory |
|---|---|---|---|
| 10,000, each its own, as the window draws now | 2.3 s | 458 ms | 1,267 MB |
| 10,000 drawn together, corners shared | 0.3 s | 24 ms | 129 MB |
| 100,000 drawn together, corners shared | 0.4 s | 131 ms | 142 MB |
| 100,000 drawn together, 48 triangles each | 0.4 s | 20 ms | 142 MB |

So the window is to draw like objects together, leave out those out of view,
and draw far ones with fewer triangles. Done when 10,000 chairs open in under
a second and turn at 60 frames a second, and 100,000 at 30 or more, with
selecting, dragging, wireframe, glass and shadows as they are now.
