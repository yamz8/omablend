---
name: omablend
description: |
  Check, export, import and render Omablend 3D scenes (.omablend files) from
  the command line. Use for ANY request to inspect, validate, or convert an
  .omablend scene, to turn one into Wavefront OBJ, glTF (.glb) or STL for
  another 3D tool or a 3D printer, to turn an OBJ into a scene, or to render
  a scene's camera view to a PNG, or its animation to a PNG sequence or an
  MP4 video.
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

An object may be parented to another with `"parent": 0`, the parent's place
in `objects` counting from 0 (names needn't be unique); it may come before
its parent in the list. Its `position`, `rotation` and `scale` are still its
own place in the scene, not relative to the parent: the link only makes
moving the parent in the window carry its children. Exports ignore links, as
every object is already where it is. A parent that isn't in the list, an
object its own parent, or parents that loop back make the file fail to
check. Leave it out for an object with no parent.

An object's material is four more optional fields, each left out for its
default:

- `"metallic"`: 0 (default) to 1, from plastic to metal.
- `"roughness"`: 0 to 1, from mirror to matte; 0.6 by default.
- `"emission"`: 0 (default) up to 1000, how strongly the object glows in its
  own colour; 1 is its colour at full strength.
- `"shading"`: `"auto"` (default; faces meeting at under 40° are smoothed),
  `"flat"` (every face faceted) or `"smooth"` (smoothed across every edge).

A value of the wrong type or out of range makes the file fail to check,
naming the field. Only objects with a mesh have a material: on a light or a
camera these fields make the file fail to check too.

An object with a mesh may carry `"modifiers"`, applied in the order listed,
which change how its mesh is drawn, exported and rendered without changing
the `mesh` the file holds:

```json
"modifiers": [
  {"type": "mirror", "axes": [true, false, false]},
  {"type": "array", "count": 4, "offset": [2.2, 0, 0], "enabled": false},
  {"type": "subdivision", "levels": 2}
]
```

- `mirror` adds a copy reflected about the object's own origin along each
  axis that is `true` (X, then Y, then Z, each mirroring what the ones before
  made). Vertices lying on the mirror plane are shared, not doubled, so half
  a shape whose open side lies on the plane mirrors into a closed one.
- `array` makes `count` copies in all (1 to 100, the original included),
  copy *i* moved *i* × `offset`. The offset is in scene units along the
  object's own axes, whatever its scale: a leg scaled to 0.1 across with
  offset `[2.2, 0, 0]` has its copy 2.2 units away.
- `subdivision` smooths the mesh as it stands at that point in the list by
  Catmull-Clark, `levels` times (a whole number, 1 to 4): each level splits
  every face of n corners into n quads and rounds the shape, so a cube
  becomes 24, 96, 384 faces and reads as a ball. Put it after a mirror to
  smooth across the seam; before an array to repeat the smooth shape. With
  `shading` left at `auto` a subdivided object is drawn and exported smooth.
- `"enabled": false` keeps a modifier without applying it; leave it out
  for true.

Arrays stacked on arrays multiply, and each subdivision level has four
times the faces; past 250,000 faces (or 1,000,000 vertices) an object's
copies stop there, and a subdivision stops at the highest level that fits
(none, if even one wouldn't). An unknown `type`, a missing field or another
type's, a count outside 1 to 100, an offset beyond 10,000, levels outside 1
to 4, more than 16 modifiers, or modifiers on a light or a camera make
the file fail to check, naming the object and the modifier (both counted
from 1).

Four legs of a table from one: a leg at `[1.1, 0.48, 0.6]` scaled
`[0.1, 0.96, 0.1]` with `{"type": "array", "count": 2, "offset": [-2.2, 0, 0]}`
then `{"type": "array", "count": 2, "offset": [0, 0, -1.2]}` stands at
x = ±1.1, z = ±0.6.

### Lights, cameras and the render

Objects of kind `sun`, `point` and `spot` are lights and `camera` is a
camera. They have a position and rotation but no mesh (don't give them one)
and no scale (it is read as 1). A light's `color` is the colour it shines; a
sun shines along its local -Z, as does a spot, so a spot pointing straight
down has rotation `[-90, 0, 0]`. A camera looks along its local -Z too.

```json
{"name": "Key", "kind": "sun", "position": [0, 4, 0], "rotation": [-50, 20, 0],
 "scale": [1, 1, 1], "color": "#fff4e0", "light": {"strength": 1.5}},
{"name": "Lamp", "kind": "spot", "position": [2, 3, 1], "rotation": [-90, 0, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "light": {"strength": 20, "angle": 50, "shadows": false}},
{"name": "Camera", "kind": "camera", "position": [4, 3, 6], "rotation": [-20, 33, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "camera": {"fov": 40, "active": true}}
```

Every field of `light` and `camera` is optional:

- `light.strength`, 0 to 1000: a sun's brightness (default 1); a point or
  spot light's at one unit away, falling off as 1 / (1 + distance²) (default
  10).
- `light.angle`: a spot's cone, edge to edge, 1 to 170 degrees (default 45).
- `light.shadows`: whether it casts shadows (default true).
- `camera.fov`: its vertical field of view, 5 to 150 degrees (default 50).
- `camera.active`: the camera renders come from; at most one. With none
  marked, the first camera renders.

A render is lit by the scene's own lights once it has at least one visible
light, with a built-in studio image dimly behind them for metal to reflect;
a scene with no visible light gets the studio's own key light instead, so it
is never black. (The window's material preview is lit the same way; its
solid and wireframe views always use the studio lighting.) Lights and cameras
are left out of every export.

The render's settings sit at the root, all optional: `"render": {"width":
1920, "height": 1080, "background": "#404040", "transparent": false}`
(sizes 16 to 4096; a transparent background leaves the PNG's alpha clear).

### Animation

Objects can be animated with keyframes. The scene's frame range and speed
sit at the root, all optional and whole numbers: `"animation": {"first": 1,
"last": 120, "fps": 24}` (frames 0 to 100000, `last` not before `first`;
1 to 120 frames a second; those are the defaults). An object animates with
`tracks`, at most one per channel, each with its keys in frame order, one
key per frame:

```json
{"name": "Ball", "kind": "sphere", "position": [0, 0.5, 0], ...,
 "tracks": [
   {"channel": "position", "keys": [
     {"frame": 1, "value": [0, 0.5, 0], "ease": "smooth"},
     {"frame": 24, "value": [3, 0.5, 0], "ease": "linear"},
     {"frame": 48, "value": [3, 2, 0], "ease": "smooth"}]},
   {"channel": "rotation", "keys": [
     {"frame": 1, "value": [0, 0, 0], "ease": "linear"},
     {"frame": 48, "value": [0, 720, 0]}]},
   {"channel": "visible", "keys": [{"frame": 40, "value": 0, "ease": "constant"}]}
 ]}
```

- Channels: `position`, `rotation`, `scale` and `visible` on any object;
  `color` on a mesh or a light; `metallic`, `roughness` and `emission` on a
  mesh; `strength` on a light; `fov` on a camera.
- `value` is three numbers for position, rotation, scale and color (each
  colour part 0 to 1), one number for the rest, in the same ranges as the
  object's own fields; `visible` is 0 or 1.
- Rotation keys are degrees exactly as keyed, never wrapped: 0 to 720 turns
  twice.
- `ease` says how the value goes on to the next key: `constant` holds it,
  `linear` goes straight, `smooth` (the default) eases out and in, never
  overshooting. Before the first key a channel holds the first key's value,
  after the last the last's. Visibility always steps.
- A channel with no track shows the object's own field at every frame: the
  object's `position`, `rotation`, `scale`, colour and the rest are its rest
  pose.
- Keys are where things are in the scene, like the rest pose, never relative
  to a parent. A child is carried by how far its parent is shown from the
  parent's rest pose at that frame, so a child of an animated parent moves
  with it; its own keys come before that carry. In the window, an edit to a
  channel with a track sets a key at the current frame; moving a parent's
  rest pose (a channel it has no track of) carries its children's rest poses
  as before but leaves their keys alone, and a parent's key carries nothing
  until a frame is shown, so nothing is ever carried twice.

An unknown channel or ease, a channel the object can't have, two tracks of
one channel, a track with no keys, keys out of order or two on one frame, a
frame outside 0 to 100000, a value of the wrong shape or out of range, more
than 10000 keys in a track, or `animation` settings out of range make the
file fail to check, naming the object, the track and the key (each counted
from 1).

You may write or edit the file directly. Then:

1. Check it: `omablend check scene.omablend --json` validates the file and lists
   its objects, each with its transform and colour; a mesh with its vertex and
   face counts and its `metallic`, `roughness`, `emission` and `shading`; a
   light with `light` (`strength`, `shadows`, and a spot's `angle`); a camera
   with `camera` (`fov`, and `active` for the one that renders); an object
   with modifiers with `modifiers` (each with `enabled` spelled out) and
   `evaluated` (`vertices` and `faces` with the modifiers applied, and `cut`
   when a limit stopped the copies or the levels), its own `vertices` and `faces` being
   the mesh's before them; a child
   with `parent`, its parent's place in the list; an animated object with
   `tracks` (each `channel`, its number of `keys`, and the `first` and
   `last` keyed frames); and the scene's `render` settings and `animation`
   (`first`, `last`, `fps`, how many objects are animated as
   `animatedObjects`, and all their `keys`). Objects are listed at rest. A
   problem names the object by its number, counting from 1.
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
     An animated scene's file also carries one animation, "Animation": each
     object that moves over the scene's range (by its own tracks or carried
     by a moving parent, a light or camera parent included) gets a
     translation, rotation and scale key per frame, in seconds from 0 at the
     scene's fps; the nodes themselves hold the rest pose. Visibility,
     colour, material, light and camera settings aren't animated in glTF.
     `--json` then reports `animation` (`animatedObjects`, `frames`, `fps`).
     The other formats hold the scene at rest.
   - `.stl` writes binary STL for printing: the whole scene as one solid,
     transforms baked in, turned Z up. One scene unit is one STL unit, which
     slicers read as a millimetre, so scale the scene first if that matters.

To render: `omablend render scene.omablend out.png --json` draws the active
camera's view at the scene's render size (or `--size 640x360`), with each
object's material (metal reflecting the studio image, emission glowing),
shadows, ambient occlusion and antialiasing and without hidden objects, and
writes the PNG atomically. It needs a GPU, which it reaches through an X
display (XWayland on a Wayland desktop), so `DISPLAY` must be set; where Qt
can only draw in software (no GPU or display, or `QT_QUICK_BACKEND=software`)
it fails saying so, and a scene with no camera fails too. Look at the PNG to
check the framing.

An animated scene renders the frame it opens on (its first). To render
another, or the animation:

- `omablend render scene.omablend out.png --frame 12` renders frame 12 to
  `out.png`.
- `omablend render scene.omablend shot.png --frames` renders every frame of
  the scene's range, a PNG each, named after the output with the frame
  number padded to four digits: `shot-0001.png`, `shot-0002.png`, and on
  (frame 0 is `shot-0000.png`). `--frames 10-20` renders that range instead.
- `omablend render scene.omablend shot.mp4` (or any output with `--video`)
  renders the range (all of it, or `--frames A-B`) and encodes it with
  `ffmpeg` to an H.264 MP4 in yuv420p at the scene's fps, an odd size padded
  by a pixel; a transparent background is laid over the render's
  `background` colour. The frames go to a temporary folder and are removed,
  unless `--keep-frames`, which keeps them beside the video as
  `shot-0001.png` and on.

These print progress on stderr, a line per frame. `--json` gives `first`,
`last`, `frames` (how many), `fps`, `width`, `height`, `camera`, `pattern`
(a sequence) or `mp4` (a video), and `written`, every file written. Before
drawing anything they refuse a range that is backwards or outside 0 to
100000, a scene with no camera, a video with no `ffmpeg` on `PATH`, and an
output folder that can't be written; then, as for one image, a machine with
no GPU. A run that fails leaves none of its files behind (a killed one
may leave its frames).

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
