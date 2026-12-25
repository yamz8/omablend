---
name: omablend
description: |
  Build, change, check, export, import and render Omablend 3D scenes
  (.omablend files) from the command line. Use for ANY request to make or
  change a 3D scene, model or animation, to inspect, validate, or convert an
  .omablend scene, to turn one into Wavefront OBJ, glTF (.glb), USD (.usda, .usdz) or STL for
  another 3D tool or a 3D printer, to turn a glTF, FBX, USD or OBJ into a scene, to
  work on the scene a person has open in the Omablend window, or to render
  a scene's camera view to a PNG, or its animation to a PNG sequence or an
  MP4 video.
---

# Omablend

Omablend is a small keyboard-driven 3D modeler. A scene is one `.omablend`
file: JSON listing objects, each with a name, the primitive it started as
(`kind`: cube, sphere, cylinder, cone, torus, plane, or `mesh` for one imported
from another tool), a position, a rotation (`[x, y, z]`, in
degrees), a scale, a colour, and its own polygon mesh. The three turns of a
rotation are made about the scene's own axes, which don't turn along: first
about Z (its roll), then about X (its tilt), then about Y (its heading). So a
tilted camera swings round with Y alone and its horizon stays level. The scene
is Y up, and a primitive at scale 1 is one unit across. To build or change a
scene, use `omablend edit` (see "Building and changing a scene" below) rather
than writing this JSON by hand.

```json
{
  "format": "omablend",
  "version": 3,
  "objects": [
    {"id": "k7m2xq9d", "name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
     "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4"},
    {"id": "r3vt8hje", "name": "Wedge", "kind": "mesh", "position": [2, 0, 0],
     "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#b8bcc4",
     "mesh": "c4hrtw8s"}
  ],
  "meshes": {
    "c4hrtw8s": {"vertices": [[-0.5, -0.5, -0.5], [0.5, -0.5, -0.5], ...],
                 "faces": [[4, 5, 7, 6], [1, 0, 2, 3], ...]}
  }
}
```

An object's `id` is its own for good, whatever it is renamed to and wherever
it moves in the list. Anywhere an operation or an option names an object,
`"#k7m2xq9d"` is that one. Leave `id` out when writing a file by hand: it is
given one. Objects that name the same `mesh`, or the same `material` (a set of
colour and surface fields under `materials` at the root, in place of the
object's own), share it, and a change to it is a change to all of them.
`"mesh": {"copyOf": "c4hrtw8s"}` is a mesh of its own that is still like that
one. A mesh may also be written in the object itself, as
`"mesh": {"vertices": ..., "faces": ...}`.

Files from before version 3 open as they did. The first save over one keeps
it beside the new file as `<name>.version-2.omablend`, as an older Omablend
can't open the new one (`keptOld` in the result of `edit`).

The mesh is in the object's own space, before its transform. Each face lists
three or more vertex numbers, counting from 0, counter-clockwise as seen from
outside; quads and larger polygons are kept as they are. An object without a
`mesh` has its kind's primitive, and one is only written once its shape was
changed; a `mesh` object has no primitive and must carry its
mesh. A face that names a vertex that doesn't exist, or one vertex twice,
makes the file fail to open.

So does any value of the wrong type or out of the range given below: `check`
names the object, counted from 1, and the field.

A field Omablend doesn't know (`"metalic"`) doesn't stop a scene opening and
is kept in the file, but does nothing: `check`, `describe` and `edit` warn
about it and name the field it was probably meant to be.

An object may also have `"visible": false`: it is hidden in the window's
viewport, but is still part of the scene and of every export. Leave it out
for a visible object.

An object may be parented to another with `"parent": 0`, the parent's place
in `objects` counting from 0 (names needn't be unique); it may come before
its parent in the list. Its `position`, `rotation` and `scale` are still its
own place in the scene, not relative to the parent. Moving, turning or scaling
the parent, in the window or with `set`, writes its children's new places too:
scaling it makes them as much larger and spreads them about its position. To
change a parent and leave them as they are, give `set` `"alone": true`. Written
straight into the file a parent's new place carries nothing. A parent that isn't in the list, an
object its own parent, or parents that loop back make the file fail to
check. Leave it out for an object with no parent.

A scene may keep its objects in collections, named groups that can hold
others: `"collections": [{"id": "h7", "name": "House"}, {"id": "k2", "name":
"Kitchen", "parent": "h7"}]` beside `objects`, and `"collection": "k2"` on an
object, which is in one at most. A collection with `"visible": false` hides
everything in it, whatever each object says of itself. An id used twice, a
parent or a collection that isn't there, or collections that loop back make
the file fail to check. Prefer the operation `collection`, which sees to the
ids.

A scene may keep `rules` beside `objects`, each a promise checked after every
change: `{"id": "w4", "rule": "restsOn", "object": "k7", "with": "t8", "must":
true}`. Make them with the operation `rule`, not by hand.

An object's material is more optional fields, each left out for its
default:

- `"metallic"`: 0 (default) to 1, from plastic to metal.
- `"roughness"`: 0 to 1, from mirror to matte; 0.6 by default.
- `"emission"`: 0 (default) up to 1000, how strongly the object glows in its
  own colour; 1 is its colour at full strength.
- `"transmission"`: 0 (default) to 1, how much light goes through: 1 is clear
  glass, tinted by the object's colour (white for clear). Give it a low
  roughness, and render it with `--traced`, which bends light properly.
- `"ior"`: how strongly glass bends light, 1 to 3: water 1.33, glass 1.5
  (default), diamond 2.4.
- `"shading"`: `"auto"` (default; faces meeting at under 40° are smoothed),
  `"flat"` (every face faceted) or `"smooth"` (smoothed across every edge).
- `"clearcoat"`: 0 (default) to 1, a layer of clear varnish on top with a
  glint of its own, and `"clearcoatRoughness"` 0 (default) to 1. Car paint is
  `"metallic": 0.6, "roughness": 0.4, "clearcoat": 1`.
- `"sheen"`: 0 (default) to 1, the soft light on the edges of cloth, with
  `"sheenRoughness"` (0.2 satin, 0.5 velvet and the default, 1 felt) and
  `"sheenColor"` (`"#ffffff"`). Give cloth a `roughness` near 1.
- `"subsurface"`: 0 (default) to 1, how much of the matte colour is light that
  goes in, wanders and comes out elsewhere, as in skin, wax, marble and milk.
  `"subsurfaceRadius"` is how far it goes between turns in scene units (0.1),
  so scale it with the object: about a tenth of its width for wax, a
  hundredth for a head. `"subsurfaceColor"` (`"#ffffff"`) is how far each
  colour goes of that: `"#ff5938"` for skin, where red goes farthest. The mesh
  must be closed; an open one, as a plane, has no inside and looks plain.

**Sheen and subsurface show only with `render --traced`** and in the window's
traced view: its material preview, `look` and the plain render draw the surface without them (`render --json` says so
in `warnings`). The clear coat shows in all but `look`'s plain views. Clear
glass (`transmission` 1) shows none of the three. None can be keyed.

Only objects with a mesh have a material: on a light or a camera these fields
make the file fail to check.

#### Several materials on one object

A table's top and its legs, a window's frame and its pane: give the faces a
material by name with the operation `paint`, rather than making an object of
each.

```json
[{"op": "paint", "object": "Table", "material": "Top", "faces": "top", "texture": {"image": "builtin:wood"}},
 {"op": "paint", "object": "Table", "material": "Top", "roughness": 0.3},
 {"op": "paint", "object": "Table", "material": null, "faces": [7, 8]}]
```

The first makes "Top" and has faces wear it, the second changes it, and the
third gives two faces back to the object's own material, which `set` changes.
`rename` and `remove` do as they say. `faces` are the object's own, before its
modifiers, which carry the materials along. Faces are smoothed across the
seam. `shading` is the whole object's, and only its own material can be keyed.
`describe` lists an object's `materials` with how many faces wear each, once
it has any but its own.

In the file they stand with the material as `"parts": [{"name": "Top",
"color": "#aa5522", "roughness": 0.3}]`, and the mesh says which faces wear
them in the `whole` attribute `material` on `face`: 1 for the first, 2 for the
second, 0 for the object's own. Give a `mesh` that attribute and `paint` the
names in that order to make a shape with its materials at once.

An object joined into another brings its materials: its own is named after it
("Knob"), unless the other looks the same or has one that does, and its parts
keep their names, numbered where one that looks different has the name
("Legs 2"). While the join is live they follow that object, so change them
there: `describe` says `joinedFrom`. Once baked they are the object's, to
`paint`. Together they can have 64. A texture that isn't laid by a `uv` is laid
anew over the whole.

An object with a mesh may carry a `"texture"`, an image on its surface:

```json
"color": "#ffffff",
"texture": {"image": "builtin:wood", "size": 1.0, "rotation": 0}
```

- `"image"` (required): a builtin pattern (below), or a PNG or JPEG file,
  relative to the scene's folder. It multiplies the object's colour, so set
  the colour to `"#ffffff"` to see it as it is, or tint it (fabric is white
  for that).
- `"normal"`, `"roughness"`: optional maps, files as the image is. A normal
  map is OpenGL style (green up); the roughness map's red multiplies the
  `roughness` value. A builtin brings its own of both.
- `"size"`: the scene units one tile of the image covers, whatever the
  object's scale: a 4 × 3 wall with brick at 0.9 shows about 4.4 tiles
  across. Leave it out for the builtin's own size.
- `"rotation"`: degrees the image turns on the surface; `90` turns wood's
  grain the other way.
- `"fit"`: how the image lies. For a poster, a screen, a label or a book
  cover use `"face"`: the picture exactly once over the object's broadest
  side, whichever way that faces, with no `size` to work out. `"front"`,
  `"top"` or `"side"` name the side instead (across Z, Y or X). Give the
  object the picture's proportions (`describe` says its `pixels`) or it is
  stretched to the side. The opposite side shows it too, unmirrored.
  `"keep"` repeats it in tiles `size` wide, as high as the picture's
  proportions make them; `edit` writes it for a file's image that names no
  fit. `"stretch"` makes every tile a square: it is what a file without a
  `fit` means, so scenes from before look as they did, and `describe` says
  when it squeezes a picture that isn't square.

Coordinates are made from the shape: a sphere, and the side of a cylinder
or cone, are wrapped; every other face takes the image straight on from the
side it faces most. On a long object the image's horizontal runs along the
longest side, so wood's grain follows a table top, a leg, a shelf; brick,
tile, concrete, fabric and checker stay upright on walls. A rounded,
subdivided object shows seams where its faces turn from one side to the next.

The builtins, at their own tile size:

- `builtin:wood` light oak, grain along the image's horizontal; tile 1
- `builtin:planks` oak floor planks 0.2 wide, joints staggered; tile 2
- `builtin:brick` red brick in running bond, 0.225 by 0.075; tile 0.9
- `builtin:tile` pale ceramic tiles 0.3 square, grey grout; tile 0.6
- `builtin:concrete` grey cast concrete, pores and stains; tile 2
- `builtin:fabric` a white weave, dyed by the colour; tile 0.1
- `builtin:checker` black and white squares 0.5 across; tile 1

A URL, a `:/` path, or an unknown builtin makes the file fail to check. A
file that is missing, can't be read, or is larger than 16384 pixels on a
side never stops the scene: the object is drawn without it, and `check`,
`render` and the window say which file. Images over 4096 are drawn scaled
to it. Save As keeps paths working, relative where it can.

What it costs, warm, `render --size 640x360` on a laptop: a scene of 3
small file textures as fast as one without (about 0.8 s); one builtin
about 0.15 s more; a room using all seven builtins 1.36 s against 0.69 s without.
The first use of a builtin on a machine draws it, about half a second each,
and keeps it in the cache folder. glTF export embeds the images and the
coordinates; OBJ writes `vt`, `map_Kd` and copies the images beside the
.mtl. The window shows textures in the material view, not in solid.

### Curves and text

A curve stands where the mesh would, `"mesh": {"curve": {"points": [[0, 0, 0],
[1, 1, 0]], "radius": 0.05}}`, with the fields the `curve` operation takes;
its vertices and faces are made from it and never written. Text does the
same: `"mesh": {"text": {"string": "OPEN", "size": 0.4, "depth": 0.05}}`, with
the fields the `text` operation takes.

### Attributes

A mesh may keep named values, in the file under its `mesh` as `attributes`:

```json
"attributes": [
  {"name": "uv", "on": "corner", "type": "vector2", "values": [[0, 0], [1, 0], [1, 1], [0, 1], ...]},
  {"name": "crease", "on": "edge", "type": "number", "edges": [[0, 1]], "values": [1]}
]
```

- `on`: `point` (one for each vertex), `face`, `corner` (one for each corner
  of the first face, then of the second, and so on), or `edge`, which lists
  only the edges that aren't 0.
- `type`: `number`, `whole`, `flag` (true or false), `vector2`, `vector3` or
  `color` ([r, g, b, a]).
- Every edit and modifier brings them along: new points and corners blend
  the values around them, new faces take those of the face they came from,
  and `whole` and `flag` are never blended.
- `uv`, a `vector2` on corners, is where a texture lies: U along the image,
  V up it, 0 to 1 once across at `size` 1. A mesh without it has its texture
  laid by its shape, as above; remove it to go back to that. glTF and OBJ
  bring it in and take it out. `material` says which of the object's
  materials a face wears. Omablend draws by no other attribute yet:
  the rest are kept for you to read, and go along in a USD file, where a
  `number` on edges named `crease`, 0 to 1, is USD's own crease.
- `omablend describe --json` gives each one's name, kind, count, `min` and
  `max`; the values themselves are in the file.

An object with a mesh may carry `"modifiers"`, applied in the order listed,
which change how its mesh is drawn, exported and rendered without changing
the `mesh` the file holds:

```json
"modifiers": [
  {"type": "mirror", "axes": [true, false, false]},
  {"type": "array", "count": 4, "offset": [2.2, 0, 0], "enabled": false},
  {"type": "subdivision", "levels": 2},
  {"type": "boolean", "how": "difference", "with": 3},
  {"type": "bevel", "width": 0.02, "segments": 3}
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
- `boolean` cuts another object out of this one (`how`: `difference`, the
  default), joins it in (`union`) or keeps what both have in common
  (`intersection`), and stays live: move, turn, scale or reshape the other
  object and the hole follows. `with` names it by its place in the list or
  its `id`; Omablend writes the `id`. That object is then only a shape: it
  isn't drawn, exported or rendered, unless `"keep": true`. Both must be
  solid (closed), and two objects can't cut each other, round any number of
  others either. One that can't be done leaves the object as it was, and
  `describe` warns why. `"wears"` says whose materials the faces that come of
  the other have, `own` or `other`: left out, the other's for a union and this
  object's own for the rest.
- `bevel` cuts the edges back by `width` (scene units, default 0.05) in
  `segments` faces (default 1, flat; 3 or more is round). It takes the edges
  whose faces turn by more than `angle` degrees (default 30), found anew each
  time, so put it after a boolean and the hole's rim is bevelled wherever it
  moves. Or name an attribute on the edges in `marks` instead of `angle`: it
  takes those above 0, and a `number` scales the width (0.5 is half). Where the
  width would run into something it is narrower just there, and the
  operation's `trouble` says how narrow. Before a `skin` it is quick to play;
  before a `subdivision` it keeps edges tight.
- `solidify` gives a surface a wall `thickness` thick (scene units, default
  0.05): a plane, a sheet of cloth or an open lathe becomes a closed solid that
  can be printed or cut, and a closed mesh gets a hollow inside. `side` says
  where the wall goes: -1 (default) behind the surface, so the outside stays as
  it is, 1 in front, 0 half each. `"rims": false` leaves the open edges open,
  `"even": false` makes the wall thinner at corners than between them.
  Prefer it to modelling both sides of a cup, a hood or a leaf.
- `"enabled": false` keeps a modifier without applying it; leave it out
  for true.

Arrays stacked on arrays multiply, and each subdivision level has four
times the faces; past 250,000 faces (or 1,000,000 vertices) an object's
copies stop there, and a subdivision stops at the highest level that fits
(none, if even one wouldn't); a bevel makes fewer segments. An offset reaches 10,000 at most, and an object
has at most 16 modifiers; a missing field, or another type's, and modifiers on
a light or a camera make the file fail to check.

Four legs of a table from one: a leg at `[1.1, 0.48, 0.6]` scaled
`[0.1, 0.96, 0.1]` with `{"type": "array", "count": 2, "offset": [-2.2, 0, 0]}`
then `{"type": "array", "count": 2, "offset": [0, 0, -1.2]}` stands at
x = ±1.1, z = ±0.6.

### Recipes: shapes made from numbers

A `recipe` modifier makes the object's shape from a few numbers, and can be
changed at any time: 14 steps instead of 12, a longer fence, other books.
Reach for one whenever a thing repeats, follows a path, is strewn about, or
the person may want to change its measures later. Prefer it to many objects or
to a mesh worked out in a script.

```json
[{"op": "add", "kind": "cube", "name": "Stairs", "modifiers": [
   {"type": "recipe", "recipe": "builtin:stairs", "inputs": {"steps": 14, "width": 1.2}}]},
 {"op": "modifier", "object": "Stairs", "index": 0, "inputs": {"rail": 0}}]
```

- `omablend recipe` lists those Omablend comes with and their inputs: a sofa or
  armchair, table, bed, lamp, plant, bookcase, books, cushions, curtain,
  kitchen, door, window, stairs, spiral stairs, fences, bricks, a softbox on
  its stand, gears and knurls, copies in a circle, marks round a dial, things
  scattered over a surface (or round an area of it) or set along a curve.
  `omablend recipe stairs` prints one whole, to start your own from.
- `omablend recipe --nodes` lists every node, field and function. Read it
  before writing a recipe. `omablend recipe mine.json` checks yours.
- Every number can be a formula: `"index * run"`,
  `"if(index % 5, 0.01, 0.02)"`, `"0.8 + 0.2 * random(index)"`.
- The object's own mesh is `base` in the recipe; one that doesn't use it makes
  its shape from nothing, so any kind will do. Leave the object's scale at 1,
  or everything the recipe makes is scaled by it.
- An input can be another object, given by name or index: the ground stones
  lie on, the curve a fence follows. Move or reshape that one, and the shape
  follows. It stays visible; hide it with `"visible": false` if it is only a
  guide.
- A recipe can name `materials` and paint its parts with them (a node
  `paint`): the window's panes are in its `Glass`, the bookcase's books in its
  `Books`, a staircase's rail in its `Rail`, and the rest in the object's own.
  `{"op": "paint", "object": "Stairs", "material": "Rail", "color": "#b08d57"}`
  changes one on that object alone.
- To place or hide a part by itself, have two objects wear the recipe with the
  same inputs and set `shows` to another node on each: `"shows": "case"` and
  `"shows": "books"`.
- A recipe written whole in an operation belongs to the scene by its name.
  Another object wears it by that name, and the `recipe` operation changes it
  for all of them at once.
- One that can't be made leaves the object's mesh as it was, and says why in
  the result's `trouble` and in `describe`.

In the file each recipe is written once, in `"recipes"`, by name:

```json
"recipes": {"Posts": {"inputs": {"count": 5}, "nodes": {...}, "result": "posts"}},
"objects": [{..., "modifiers": [{"type": "recipe", "recipe": "Posts", "inputs": {"count": 9}}]}]
```

### Numbers and formulas: change one, and the rest follows

Give a thing the measures a person may want to change as numbers, on the object
at its top, and have formulas place and size its parts. Then "make the sofa
20 cm wider" is one number, not twelve positions.

```json
[{"op": "number", "object": "Sofa", "numbers": {"width": 2.1, "arm": 0.18, "seat": "(width - 2 * arm) / 3"}},
 {"op": "drive", "object": "Left arm", "drives": {"position.x": "arm / 2 - width / 2", "scale.x": "arm"}},
 {"op": "drive", "object": "Seat 2", "drives": {"scale.x": "seat - 0.01"}},
 {"op": "number", "object": "Sofa", "numbers": {"width": 2.3}}]
```

- The parts are the children of the object with the numbers (`parent`). A
  formula knows the numbers of its own object and of everything above it, the
  nearest of a name first. Copies of the whole, made in one `duplicate` with its
  parts, have numbers of their own.
- `drives` sets one number of a channel each: `position.x`, `rotation.y`,
  `scale.z`, `color.r`, or `roughness`, `metallic`, `emission`, `strength`,
  `fov`, `focus`, `blur`, `visible`, `along`. A child's position and rotation
  are measured from its parent, along the parent's axes, in scene units, so the
  whole can be moved and turned.
- Besides numbers a formula knows `frame` (`"(frame - 1) * 6"` turns a fan;
  `"smooth(24, 48, frame) * 90"` opens a door), `value` (what the object's keys
  say there, or its rest: `"value + 0.05 * sin(frame * 15)"`) and `along` (see
  below). Functions are those of recipes; angles are in degrees.
- A recipe's number can be one too: `"inputs": {"steps": "round(height / 0.18)"}`.
- A number can have keys, on the channel `number.` and its name, and then all
  that is made of it moves, a recipe's shape as well: `{"op": "key", "object":
  "Curtain rail", "channel": "number.open", "keys": [{"frame": 1, "value": 0},
  {"frame": 60, "value": 1}]}`. One that is a formula can't.
- What a formula sets can't be set by hand: the refusal names the formula.
  `null` takes a formula or a number away, and the object stays where it is.

### Following a path

`follow` puts objects on a curve. How far along it they are, in scene units, is
the channel `along`, to key like any other. A train:

```json
[{"op": "follow", "objects": ["Loco", "Wagon 1", "Wagon 2"], "path": "Track", "along": 6, "gap": 2.4},
 {"op": "key", "object": "Loco", "channel": "along", "keys": [
   {"frame": 1, "value": 6, "ease": "easeIn"}, {"frame": 120, "value": 30}]},
 {"op": "drive", "objects": ["Loco wheel 1", "Loco wheel 2"], "drives": {"rotation.x": "along / 0.45 * 57.2958"}}]
```

- Each of several `objects` with a `gap` keeps that far behind the one before,
  on the same path, whatever it does; key only the first. `behind` adds one.
- They face the way the path goes, +Z ahead and level across; a camera or a
  light looks ahead. `turn` is for one built facing another way
  (`[0, -90, 0]` where its +X is its front) and `"face": false` leaves the
  rotation free, as for a camera on a rail that has `lookAt` keys.
- `offset` is to the left of the path, up and ahead: `[0, 0.45, 0]` stands on it.
- A wheel is a child of what follows, and turns `along / radius * 57.2958`
  about its axle.
- Past an end it goes straight on, and round a closed path for as long as
  `along` grows. The result's `path` says how long the path is.

### Lights, cameras and the render

Objects of kind `sun`, `point`, `spot` and `area` are lights and `camera` is a
camera. They have a position and rotation but no mesh (don't give them one)
and no scale (it is read as 1). A light's `color` is the colour it shines; a
sun shines along its local -Z, as do a spot and an area light, so a spot
pointing straight down has rotation `[-90, 0, 0]`. A camera looks along its
local -Z too. X tilts it (below 0 is down), Y is its heading (0 looks along
-Z, 90 along -X, -90 along +X, 180 along +Z) and Z rolls it; `edit` works them
out from `lookAt`.

```json
{"name": "Key", "kind": "sun", "position": [0, 4, 0], "rotation": [-50, 20, 0],
 "scale": [1, 1, 1], "color": "#fff4e0", "light": {"strength": 0.5}},
{"name": "Lamp", "kind": "spot", "position": [2, 3, 1], "rotation": [-90, 0, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "light": {"strength": 0.4, "angle": 50, "shadows": false}},
{"name": "Softbox", "kind": "area", "position": [-2, 2.5, 2], "rotation": [-35, -45, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "light": {"strength": 1.5, "width": 1.2, "height": 1.8}},
{"name": "Camera", "kind": "camera", "position": [4, 3, 6], "rotation": [-20, 33, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "camera": {"fov": 40, "active": true}}
```

Every field of `light` and `camera` is optional:

- `light.strength`, 0 to 1000 (default 1 for a sun, 4 for an area light, 10 for a point or spot
  light; `edit` adds point and spot lights at 4). What it gives is under
  "Lighting that works the first time" below: much less than you may guess.
- `light.angle`: a spot's cone, edge to edge, 1 to 170 degrees (default 45).
- `light.width`, `light.height`, `light.shape`: what an area light shines
  from, in scene units (default 1 by 1), and `rectangle` (default) or `disc`,
  whose `width` is its diameter. See "Softboxes" below.
- `light.shadows`: whether it casts shadows (default true). They suit the
  scene's size: a lamp 10 cm tall in a scene built in metres casts one too.
- `camera.fov`: its vertical field of view, 5 to 150 degrees (default 50).
- `camera.active`: the camera renders come from; at most one. With none
  marked, the first camera renders.
- `camera.focus` and `camera.blur`: depth of field, below.

A render is lit by the scene's own lights once it has at least one visible
light, with a built-in studio image dimly behind them for metal to reflect;
a scene with no visible light gets the studio's own key light instead, so it
is never black. In a new scene something glowing brightly (a screen, a lamp's
shade) counts as a light too and puts that key light out; see `key` under
"The environment". (The window's material preview is lit the same way; its
solid and wireframe views always use the studio lighting.) A sky or an image
can light the scene instead of the studio: see "The environment" below.
Suns, points, spots and cameras go along in `.glb`, `.usda` and `.usdz`, and
area lights in USD alone: glTF has none, so they are left out of a `.glb` and
named in `leftOut`. `.obj` and `.stl` hold shapes alone. No export holds the
environment.

#### Lighting that works the first time

A render shows each surface as its own colour times the light falling on
it. In a scene whose `view` is `standard` (any file that doesn't say) that is
clipped at white: a white surface is full white at a brightness of 1, and
anything over that is lost. A new scene is `filmic`: the same up to 0.4, and
above that easing toward white, which takes a light of 16 (see "The
picture" below). The light
on a surface adds up from every light that reaches it:

- a sun gives 0.96 × strength;
- a point or spot light gives 0.95 × strength / (1 + d² / 10), with d the
  distance to the surface (so strength 10 at 4 units gives 3.7, far too
  much);
- an area light gives 5 × strength / d² from well away, as much as a point
  light of its strength 3.2 units off, and levels off nearer than its own size;
- each times the cosine of the angle it strikes at (full when the surface
  faces the light);
- and the studio image adds about 0.3 wherever the scene has lights.

So aim for about 1 in all on the brightest surface the camera sees. The
simplest way is `edit`'s `brightness`, the light wanted where the light
points, with `lookAt`; it works out and stores the strength:
`{"op": "add", "kind": "spot", "name": "Key", "position": [2.5, 3.5, 2.5],
"lookAt": "Ball", "brightness": 0.5}`. It is measured at the point or the
object's centre that `lookAt` names; on a point light, which shines every
way, `lookAt` only says where. These brightnesses come out well exposed
first time, with lights 2 to 10 units away; they already allow for lights
striking at an angle and overlapping, so use them as they are:

| light | light or mid surfaces in view | only dark surfaces in view |
|-------|-------------------------------|----------------------------|
| key   | 0.5                           | 1.0                        |
| fill  | 0.15                          | 0.3                        |
| rim   | 0.3                           | 0.6                        |

"Dark" means nothing in the picture lighter than about `#505050`, floor
included; if anything lighter is in view, use the first column. A spot makes
a good key and rim, a point light a good fill; in a room, a sun through the
window can be the key and a lamp the third light. A light near a wall or
floor lights that surface most: give it a brightness for the nearest
surface, not for what it is aimed at beyond. It works for an area light too,
whatever its size. Written by hand as a strength, a
sun's is the brightness, and a point or spot light's at d units is brightness ×
(1 + d² / 10) / 0.95: a key at 4 units 1.37. One light alone (a single sun or
spot) can be the key with no fill or rim. A light behind the subject also
lands on the floor the camera sees, so aim it at the subject. Don't fix a
white floor by darkening it: lower the light.

**Softboxes.** An `area` light is a flat panel that shines from its front,
evenly: what lights products, portraits and most interiors. The larger it is
beside its distance the softer its shadows; its size doesn't change how much
light it gives in all. A softbox 1.2 by 1.8 at 2 units from a bottle, one pale
strip (0.3 by 1.8) behind it for the edge, is a product shot:
`{"op": "add", "kind": "area", "name": "Softbox", "position": [-2, 2, 1.5],
"width": 1.2, "height": 1.8, "lookAt": "Bottle", "brightness": 0.6}`. A window's
daylight is one as large as the window, just inside it, pointing in. Glossy
things show it as a bright panel; the camera doesn't see it itself, nor does it
cast a shadow. `--traced` draws all that as it is. The window and the plain
render light by it from its middle, a little softened, and show no panel in
what shines, so judge a softbox by a traced draft.

`render` says how the picture came out on its second line, `Exposure: 0.3%
blown out to white, 0.0% black, mean brightness 0.62 ...`, leaving out the
background and what glows. More than 2% blown out is too bright. A mean under
0.2, or a quarter black, with hardly anything brighter than 0.5 is too dark (a
lit thing on black is fine). It adds a sentence saying so, with the exposure
that would put it right when one would. `--json` has the same under
`exposure`: `blownOut`, `black`, `brightness`, `highlight` (what a
twentieth of the picture is brighter than), `counted` (the share that
isn't background), `verdict` (`ok`, `too bright`, `too dark`), `advice`, `stops`
(the exposure used) and, when it isn't ok, `recommendedStops`: the `exposure`
that would put it right.

The render's settings sit at the root, all optional: `"render": {"width":
1920, "height": 1080, "background": "#404040", "transparent": false}`
(sizes 16 to 4096; a transparent background leaves the PNG's alpha clear).

#### The picture: exposure, highlights and white balance

Three more fields of `render` say how the scene's light becomes a picture,
the same in the window's material and traced views, a plain or traced render
and every frame of a video. `edit`'s `scene` operation sets them:
`{"op": "scene", "exposure": 1.5, "view": "filmic", "whiteBalance": 3200}`.

- `exposure`: stops, -10 to 10 (default 0). Each doubles or halves the light,
  so 1 is twice as bright. When a picture is well lit but too dark or bright as
  a whole, change this and leave the lights alone.
- `view`: `filmic` lets highlights roll off, so a bright lamp or a window
  keeps its shape and colour rather than ending in flat white; colours in
  ordinary light (up to 0.4 of full white, `#aaaaaa`) are exactly as given. A
  white card in a light of 1 is `#dadada`. `edit --new` and the window's new
  scenes write it. `standard`, what a file without the field means, is as
  scenes always looked; turn an old one to `filmic` if its highlights burn out.
- `whiteBalance`: the temperature in kelvin of the light that comes out
  white, 2000 to 12000 (default 6500, daylight). In a room lit by warm lamps,
  3200 to 4500 takes the orange out; above 6500 warms the picture.

**Let it be found**: `render --exposure auto` finds the stops that suit the
picture, draws it with them and says which, changing nothing in the scene;
keep them with the `scene` operation. In a video the first frame's serve for
all. `--exposure 1.5` tries a number. The background colour stays exactly as
chosen whatever these are, and `--passes` keeps the light as it was.

#### The environment: studio, sky or image

What lights the scene from all round, and shows in metal, sits at the root
too, all optional: `"environment": {"kind": "sky", "sunHeight": 35,
"strength": 1, "rotation": 0, "visible": false}`. Without it the scene has
the studio, exactly as above.

- `kind`: `studio` (the default), `sky` (made by Omablend, with a sun) or
  `image` (a panorama of your own).
- `sunHeight`: the sky's sun, 0 (on the horizon) to 90 degrees (default 35).
  Low suns are warm, dim and long-shadowed; high ones white.
- `image`: an equirectangular panorama, twice as wide as it is high: a
  Radiance `.hdr` (best), or a `.png` or `.jpg`, read as low range. A local
  path, relative to the scene's folder; URLs are refused. OpenEXR isn't
  read. The middle of the image faces +X, its left edge -X.
- `strength`: scales the environment's light, 0 to 100 (default 1).
- `rotation`: turns it about the vertical, 0 to 360 degrees. At 0 the sky's
  sun is behind a camera that looks along -Z, a little to its right, so
  the front is lit; 90 puts it on the right (+X), 180 ahead (backlight).
- `key`: whether the studio's key light shines: `on`, `off`, or `auto`, which
  new scenes have: off once a light, or something that glows enough to light
  the scene, is there. A file without it follows the old rule, in which only a
  light puts it out; `describe` warns when what glows then shares the scene with
  it. `{"op": "scene", "environment": {...}}` without `key` leaves it as it is.
- `visible`: shows it behind the scene instead of `background`. A
  `transparent` background still wins.

The sky's sun is a real sun light with a shadow, and it always shines;
the scene's own lights add to it. So don't add a scene sun under a sky:
`describe` warns of two suns. Light a sky or image scene with nothing
else, or add the odd spot at fill strength (0.15) for an accent. An image
is scaled so its brightest side gives about 1.2 to a matte surface facing
it, whatever the file's own levels; it lights softly and casts no shadow.

Measured on a light floor with a chrome, a glossy and a matte ball, with no
other light (the exposure report's mean brightness; all `ok`, none blown
out):

| environment     | sun brightness, colour | mean |
|-----------------|------------------------|------|
| studio          | (key light)            | 0.70 |
| sky, sunHeight 0 | 0.43, #ff8542         | 0.36 |
| sky, 5          | 0.44, #ff8745          | 0.40 |
| sky, 15         | 0.48, #ffa36f          | 0.46 |
| sky, 35         | 0.64, #ffefde          | 0.56 |
| sky, 55         | 0.76, #fff5e6          | 0.63 |
| sky, 70 or 90   | 0.77, #fff5e6          | 0.65 |
| image, an interior panorama | none       | 0.48 |
| image, a sunny sky panorama | none       | 0.59 |

Adding a key spot at brightness 0.5 takes sky 35 from 0.56 to 0.58 and a
key and fill to 0.61; a scene sun of strength 0.5 to 0.69. `strength` 2
takes sky 35 to 0.74. A visible sky counts as background in the exposure
report, as a background colour does.

Set it with `edit`'s `scene` operation, the whole environment at once
(`null` puts the studio back):
`{"op": "scene", "environment": {"kind": "sky", "sunHeight": 15, "rotation": 200, "visible": true}}`.
An image that is missing or can't be read is refused there; in a file it
only warns (`describe`, `check` and `render` all say so) and the studio
lights the scene in its place. The window's stage panel has the same
controls under Environment, with a file picker for the image; the material
preview (Z) shows the same light as the render.

The first render with a new sky height or image prepares its light, about
0.1 seconds more (0.15 for a large panorama); it is kept in the user's cache folder
(`~/.cache/omablend/environment`, at most 64 MB), so later renders take no
longer than with the studio. Exports leave the environment out and say so.

#### Depth of field

A camera can blur what is nearer or farther than where it focuses, as a
real lens does: `"camera": {"focus": 5.1, "blur": 0.5}`. `blur` is the
lens's width in scene units (0, the default, is off; up to 10); `focus` the
distance along the camera's view that is sharp (0.05 to 10000). Set them
with `edit`, which takes the focus as a distance, an object's name, a point
`[x, y, z]`, or `{"object": 3}` by index, and stores the distance to the
middle of the object or to the point:
`{"op": "set", "object": "Camera", "focus": "Vase", "blur": 0.5}`. A blur
with no focus set focuses on what is in the middle of the picture.

A point at the distance d along the view is spread over a disc this wide,
as a share of the picture's height (fov the vertical field of view):

    blur × |d − focus| / (2 × d × focus × tan(fov / 2))

With the focus 5 away (where a new camera stands) and fov 50: blur 0.25 is
gentle, 0.5 blurs what is twice as far over 5.4% of the height (a product
shot's soft background), 1 is strong. The same blur in a scene built ten
times smaller blurs ten times as much, so scale it with the scene.
`describe` gives, for a camera with a blur, the focus, what it cuts
(`atFocus`), the depths that stay sharp, and how blurred each object it sees
is, and warns `nothing-in-focus` when no object is; check it before
rendering.

The blur is real, not painted on: `render` draws the picture many times
through different points of the lens and averages them, so edges, shadows,
glow and a transparent background all blur right. It costs: from 16 frames
for a slight blur to 256 for a strong one (a floor running up to the camera
counts), each about 16 ms at 640x360 and 70 ms at 1920x1080 on a laptop
GPU, so a strong blur takes about 5 s at 640x360 and 20 s at 1920x1080 (a
scene that glows, twice that, for the exposure). Try it at `--size 640x360`,
and render an animation's frames at the final size only once the look is
settled. `look` never blurs. `focus` and `blur` can be keyed like `fov`, for
a focus pull: `{"op": "key", "object": "Camera", "channel": "focus", "keys":
[{"frame": 1, "value": 2.5}, {"frame": 48, "value": 9}]}`.

#### Motion blur

`{"op": "scene", "shutter": 0.5}` has a traced render smear what moves, as a
camera does. `shutter` is the share of a frame it is open, 0 (the default, no
blur) to 1, half of it before the frame and half after; 0.5 is what film uses.
Set it for a scene with animation that is to be rendered with `--traced`:

- Things that move, turn, change size, go with a parent, a formula or a path are
  all blurred along the way they really go, a wheel round its arc. So are lamps
  and what glows, with their light, and a camera that moves, turns, zooms or
  changes focus, together with its depth of field.
- What jumps isn't smeared: at `constant` keys, `visible` keys and cuts between
  cameras the frame has only what is there from that frame on.
- Colours, materials, a light's strength, and shapes that change (a Boolean
  whose cutter moves, a recipe with a formula) are those of the frame itself.
  An image that repeats is stretched with a thing that grows meanwhile.
- **Only `--traced` shows it.** A plain render draws a still and says so in its
  `warnings`; the window's traced view shows stills too. `look` never blurs.
- It takes more samples to be as clean where much is smeared: give `--samples
  256` or more. With `--passes`, light, albedo and normal are blurred; `depth`,
  `position` and the ids are those of the frame itself, which the smear reaches
  beyond.
- A very bright glowing thing leaves a paler streak than on film, as no path
  counts for more than a few times white.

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
  mesh; `strength` on a light; `fov`, `focus`, `blur` and `active` on a
  camera; `along` on what follows a path; and `number.width` and the like on
  an object with numbers of its own.
- `active` cuts between cameras: a key on it (its value is always `true`)
  has the scene looked through that camera from its frame until another
  camera has one. Before the first cut it is the scene's own active camera.
  Give each shot a camera of its own and cut to it, rather than jump one
  about: `{"op": "key", "object": "Close-up", "channel": "active", "frame":
  88}`. Renders, videos, `describe` and `look` follow the cuts.
- `value` is three numbers for position, rotation, scale and color (each
  colour part 0 to 1), one number for the rest, in the same ranges as the
  object's own fields; `visible` is 0 or 1.
- Rotation keys are degrees exactly as keyed, never wrapped: 0 to 720 turns
  twice, and 170 to -170 goes the long way, by 0. What `edit` works out for
  itself (`lookAt` at a `frame`) is keyed with the angles nearest the keys
  beside it, so it goes the short way.
- `ease` is a key's own, and says how the value goes on from it to the next
  key; the last key's says nothing. Before the first key a channel holds the
  first key's value, after the last the last's. Visibility always steps.
  - `smooth` (the default): starts and stops at rest. A row of these stops at
    every key.
  - `through`: goes past keys without stopping at them and without passing a
    value and coming back. For anything that goes on: a camera's path, a thing
    along a road. Give it to every key of the move, the first included; it is
    at rest at the first and last key and wherever the value turns round.
  - `easeIn`: starts slowly and arrives at speed, as a thing falls. `easeOut`:
    leaves at speed and comes to rest. Next to a `through` they join it at its
    speed: `easeIn`, `through`, ..., `easeOut` is one move.
  - `overshoot`: a tenth too far, and back. `bounce`: lands, and bounces lower
    and lower. Both are for the move that ends at the next key.
  - `linear`: evenly, for what never starts or stops, such as a wheel.
    `constant`: stands still, then jumps.
- A key added with no `ease` keeps the one it replaces, or is `through` among
  `through` keys, else `smooth`.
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

A channel the object can't have, a track with no keys, and more than 10000
keys in a track make the file fail to check.

**Changing the timing.** Never work new frames out key by key: `retime` moves
everything alike, so what happened together still does. A director's notes:

- "Everything after the turn half a second later", the turn being at frame 88,
  at 24 a second: `{"op": "retime", "from": 88, "shift": 12}`. Keys from 88 on
  come 12 frames later and so does the scene's end. What has a key at 88
  waits there for the 12 frames. What is half way through a move at 88 takes
  12 frames longer over it, unless `"hold": true` stops it on the spot. A
  thing keyed on every frame stops dead there and goes on after.
- "The approach 20% slower, but the ending stays in sync": `{"op": "retime",
  "from": 40, "to": 88, "stretch": 1.2}`. Frames 40 to 88 take 1.2 times as
  long (`length` gives the number of frames instead) and everything after
  follows, together. `"ripple": false` leaves what follows at its frames.
- To make time without anything standing still, stretch the frames around the
  place rather than shift from it.
- For some things only, give `object` or `objects` (a collection too:
  `[{"collection": "Birds"}]`); the scene is then only made longer if their
  keys need it. `"keepLast": true` never touches the last frame.
- Keys that would land on others, or pass them, refuse it, named with their
  frames; `"replace": true` lets them go and the result names them.
- The result's `retimed` says what it did: `keys` moved, `last` (the last
  frame before and after), `longer` (moves that were under way at an edge and
  take another time now), `held` (what stands still), `recorded` (tracks with
  a key on every frame, worked out anew rather than spread) and `replaced`.
  Read `longer`: it is where a cut or a hit may have come apart.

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
   with `parent`, its parent's place in the list; one in a collection with
   `collection`, its id in `collections`; an animated object with
   `tracks` (each `channel`, its number of `keys`, and the `first` and
   `last` keyed frames); and the scene's `render` settings and `animation`
   (`first`, `last`, `fps`, how many objects are animated as
   `animatedObjects`, and all their `keys`). Objects are listed at rest. A
   problem names the object by its number, counting from 1.
2. Export it when asked: `omablend export scene.omablend <out> --json`, the
   format named by the output's extension, and `--collection Name` for what is
   in one collection alone:
   - `.obj` writes each object as its own group, its transform applied and its
     faces as the polygons they are, and `scene.mtl` beside it with the
     colours, the roughness and metallic as `Pr` and `Pm`, a glow as `Ke`,
     and glass, coat and sheen as Blender reads them (`Ni`, `Tf`, `Pc`, `Ps`).
     Its colours are as shown (sRGB), as three.js takes them; Blender takes them
     as linear and shows them paler: send Blender a `.glb` instead. An object of several materials is one group with a `usemtl` before
     each run of faces, a part's material named after the part ("Legs", or
     "Legs_2" where that is taken). Normals follow each object's shading. `--json` reports the
     vertices, faces, and triangles.
   - `.glb` writes binary glTF 2.0 in one file: a node per object under its
     parent's, with its position, rotation and scale (one with children has its
     scale in its mesh, as a parent's scale doesn't stretch its children here,
     and one whose size is animated or that is hidden for a while passes its
     children on to the parent above, told in `leftOut`), triangles with normals as
     each object's shading has them, and a material per distinct colour and
     material, named after what wears it ("Wheel" for Wheel 1 and Wheel 2, and a
     part's after the part), with its metallic, roughness and emissive factors (a glow over
     1 uses `KHR_materials_emissive_strength`). Glass, a clear coat and a sheen
     use their glTF extensions; glTF has none for subsurface yet, so it is
     kept in the material's `extras`, which only Omablend reads. A texture's
     images are embedded, with the coordinates they are drawn by. Y up, metres,
     as the scene is. An object of several materials is one mesh with a
     primitive for each, so it is one object in the next program too.
     Cameras go along, and lights but area lights as `KHR_lights_punctual`
     (`lights` and `cameras` in `--json` count them). Their strength suits viewers where a
     brightness of 1 is white, as three.js; lamps fade by the square of the
     distance there, so they are as bright as here some 3.2 units away.
     Blender's import shows them dark unless its Lighting Mode is `Unitless`.
     An animated scene's file also carries one animation, "Animation": each
     object that moves over the scene's range (by its own tracks or carried
     by a moving parent, a light or camera parent included) gets a
     translation, rotation and scale key per frame, in seconds from 0 at the
     scene's fps, measured from its parent, and none if it is only carried;
     the nodes themselves hold the rest pose. glTF can't animate
     visibility, so an object with keys or a formula on `visible` has a scale of 0 while it
     is hidden, in steps. Colour, material, light and camera settings and cuts
     between cameras can't be animated in it.
     `leftOut` (and stderr) has a sentence for each kind of thing left out or
     changed, as for USD below: read it. `--json` reports `animation`
     (`animatedObjects`, `frames`, `fps`).
     `.obj` and `.stl` hold the scene at rest, with no lights or cameras;
     their `leftOut` says so too.
   - `.usda` writes USD as text, Y up, metres: each object an `Xform` under its
     parent's, with its mesh (modifiers applied, polygons kept, normals as
     drawn) in a child prim of the same name. A prim's name is the object's in
     plain letters and its id, `/Scene/Oak_table_k3f9x2ab`, so its path stays
     the same from one export to the next unless it is renamed or parented
     anew; `displayName` and `userProperties:omablend:name` and `:id` hold the
     name and id as they are. A mesh several objects share is written once and
     referred to. Attributes on points, faces and corners are primvars (`uv`
     is `st`). An object of several materials is one mesh with a `GeomSubset`
     bound to each (`Part_0` is the object's own, `Part_1` its first part), and
     `st` has every face as its own material's texture lies. A material is a `UsdPreviewSurface` with its colour, metallic,
     roughness, glow, ior and clear coat; `transmission` becomes a lower
     opacity. A hidden object is there, invisible, and doesn't hide its
     children. An object with children has its scale on its mesh, not on its
     `Xform`, as a parent's scale doesn't stretch its children here.
     A texture's images go in `textures` beside the file, builtins as PNGs, and
     a different file there of the same name is never written over; move the
     two together. Its size and rotation are in `st`, so other programs lay it
     as the window does.
     Lights and cameras go along (`lights` and `cameras` in `--json` count
     them): a sun as bright as here, and a lamp as bright as here some 3.2 units
     from it. An area light is a `RectLight` or `DiskLight`, the same at any
     distance. USD's lamps fade by the square of the distance, faster than ours:
     1.75 times as bright at 2 units, 5.5 times at 1, down to half as bright
     far off, so in a scene of small things turn them down there.
     `userProperties:omablend:strength` holds the strength as it was.
     Every key goes along too, a sample per frame where something changes: place,
     turn, scale, visibility, colour, material, light and camera settings. Keys
     on colour and material are the object's own, not its parts'.
     Blender's import reads those of objects and cameras but not of lights,
     materials or visibility, keeps its own frame rate, and makes a USD sun
     four times too bright: divide its strength by 4 there. The environment
     isn't in the file, so a scene lit by it alone is dark there.
   - `.usdz` is the same USD with its images in one file, to send to someone.
     Of either, `leftOut` in `--json` (and stderr) has a sentence for each kind
     of thing left out or changed, and for sheen and subsurface, which are kept
     as custom properties that other programs don't draw: read it before saying
     the scene is all there.
   - `.stl` writes binary STL for printing: the whole scene as one solid,
     transforms baked in, turned Z up. One scene unit is one STL unit, which
     slicers read as a millimetre: give `--scale 1000` for a scene in metres.
     The result's `size` is how large it comes out.

For a final picture, add `--traced`: light bounces between surfaces, glowing
objects light what is near them, shadows soften with distance, metal reflects
the scene and glass (`transmission`) bends what is behind it. It needs no GPU
and no display, only processor time. Check composition with `look` or a plain
render first (indoors a plain render only evens out how much light comes in,
and says `Indoors:`), preview with `--traced --seconds 5 --size 640x360`, and finish
with `--traced --samples 256`. Skin and wax (`subsurface`) take about three
times as long where they fill the picture. Light adds up as it bounces, so a
closed or pale room comes out brighter than in the plain render: read the
exposure line again. Its JSON adds `"traced": {"samples", "seconds", "noise", "denoised"}`,
and `"shutter"` in that when the scene has motion blur.

**What is that in the picture?** Add `--passes` to a traced render and it
writes `out.exr` beside `out.png`; then ask by pixel, from the top left:

    omablend render scene.omablend out.png --traced --passes --samples 16 --json
    omablend pixel out.exr 320,180 410,95 --json

Each pixel has its `object` (`index`, `name`, `id`, or null), `material`,
`position` in the scene, `normal`, `depth` ahead of the camera, `albedo` and
`light`. The render's own `passes` lists every object in view with its `box`
(x, y, width, height) and `pixels`, which tells what is hidden, tiny or cut
off by the edge. Glass answers for itself, not for what is behind it. The
`.exr` holds R G B A and the layers `albedo`, `normal`, `position`, `depth`,
`objectId` (place in the list + 1, 0 for nothing) and `materialId`, for Blender
or a compositor. Sequences and videos get one per frame.

To render: `omablend render scene.omablend out.png --json` draws the active
camera's view at the scene's render size (or `--size 640x360`), with each
object's material (metal reflecting the studio image, emission glowing),
shadows, ambient occlusion and antialiasing and without hidden objects, and
writes the PNG atomically. It needs a GPU, which it reaches through an X
display (XWayland on a Wayland desktop), so `DISPLAY` must be set; where Qt
can only draw in software (no GPU or display, or `QT_QUICK_BACKEND=software`)
it fails saying so, and a scene with no camera fails too. Look at the PNG to
check the framing.

`--camera Name` renders from another camera than the active one, in every
frame, also where the scene cuts to others (`cutsPassedOver` counts them). `--region
0.5,0.25,0.2,0.2` renders that part of the picture alone (left, top, width and
height, from 0 to 1 from the top left) as large as the size allows, so a fifth
of it comes out five times as fine: use it to look closely at one thing without
moving the camera. The JSON's `detail` is how many times as fine. Both work with
`--traced`, for frames and video, and for `edit --picture`.

An animated scene renders the frame it opens on (its first). To render
another, or the animation:

- `omablend render scene.omablend out.png --frame 12` renders frame 12 to
  `out.png`.
- `omablend render scene.omablend shot.png --frames` renders every frame of
  the scene's range, a PNG each, named after the output with the frame
  number padded to four digits: `shot-0001.png`, `shot-0002.png`, and on
  (frame 0 is `shot-0000.png`). `--frames 10-20` renders that range instead,
  `--frames 1,40,90` those frames, and `--frames 1-216/24` every 24th from 1:
  check the timing of a film on a few frames before rendering all of it.
- `omablend render scene.omablend shot.mp4` (or any output with `--video`)
  renders the range (all of it, or `--frames A-B`) and encodes it with
  `ffmpeg` to an H.264 MP4 in yuv420p at the scene's fps, an odd size padded
  by a pixel; a transparent background is laid over the render's
  `background` colour. The frames go to a temporary folder and are removed,
  unless `--keep-frames`, which keeps them beside the video as
  `shot-0001.png` and on.

These print progress on stderr, a line per frame. `--json` gives `first`,
`last`, `frames` (how many), `rendered` (which, for a list or a step), `fps`, `width`, `height`, `camera`, `cameras` (in turn, when it cuts between them), `pattern`
(a sequence) or `mp4` (a video), and `written`, every file written. Before
drawing anything they refuse a range that is backwards or outside 0 to
100000, a scene with no camera, a video with no `ffmpeg` on `PATH`, and an
output folder that can't be written; then, as for one image, a machine with
no GPU. A run that fails leaves none of its files behind (a killed one
may leave its frames).

An image that can't be read is left out of an export: stderr says which, and
`--json` lists them as `missingImages`.

To bring a model in: `omablend import model.glb model.omablend --json` reads a
glTF into a new scene: an object for each mesh, its perspective cameras and its lights (those of a `.glb`
of Omablend's own with their strength, shadows, focus and blur as they were).
A mesh of several materials is one object: the first is its own, and the others
are its `parts`, named as in the file, 64 at most. Materials bring
their colour, normal and roughness images as the object's `texture`, laid by
the mesh's own `uv`. The images are written to `textures/` beside the scene,
never over another file; keep the folder with the scene. `leftOut` in the JSON
(and stderr) has a sentence for each thing that didn't come in as it was, such
as a second animation, or an image of which parts are metal, which becomes one
`metallic` value: read it before saying the model is all there. A figure comes
with its bones, its skin and its shapes, standing as it was bound: `pose` it. The
file's first animation comes as keys, from frame 1 at the file's own speed, and the
scene's range is set to it; a scene that moves already keeps its own range and
speed, and `leftOut` says so where the two speeds differ.

`omablend import model.fbx model.omablend --json` does the same for an FBX,
text or binary. It comes in Y up and in metres, whatever the file is in, with
its polygons, and each object parented to the nearest one above it in the
file; empty nodes aren't kept, and what they held stands where it was. Images
are taken out of the file, or found beside it, in `textures` or in the
`.fbm` folder there; one that can't be is named in `leftOut`. Bones,
skins, shapes and motion come as from a glTF. Of several animations, the one
that moves the most comes in, along with any that move only other things;
`leftOut` names the rest. Many tools leave each object
turned by -90 about X and its shape lying down: go by `describe`'s bounds, not
by an object's own axes.

`omablend import model.usdz model.omablend --json` does the same for a USD
(`.usd`, `.usda`, `.usdc`, `.usdz`), with its references, instances and chosen
variants worked in. Files it names are read only from its own folder and those
below; what couldn't be had is in `leftOut`. Moving, turning and sizing come in
as keys, and the file's frames and speed too when the scene has no keys. Bones,
blend shapes, curves, plain solids (`Sphere`, `Cube`), vertex colours and
subdivision don't, and `leftOut` says so.

`omablend import model.obj model.omablend --json` reads a
Wavefront OBJ into a new scene. Each `o` (or `g`) group becomes an object
named after it, centred on its own middle, with its material when the `.mtl` is
beside it (colour, roughness, metal, glow, glass, coat, sheen, and the images
beside that file), a part for each further material its faces
use, and its texture coordinates as the `uv`
attribute. Normals, lines and curves are left out; `leftOut` names what else is. It refuses a file with no faces, a face naming a missing
vertex, a vertex that isn't three numbers, or a file over 64 MB, and it won't
replace an existing scene unless given `--force`. A face that folds back on
itself (fewer than three distinct corners) can't be kept: the import goes
ahead without it, says how many on stderr, and reports `droppedFaces` in
`--json`.

### Characters: bones, skins and poses

A `bone` is an object like any other, with a `length` in place of a mesh. It
goes from its `position` along its own Y axis, is moved, parented, keyed and
named as any object, and is never rendered. A `skin` modifier has one mesh
follow bones: where a bone turns, the points it holds go with it, and those
between two bones go part of the way with each. **How the scene stands at
rest is how the mesh was made around the bones**, so moving a bone without a
key only puts it elsewhere in the mesh; `pose` it to bend the mesh.

This is a whole character, a body on two legs that walks a cycle of 24 frames:

```json
[{"op": "add", "kind": "mesh", "name": "Walker", "color": "#d98a5b", "mesh": {
   "vertices": [
     [0, 0.8, -0.16], [0.08, 0.8, -0.16], [0.08, 0.8, 0.14], [0, 0.8, 0.14], [0.08, 1.0, 0.14],
     [0, 1.0, 0.14], [0, 1.0, -0.16], [0.08, 1.0, -0.16], [0, 1.35, -0.16], [0, 1.35, 0.14],
     [0.08, 1.35, 0.14], [0.08, 1.35, -0.16], [0.28, 0, -0.16], [0.28, 0.12, -0.16], [0.28, 0.12, 0.14],
     [0.28, 0, 0.14], [0.08, 0, -0.16], [0.08, 0, 0.14], [0.08, 0.12, 0.14], [0.08, 0.12, -0.16],
     [0.28, 0.12, 0.34], [0.28, 0, 0.34], [0.08, 0, 0.34], [0.08, 0.12, 0.34], [0.28, 0.42, -0.16],
     [0.28, 0.42, 0.14], [0.08, 0.42, 0.14], [0.08, 0.42, -0.16], [0.28, 0.52, -0.16], [0.28, 0.52, 0.14],
     [0.08, 0.52, 0.14], [0.08, 0.52, -0.16], [0.28, 0.8, -0.16], [0.28, 0.8, 0.14], [0.28, 1.0, -0.16],
     [0.28, 1.0, 0.14], [0.28, 1.35, -0.16], [0.28, 1.35, 0.14]],
   "faces": [
     [0, 1, 2, 3], [3, 2, 4, 5], [0, 6, 7, 1], [8, 9, 10, 11], [5, 4, 10, 9],
     [6, 8, 11, 7], [12, 13, 14, 15], [16, 17, 18, 19], [16, 12, 15, 17], [16, 19, 13, 12],
     [15, 14, 20, 21], [17, 22, 23, 18], [18, 23, 20, 14], [17, 15, 21, 22], [22, 21, 20, 23],
     [13, 24, 25, 14], [19, 18, 26, 27], [18, 14, 25, 26], [19, 27, 24, 13], [24, 28, 29, 25],
     [27, 26, 30, 31], [26, 25, 29, 30], [27, 31, 28, 24], [28, 32, 33, 29], [31, 30, 2, 1],
     [30, 29, 33, 2], [31, 1, 32, 28], [32, 34, 35, 33], [2, 33, 35, 4], [1, 7, 34, 32],
     [34, 36, 37, 35], [11, 10, 37, 36], [4, 35, 37, 10], [7, 11, 36, 34]]},
  "modifiers": [{"type": "mirror"}, {"type": "subdivision", "levels": 2}]},
 {"op": "skeleton", "mirror": true, "bones": [
   {"name": "Hips", "head": [0, 0.8, 0], "tail": [0, 1.3, 0]},
   {"name": "Thigh.L", "parent": "Hips", "head": [0.18, 0.84, 0], "tail": [0.18, 0.47, 0.02]},
   {"name": "Shin.L", "parent": "Thigh.L", "tail": [0.18, 0.1, 0]},
   {"name": "Foot.L", "parent": "Shin.L", "tail": [0.18, 0.05, 0.3]},
   {"name": "Step.L", "head": [0.18, 0, 0.25], "tail": [0.18, 0, 0.45]}]},
 {"op": "skin", "object": "Walker", "root": "Hips"},
 {"op": "reach", "object": "Foot.L", "target": "Step.L", "turn": true},
 {"op": "reach", "object": "Foot.R", "target": "Step.R", "turn": true},
 {"op": "pose", "frame": 1, "bones": {"Hips": {"move": [0, -0.06, 0]},
   "Step.L": {"move": [0, 0, 0.25], "turn": [0, 0, 0]},
   "Step.R": {"move": [0, 0, -0.25], "turn": [-20, 0, 0]}}},
 {"op": "pose", "frame": 7, "bones": {"Hips": {"move": [0, -0.02, 0.25]},
   "Step.L": {"move": [0, 0, 0.25], "turn": [0, 0, 0]},
   "Step.R": {"move": [0, 0.1, 0.25], "turn": [-25, 0, 0]}}},
 {"op": "pose", "frame": 13, "from": 1, "flip": true, "bones": {"Hips": {"move": [0, -0.06, 0.5]},
   "Step.L": {"move": [0, 0, 0.25]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "pose", "frame": 19, "from": 7, "flip": true, "bones": {"Hips": {"move": [0, -0.02, 0.75]},
   "Step.L": {"move": [0, 0.1, 0.75]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "pose", "frame": 25, "from": 1, "bones": {"Hips": {"move": [0, -0.06, 1]},
   "Step.L": {"move": [0, 0, 1.25]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "add", "kind": "plane", "name": "Floor", "scale": [6, 1, 6], "color": "#8d949c"},
 {"op": "add", "kind": "sun", "position": [3, 5, 2], "lookAt": [0, 0, 0]},
 {"op": "add", "kind": "camera", "position": [3.4, 1.2, 2.4], "lookAt": [0, 0.65, 0.6], "fov": 32}]
```

- Model it standing straight, in one mesh, with an edge across each joint;
  half of it and a `mirror` is enough. The skin goes last, after `mirror` and
  `subdivision`: it is then quick to play, as only points are worked out again.
- `skeleton` makes a tree of bones. Name the sides `.L` and `.R` (+X is a
  character's left when it faces +Z): `mirror` makes the other side's bones.
  `add` with `"kind": "bone"`, `head` and `tail` makes one.
- `skin` finds how much each bone holds each point from where they lie.
  `"method": "volume"` keeps twisted joints full; glTF bends the linear way.
  To correct weights by hand, set the number attribute on points named
  `weight:` and the bone's name with the `attribute` operation; they needn't
  come to 1, and the four largest count. `skin` again finds them anew, but
  with `"weights": "keep"`. `describe --json` tells `looseVertices`, those no
  bone holds.
- `pose` keys many bones at once, in degrees from how they lie at rest about
  each bone's own axes: X swings its end to the front, or up where it points
  to the front; Z swings it to the side, Y twists it. So a knee bends by a
  negative X and a thigh swings forward by a positive one. `move` is in scene
  units along the scene's axes. An arm made straight out to the left hangs
  by `[0, 0, -80]`, and swings by its Y after that.
- `from` takes a pose from another frame and `flip` turns it left for right:
  the second step of a walk is the first one flipped, and its last frame is
  its first.
- `reach` has a foot or a hand go with another object, its target, and bends
  the two bones above it (`bones` for more) to bring it there. The end does
  what the target has moved and turned since rest, so at rest nothing moves,
  wherever the target stands. Key the target and the hips, not the leg: a
  planted foot is two keys with the same `move`, and stays put to a fraction
  of a millimetre. `turn` keeps the foot flat, or rolls it on its ball where the
  target stands there. A channel holds its first key before it: give `turn`
  in the first pose too. A limb bends the way it is bent at rest, so model
  a knee a little forward and an elbow a little back, or give a `pole` to bend
  towards. What is too far off is pointed at, unless it may `stretch`: lower
  the hips. No target can be under its own limb. Keys can't turn a reach on
  or off.
- In the window, a bone that a skin follows gets a key when it is dragged, so
  the mesh bends; with the skin turned off it is moved in the mesh instead.
- glTF takes bones, skins, shapes and their motion along, a reach as the motion it
  makes, and brings them back in as keys. USD, OBJ and STL have the
  mesh as it is at rest. Motion blur doesn't blur a bend, only whole objects.

### Things that fall: simulate and drape

`simulate` lets objects fall, hit each other and come to rest as solid things,
and writes what they did as ordinary keys, so renders, exports and motion blur
need nothing more. A wall of blocks and a ball thrown at it:

```json
[{"op": "simulate", "objects": [{"collection": "Wall"}, "Ball"],
  "made": {"Ball": "metal", "all": "wood"}, "speed": {"Ball": [9, 2, 0]}}]
```

- Put things where they start, in scene units as metres: at ten times the size
  they fall as slowly as something huge does. Leave them clear of each other
  or just touching; what is in something else is pushed out, and named.
- What isn't in `objects` stands still, or goes where its own keys take it and
  pushes what it hits. Without a floor, things fall for ever (`fellOff`).
- Children go with their parent as one body. A chair of several parts must be
  parented, or it falls to pieces.
- **Read the lines it prints:** how many are at rest at the end, what still
  moves (a later `to`, or a longer scene), what fell off, what never moved.
- What moves hits things as if its hollows were filled (`hollowsFilled`); what
  stands still has its true shape, so balls stay in a bowl. A cup that must
  catch something while it moves is best made of several closed parts.
- Do it again after changing anything: keys from `from` on are replaced. The
  same scene gives the same result each time.

`drape` lets a mesh, most often a plane, fall as cloth until it lies still, and
keeps that shape as its mesh. It is no animation:

```json
[{"op": "add", "kind": "plane", "name": "Tablecloth", "position": [0, 0.78, 0], "scale": [2.1, 1, 1.5]},
 {"op": "drape", "object": "Tablecloth"}]
```

- Start it just above what it is to lie on and clear of everything; it is cut
  finer by itself (`detail`). It takes some 10 seconds, more with a high detail.
- `pins` keep points where they are: `[[-0.5, 2, 0], [0.5, 2, 0]]` hangs a
  curtain or a flag by its corners.
- `throughOthers` or `throughItself` in the result mean it isn't clean: look
  closely there, and try a higher `detail` or `thickness`.
- Drape after `simulate`, with `frame` the last one, to lay cloth on what fell.

## Building and changing a scene: edit, describe, look

Build a scene with `omablend edit`, check it in numbers with `omablend
describe`, and look at it with `omablend look`. Writing the file by hand
still works, but is slower and easier to get wrong. The loop is: edit,
describe, fix, and look once it reads right.

### omablend edit

Change a scene with a JSON array of operations. It is all or nothing: the
first operation that can't be done stops the batch, nothing is written, and
the error names it by its place in the batch (from 0) and says what would be
accepted.

    omablend edit scene.omablend --ops - --json <<'EOF'
    [ ...operations... ]
    EOF

- `--new` starts an empty scene (the file must not exist).
- `--out other.omablend` writes elsewhere.
- `--ops file.json` reads from a file.
- `--dry-run` checks and reports without writing.
- `omablend edit --ops-help` says in a line each what operations there are.
  `--ops-help lathe` (or several names) prints an operation's every field with
  its type, range and an example: ask for those you need before you use them.

An object is named by its index in `objects` (as the list stands at that
point in the batch) or by its name, when only one object has it.
`"objects": [...]` takes several, and `{"collection": "Kitchen"}`, in that list
or in place of an object, is every object in a collection and in those in it;
`restOn`, `lookAt` and `focus` take one as well, and use the box round it all. Later operations can name what earlier
ones added.

Build a table from nothing:

```json
[
 {"op": "add", "kind": "cube", "name": "Leg", "position": [1.1, 0, 0.6], "scale": [0.1, 0.96, 0.1],
  "color": "#6b4423", "onFloor": true,
  "modifiers": [{"type": "array", "count": 2, "offset": [-2.2, 0, 0]},
                {"type": "array", "count": 2, "offset": [0, 0, -1.2]}]},
 {"op": "add", "kind": "cube", "name": "Top", "scale": [2.4, 0.08, 1.4], "color": "#8b5a2b", "restOn": "Leg"},
 {"op": "add", "kind": "camera", "position": [3.5, 2.4, 4], "lookAt": "Top"},
 {"op": "add", "kind": "sun", "position": [2, 5, 3], "lookAt": [0, 0, 0], "brightness": 0.6},
 {"op": "scene", "width": 1280, "height": 720}
]
```

Operations, and what their `--ops-help` doesn't say (fields as in the file;
positions in scene units, Y up; angles in degrees):

- `add`: `kind` (cube, sphere, cylinder, cone, torus, plane, mesh, sun,
  point, spot, area, camera) and any of the object's fields in the file, those of
  `light` and `camera` written straight in the operation (`strength` or
  `brightness`, `angle`, `shadows`, `width`, `height`, `shape`, `fov`,
  `active`, `focus`, `blur`). `scale`
  is a number or [x, y, z]; `parent` and `collection` go by name; kind mesh
  takes `mesh`. Meshes start at [0, 0, 0], centred; lights and cameras start
  where the window puts them.
- `set`: the same fields on `object` or `objects`, plus `name`, `parent`
  (null to unlink), `collection` (null to take out), and the relative `move` [dx, dy, dz], `rotate`
  [dx, dy, dz] and `scaleBy` (a number or [x, y, z]).
- Placing, on `add` or `set`: `lookAt` (a point or an object; turns it so -Z
  faces there, to aim cameras and lights), `restOn` (an object; moves it
  along Y so its bottom touches that object's top), `onFloor: true` (its
  bottom touches y = 0). Bounds include modifiers, and the bottom is that of
  the object and its visible children together.
- Shapes no primitive has, each a new object that takes `add`'s fields too
  (name, position, color, modifiers, onFloor, ...):
  - `lathe`: `profile` [[radius, height], ...] turned about Y; `segments`,
    `degrees`. Vases, wheels, knobs. An end of the profile off the axis is
    closed with a flat disc, which the result's `closed` tells of. For an open
    shell (a lampshade, a tube, a bowl) give `thickness`: the ends stay open and
    the wall is that thick, inward from the profile.
  - `extrude`: a flat `outline` with `holes`, made `depth` thick. Walls with
    windows, brackets, gears.
  - `sweep`: a `radius` or a `profile` along a `path`; it can taper (`scales`)
    and `twist`.
- `curve`: like `sweep`, but it stays a curve that can be bent again: prefer it
  for pipes, cables, rails, hoses, handles and stems. It goes through its
  `points` smoothly, or sharply at a corner.
- `editCurve`: change its section, all its points, or one of them; add one with
  `insertAfter`. What changes its faces or corners (bevel, inset, unwrap, attribute, applying a
  modifier) makes it a plain mesh, told in `noLongerCurve`; use modifiers to
  keep it a curve. `describe` gives its points and length, and warns when it
  bends too tightly for its thickness.
- `text`: words made solid that stay text, for signs, titles, labels and
  numbers: never build letters by hand. It faces +Z, its first line standing on
  y = 0. A `font` that isn't installed where the scene is opened is drawn as
  Omablend's own, with a warning; that is the default, the same everywhere.
- `editText`: change any of `text`'s fields. What changes its
  faces or corners makes it a plain mesh, told in `noLongerText`.
- `boolean`: cuts `with` [objects] out of `object`, or joins or intersects them
  (`how`). They are removed unless `keep` is true. Every
  one must be solid (closed); a cutter should pass a little beyond the
  surface it cuts through. One that doesn't reach into the object is an
  error, so nothing is lost when it is in the wrong place. The object is
  worked on as it is seen: a mirror, array, subdivision, bevel, solidify or recipe on it is
  baked first, told in `modifiersApplied` (live cuts stay live). What is
  joined to it keeps its own materials, which become the object's (see
  "Several materials on one object"); the walls of a cut and an overlap are in
  the object's own. `"wears": "own"` or `"other"` asks for the one or the other:
  `other` on a difference gives a hole the cutter's colour. With `"live":
  true` nothing is baked: each becomes a boolean modifier and a child of the
  object, so a window can be moved along its wall later. Prefer that for
  anything that may change; bake (`modifier` with `"apply": true`) before
  editing the cut faces themselves.
- `bevel`: `width`, `segments` (3 or more is round), `edges`. Hard edges with a
  small bevel (0.01 to 0.03 on furniture) catch the light and look real. For
  every sharp edge, or an object whose shape may still change, prefer the
  `bevel` modifier, which leaves the mesh as it is.
- `inset` and `extrudeFaces`: `faces` (a side of the scene's, or numbers) and
  `amount`. Widths and
  amounts are in scene units whatever the object's scale. After an inset the
  middle face keeps its number and the border faces the same way, so name the
  middle by number for a recess (a cube's faces are 0 front, 1 back, 2 right,
  3 left, 4 top, 5 bottom).
- `attribute`: a named value on a mesh's points, edges, faces or corners
  (see "Attributes" above).
- `paint`: gives some faces a material of their own by its name, or changes,
  renames or removes one (see "Several materials on one object"). Which face
  wears what is the mesh's: painting faces of an object that shares its mesh
  and not its material gives it a mesh of its own, told in `noLongerShares`.
- `unwrap`: lays the mesh out flat as its
  `uv` (see "Attributes"), so any shape takes a texture without stretching.
  The result's `unwrapped` gives `islands`, `coverage` (how much of the image
  is used, 0 to 1) and `stretch` (1 is none; over about 1.2 shows). To choose
  where it parts, mark edges first with an `attribute` named `seam`, a `flag`
  on `edge`: a tube wants both rims and one line along its back. Unwrap last,
  after the shape is done; before applying modifiers is fine, they carry it.
- `import`: adds what a .glb, .gltf, .fbx, .usda, .usdc, .usdz or .obj `file` holds. The
  result's `leftOut` says what didn't come in (a second animation, a USD's skins). Its images go
  to `textures/` beside the scene when the edit is saved.
- `remove`: the children go to its parent.
- `duplicate`: `offset` (copy i is moved i × offset), `count` (to 10,000),
  `name` (more copies are numbered on from it: `Leaf 2` goes on with
  `Leaf 3`). Keys and modifiers are copied; children are not. With
  `"linked": true` the copies share the object's mesh and material: use it for
  many of one thing (chairs, bolts, trees), so one operation changes them all.
- `link`: has objects use the mesh, the material or both of `to`; `unlink` gives
  them their own again. Position, modifiers and keys are never shared. An operation that
  changed others through what they share says how many in `alsoChanged`, so
  `unlink` first to change only one. Applying a modifier gives the object a
  mesh of its own.
- `parent` and `unparent`: nothing moves; moving the parent then carries its
  children.
- `collection`: makes a collection, or changes the one of that `name`: what is
  in it, whether it shows, where it is. Where two have one name, say
  which by its path: `"House / Kitchen"`. Group anything over a dozen
  objects: the person finds their way in the list, and you can then change,
  hide, look at and export a part of the scene by its name.
- `rule`: has the scene keep a promise, saved with it and checked after every
  change, yours or the person's. `rule` is `restsOn`, `touches` or `gap` (with
  `with`, the other object), `apart` (overlaps nothing, or not `with`),
  `onFloor`, `size` (with `axis`), `top` (the height of its highest point),
  `place` (at `at`, or where it is), `inView`, or `accept`, which promises
  nothing but quietens `describe` (see there). `size`, `top` and `gap` take
  `is`, or `min`, `max` or both; `within` is how far off still counts. It is
  about an `object`, or every object in a `collection`. `"must": true` has an
  edit that breaks it refused; `note` says why it is there. `"remove": "#id"`
  ends one. Make rules of what the person asked for in so many words ("the
  seat is 45 cm high", "the cup stays on the tray"), so that later edits,
  another agent's too, can't undo it unseen. When an edit breaks a rule, mend
  the scene; when it is refused, change the edit. Remove a rule, or take one
  that must hold away, only when the person wants it gone.
- `modifier`: adds one with `type` and its fields as in the file, or changes,
  removes or applies the one at `index` (-1 is the last). A boolean that does
  nothing is told in the result's `trouble`. Applying one removes the object
  it cut by, told in `removedWithIt`, unless that is kept or used elsewhere.
- `recipe`: `recipe`, the whole of one, takes the place of the recipe of that
  name on every object that wears it, each keeping its own inputs.
- `key`: a `channel`, then one `frame` or a list of `keys`. A key without a value keeps what
  the object shows there. This is the only operation that starts animation.
  `each`, with several objects, has each do it that many frames after the one
  before.
- `number`: gives objects numbers by name; `drive`: has formulas set their
  channels: see "Numbers and formulas" above. A text is a formula, `null`
  removes one.
- `reach`: has a limb of bones bring its end to an object: see "Characters" above.
- `follow`: puts objects on a curve: see "Following a path" above.
- `retime`: moves keys in time, all channels alike: see "Changing the timing"
  above.
- `unkey`: removes keys, of one `channel` or at some frames; `clearAnimation`:
  all of them, keeping one frame's pose.
- `scene`: the render's size and background, `exposure`, `view` and
  `whiteBalance` (see "The picture") and `shutter` (see "Motion blur"; none can be
  keyed), the `camera` renders come from, the frame range, and the whole `environment`.

Values go in exactly as given. A channel that has keys needs `"frame": n`,
which sets a key there, or `"rest": true`, which changes the value under the
keys. `"frame"` on a channel without keys is refused: start keys with `key`.

The result lists each operation's objects as {"index", "name", "id"},
numbered as the scene stands after the batch.

It also says what became of the scene, as `changes`: a `summary` ("moved 1,
1 contact broken") and the `contacts` that were `broken` or `made`, and
`overlapsMade`. In the text these are the lines with `!`. Read them: a cup
that no longer touches the tray, or a chair now in the wall, is there at once.

`--picture change.png` draws the scene before and after side by side, from the
same sides and framed on what changed: added in green, removed in red, changed
in amber with the old place dashed. With `--dry-run` it shows an edit before
you make it. Look at it after anything whose numbers don't tell you enough. It
needs a GPU; when it can't be drawn the edit is made all the same, and
`pictureError` says why.

Edits made at the same moment by several agents wait for one another, and
none is lost; but indexes may have moved in between, so name objects by `#id`
or name when you don't work alone.

### Sculpting: rocks, faces, anything soft

`sculpt` pushes the points a mesh has and makes none, so give it enough first:
`remesh` with a `size` about a fifth of the smallest brush you will use. Then
one `sculpt` with a list of `strokes`, large shapes first and details last. A
primitive's flat faces show through a remesh: for skin, begin with a `smooth`
over all of it (`"at": "all"`, `radius` 0.2 of its size).

A stroke says where it goes in the way a `look` at the object shows it, in
scene units: `["front", 0.3, 0.1]` is 0.3 to the right of the object's position
and 0.1 above it as seen from the front (the front's right is +X, the left
side's is +Z), on whatever is met first there. `["toward", 1, 1, 0]` is where a
line from its middle that way comes out, and `[x, y, z]` the nearest place on it
to a point in the scene. A list of places is a smooth line through them.

- `draw` raises by its `amount` (below 0 sinks), `crease` cuts a line in, or
  raises one above 0; `inflate` swells; `grab` moves a part by `move`: use it
  for proportions. For these `amount` is what you get: 0.05 is 0.05 high,
  however the line runs or crosses itself.
- `flatten` cuts facets, `pinch` sharpens an edge, `smooth` evens out what is
  smaller than its `radius`, `rough` makes bumps about as wide as its `radius`
  with `"at": "all"`, and `mask` holds places still for later strokes (amount
  -1 takes it off).
- `"mirror": "x"` does both sides alike, for faces and animals.
- `"pressure": [0.2, 1, 0.4]`, one for each place, thins a stroke out as a pen
  does.

```json
[{"op": "add", "kind": "sphere", "name": "Rock", "scale": [1.6, 1.1, 1.3]},
 {"op": "remesh", "object": "Rock", "size": 0.018},
 {"op": "sculpt", "object": "Rock", "strokes": [
   {"brush": "rough", "at": "all", "radius": 0.7, "amount": 0.18},
   {"brush": "flatten", "at": ["toward", 0.7, 0.8, 0.6], "radius": 0.55},
   {"brush": "crease", "at": [["front", -0.5, 0.35], ["front", 0.1, -0.2]], "radius": 0.09, "amount": -0.06},
   {"brush": "rough", "at": "all", "radius": 0.16, "amount": 0.025}]}]
```

Look after every few strokes, from two sides at least, and mend with small ones.
Pulled far, a surface gets long faces: `remesh` again. To grow a neck or a limb,
join a solid with `boolean`, `remesh` the two into one skin and `smooth` where
they met. `remesh` keeps materials, weights and texture coordinates as near as
it can, but values on edges are lost (told in `lost`) and hard edges come out
rounded. When the shape is done, `simplify` it to the `faces` it needs.

### Shapes: a smile, a blink, a joint that keeps its form

A mesh can hold other forms of itself, each with a name, and show any of them by
a `weight`: 0 is none of it, 1 all, and they add up. Sculpt straight into one, or
edit a duplicate and take it `from` that (the points must be the same ones):

```json
[{"op": "sculpt", "object": "Head", "shape": "smile", "mirror": "x", "strokes": [
   {"brush": "grab", "at": ["front", 0.12, -0.15], "radius": 0.1, "move": [0.03, 0.04, 0]}]},
 {"op": "key", "object": "Head", "channel": "shape.smile", "keys": [
   {"frame": 1, "value": 0}, {"frame": 12, "value": 1}]},
 {"op": "shape", "object": "Arm", "name": "elbow", "bone": "Lower.L", "weight": "min(bend / 90, 1)"}]
```

- Sculpting into a shape works on the mesh with all of that shape, and leaves
  the mesh itself as it is. To see it, give it `weight` 1 for the while.
- A `weight` that is a formula can go by a number of another object, as one
  slider for a whole face does, or by how far a `bone` is bent: `bend`, in
  degrees, never below 0, or `bendX`, `bendY`, `bendZ` about its own axes. That is
  how an elbow is kept from thinning or a shoulder from sinking: bend it, see
  what is wrong, and sculpt that into a shape the bend brings in.
- Shapes come before the modifiers and the skin, so half a face and a `mirror`
  smiles on both sides, and it is the unbent arm that is sculpted.
- Finish the mesh first. `remesh`, `simplify`, `inset` and the like carry shapes
  along as near as they can; what can't is refused, and says so.
- `describe --json` tells an object's `shapes`, their weights and how many
  points each moves. glTF takes them out and in as morph targets, with their
  keys; USD, OBJ and STL have the mesh as it is at rest.

### omablend describe

`omablend describe scene.omablend` says what is in the scene in numbers,
with no GPU: per object its size, centre, height range (`y 0.96 to 1.04`),
what it rests on, or how far it floats above or is sunk into what is under
it, and any small gap or clash just over its top; then what overlaps or
touches what, what the camera sees and where in the frame (0 to 1 from the
top left), the lights, the environment (with a sky's sun: where it shines, its
colour and brightness), and warnings (no camera, no light, an object below
the floor, zero-size, coincident objects, a name used twice, a camera that
sees nothing, a missing environment image, a scene sun under a sky).

Run it after every change and read it before rendering:

- Something that should stand reads "on the floor" or "rests on X". "floats
  0.03 above Floor" or "sunk 0.015 into Floor" means move it by that much.
  "0.015 short of Seat above" on a leg means the leg is short. Within 0.005
  counts as touching, or within a fiftieth of an object's longest side when
  that is less, so a scene built in metres is judged as closely.
- "rests on" holds on a slope too: a box flush on a tilted board, a ball on a
  ramp. A side within 10 degrees of upright carries nothing, so what hangs on
  or leans against a wall reads "floats 1.5 above the floor, touching Wall":
  that is right when the wall is meant to hold it. How far it floats is how
  far it would fall before any of its underside met something.
- "overlap A and B, 0.1 deep" means they pass into each other by that much
  (touching is fine). They are measured on the meshes' own triangles, so a vase
  in a bowl rests on the bowl's inside and a post through a ring touches
  nothing. Two pieces of over 1.5 million triangles together are measured by
  their convex hulls instead, which fill a hollow; that is said where it
  happens (`byHull`).
- With over 50,000 pairs that overlap, or that touch, each object keeps only
  its few deepest and the text says how many aren't listed
  (`overlapsLeftOut`, `touchingLeftOut` and an object's `restsOnLeftOut` in
  the JSON). Objects in exactly the same place share one warning.
- "not drawn: only shapes Wall" marks an object that a boolean modifier cuts
  or joins with (`onlyShapes` in the JSON). It still has a place and can be
  moved. A boolean that does nothing is a warning, with why, and so is a recipe
  that can't be made, which the short reading puts first.
- "one made with the other" (`madeWith`) after an overlap: a recipe's or a
  boolean's own input, as the ground stones lie on. That is meant.
- Arrays and mirrors show as parts, with each part's size and centre: four
  legs from one object read as `4 parts`.
- To frame a shot, read `sees` (full or partial, with the screen box) and
  `misses`. This is the camera's frustum only, not what hides what.

A scene that would take over 80 lines is told in short: how large it is, what
stands in one piece, and what is worth a look, likeliest mistake first, with a
count of the rest. The short reading names the command for each thing it leaves
out; read those before the whole:

- `--tree Name` tells of an object and its children, `--collection Name` of
  what is in one, `--object Name` of that alone and in full (each repeatable).
- `--list floats` prints every line of one kind: `floats`, `sunk`, `short`,
  `pokes`, `overlaps`, `warnings`, `touches`, `objects`, `view` or
  `accepted`.
- `--all` tells everything, and `--brief` tells even a small scene in short.

What is meant to float or overlap (a picture on a wall, a cushion pressed into
a seat) can be accepted, so what is left is worth reading. It is kept with the
scene and is quiet until it changes, and then told with what it was:

    {"op": "rule", "rule": "accept", "object": "Sofa", "what": "overlaps", "note": "Cushions sink in"}

`what` is one of the first six kinds or `all`; `with` accepts it for two objects
alone; `collection` in place of `object`, or neither for the whole scene. Look
first, and accept only what you know is meant.

`--frame N` describes an animated scene at that frame. An object "hidden by its collection" shows
again when the collection does. `--json` gives the
whole of it with stable keys, however large the scene, and the short reading as
`reading`; it is long, so prefer the text, or `--json --object`.

### omablend diff

`omablend diff before.omablend after.omablend` says what is different between
two versions: added (`+`), removed (`-`) and changed (`~`) objects with each
value before and after, and first the contacts broken and overlaps made (`!`).
Of an animation it says, channel by channel, which keys moved and how far, and
the frames of those added, removed or changed: "position: 88-200 12 later (5
keys); changed 40".
Objects are matched by their ids, so a renamed one is the same. Copy the scene
before a large change to compare with after it. What moved the same way is
compared as one piece, so moving a large assembly costs little; when more
things still lie near each other than it measures (6,000 pairs), those that
matter most are compared and `notCompared` counts the rest. `omablend diff
scene.omablend` alone compares a scene open in the window, the person's
unsaved work included, with its saved file. `--json` gives the same with every
value. `--picture change.png` draws both side by side, as for `edit`, from the
sides in `--views front,camera` when given.

### omablend look

`omablend look scene.omablend sheet.png` draws one PNG sheet: front, right
and top (orthographic, one shared scale), a three-quarter `persp`, and
`camera` (the render) when there is one, plus a legend. Open the PNG:

- Captions say which way the axes run ("right · -Z → · +Y ↑ · grid 0.2").
- Labels are `index name`: pass the index back to edit. A faint dashed label
  means that object's middle is hidden in this view, and a white dashed box
  shows where the hidden object is.
- On a crowded scene only what shows the most is labelled, and objects that
  belong together share one label (`9-14 Chair`); the legend still lists every
  index, and the command suggests an `--object` to look closer at the rest.
- Colours in the tiles other than the camera's are shaded per object so
  neighbours separate; only the camera tile shows true colours.
- An object hidden behind an identical one (a leg behind a leg) shows only
  from the other side or in a close-up; glass (`transmission` from 0.5) is
see-through and hides nothing: `--object <ref>` (repeatable) frames
  the views on those objects, `--collection <name>` on what is in one, and
  `--views front,right,back,left,persp`
  chooses the sides.
- `--json` says where each tile and label is, and each orthographic tile's
  `unitsPerPixel`, to turn a pixel into scene units.

`--frame n` for an animated scene, `--no-labels` for a clean picture,
`--size 512x512` for bigger tiles. It needs a GPU, like render (set
`DISPLAY` if the shell has none), and never writes the scene.

### omablend variant

To try something without touching the scene, or several ideas at once, each by
an agent of its own, make variants: copies kept beside the scene and taken back
whole or in part.

```bash
omablend variant new room.omablend cosy --note "Warmer, closer together"
omablend edit room.variants/cosy.omablend --ops ops.json   # a scene like any other
omablend variant list room.omablend                        # each with what it changed
omablend variant look room.omablend compare.png            # all side by side
omablend variant diff room.omablend cosy                   # what taking it would change
omablend variant take room.omablend cosy --only Lamp --only Sofa
omablend variant drop room.omablend cosy                   # to the trash
```

- `look` takes `--size 512x512` and `--no-labels`, which leaves the outlines
  out too. What was added, moved or reshaped is outlined, things that belong
  together by one box; what only looks different is left for the picture to show.
- The scene may be worked on meanwhile. Taking keeps what each side alone
  changed since the variant was made, field by field: a chair the person moved
  and the variant coloured is both. New objects keep their ids.
- Where both changed one thing nothing is done, and `conflicts` lists each
  `{"id", "name", "field"}`. Ask the person whose to go by, then add
  `--prefer variant` or `--prefer scene`.
- A take that would break a rule that must hold is refused, as an edit is.
- `--only` takes those objects, their collections and the rules about them, not
  the scene's settings. Name an object as the variant has it, or, for one the
  variant removed, as the scene had it.
- `variant update` brings the scene's later changes into the variant.
- With the scene open in a window, taking is one step there, shown like any edit.

The person can compare them live and choose with `V` in the window, also while
you are still working on them.

Offer variants when a request can be read several ways ("make it cosier"): make
two or three, show the picture, and take what the person chooses.

## Working with the person

- `omablend scene.omablend` opens the scene in the window for them; it needs
  their desktop, so do not wait on it.
- When they have the scene open, work on it as ever: `edit` changes it in
  their window at once, as one step they can undo with Ctrl+Z, and the other
  commands read it as they see it, changes they haven't saved included. The
  result says `inWindow`, and `written: false` when the scene had unsaved
  changes of theirs, which are left for them to save. Never write the file
  itself then: it would come up against their work. While a drag, a dialog or
  a render of theirs holds the scene, `edit` waits up to 30 seconds for it to
  end; if it gives up, the error says whether anything was changed.
- `omablend session scene.omablend` says what they have selected (in edit
  mode, which vertices, edges and faces, or which points of a curve, numbered
  as `editCurve` has them), the frame and where they are looking
  from: what "this" and "here" mean. With no scene it lists every open window.
  `busyWith` is there while a "drag", a "dialog" or a "render" of theirs holds
  the scene still.
- `omablend session scene.omablend --select Leg --select 3` selects objects in
  their window and brings them into view: a way to point at what you mean.
  `--picture out.png` saves the window as they see it.
- They can call you from the window: `/` there sends a request to their
  Omarchy agent with the scene and what is selected.
- `omablend import model.glb scene.omablend` turns a glTF, FBX, USD or OBJ into a
  new scene; the `import` operation adds one to a scene that is there.
- Every command takes `--json`, exits 0 on success and 1 on failure, and writes
  errors to stderr. `omablend help <command>` lists a command's options.
