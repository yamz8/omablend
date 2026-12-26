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
| Opening 10,000 chairs in the window | 0.8 s (was 10.6 s) | not measured |
| Turning the view, 10,000 chairs | 16 ms a frame, 18 with all in view (was 338) | not measured |
| Turning the view, 100,000 chairs | 18 ms a frame, 21 with all in view | not measured |
| Moving one object, 1M faces, and saving | 1.9 s, the whole run (was 8.2 s) | 0.6 s |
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
   that hold a shared mesh once, a window that draws like objects together, and
   collections. There are no asset libraries.
3. **A graph that works out only what changed.** Modifiers, constraints,
   drivers, simulations and nodes as one kind of thing. A lathe or a boolean
   stays adjustable after it is made. Here so far: booleans that follow what
   cuts, numbers with names, formulas in any field and objects that follow a
   path, and recipes, shapes made by a graph of nodes and formulas whose
   inputs are numbers and other objects, with a board in the window to change
   its nodes on, and numbers that have keys. A recipe is worked out whole when
   one input changes.
4. **One list of operations.** The command line, the window, the help and undo
   made from it, each change recorded with who made it. Plugins add to it.

## 2. What people do in Blender

- **Looks:** traced renders and their passes, glass, clear coat, sheen and skin, shared
  and several materials per object, and tracing in the viewport are here; next, brushed
  metal (which the window's renderer can't draw), fog, procedural textures,
  id mattes with soft edges (Cryptomatte), a GPU tracer.
- **Shape:** UV unwrapping, live booleans, curves, text and recipes, our geometry nodes, parts that flow
  into one another, sculpting and
  remeshing, with brushes in the window, bevels and walls as modifiers (here), knife, bridge, brushes that
  make faces as they go.
- **Motion:** a graph of the keys' curves, bones, skinning, limbs that reach, shape keys, rigid
  bodies, cloth that comes to rest and cloth that moves, with wind (here),
  hair, fur and grass (here), constraints and particles.
- **Exchange:** textures from and to glTF, FBX import, and USD export and import with lights,
  cameras and keys, and meshes that bend in its export (here); skins to and from USD, `.blend` through an installed Blender.

## 3. What Blender with an agent bolted on can't do well

- **Promises a scene keeps.** "The cup rests on the tray", "the seat is 45 cm
  high": saved with the scene and checked after every change, whoever made it.
  Here; next, rules that hold through an animation, and mending a broken one.
- **Changes you can read.** "Moved 3, recoloured 1, broke 1 contact", with
  before and after pictures, for every edit. Here: from `edit` and `diff`, and
  in the window, which outlines an agent's change and shows it before and after.
- **Branches.** Several agents try variants at once; the person compares them
  side by side and takes parts of each. Here, from the command line
  (`omablend variant`) and in the window (`V`).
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

The window draws objects of one shape and look together, leaves out those out
of view, and draws far ones with fewer triangles, within about a quarter of
a pixel of the full shape. An object stays on its own while it is edited, or if it is glass,
is mirrored by its scale, or has fewer than eleven like it. Measured on a
laptop's Intel UHD 620 in December 2026, with chairs of 768 triangles, all of
them in view:

| A frame | 10,000 | 100,000 |
|---|---|---|
| Turning the view, solid | 18 ms | 21 ms |
| Turning the view, material preview with shadows | 24 ms | 25 ms |
| Turning the view, wireframe | 25 ms | 28 ms |
| Dragging one | 17 ms | 27 ms |
| Selecting one after another | 16 ms | 33 ms |
| Moving all of them at once | 44 ms | 311 ms |
| First picture | 0.8 s | 2.6 s |
| Memory | 232 MB | 464 MB |

What is left: moving 100,000 at once, where each is still placed on its own,
and opening them.
