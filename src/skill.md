---
name: omablend
description: |
  Build, change, check, export, import and render Omablend 3D scenes
  (.omablend files) from the command line. Use for ANY request to make or
  change a 3D scene, model or animation, to inspect, validate, or convert an
  .omablend scene, to turn one into Wavefront OBJ, glTF (.glb), USD (.usda, .usdc, .usdz) or STL for
  another 3D tool or a 3D printer, to turn a glTF, FBX, USD or OBJ into a scene, to
  work on the scene a person has open in the Omablend window, or to render
  a scene's camera view to a PNG, or its animation to a PNG sequence or an
  MP4 video.
---

# Omablend

Omablend makes 3D scenes from the command line. A scene is one `.omablend` file
of objects, each with a name, a kind, a position, a rotation, a scale and a
material. Units are the scene's own (use metres unless told otherwise), **Y is
up**, angles are degrees, and a primitive at scale 1 is one unit across, centred
on its position. The front of a thing faces +Z, its right is +X.

This page is enough for most scenes. The rest is in topics, listed at the end:
`omablend guide lights animation` prints two of them. Read one when you need it,
several in one call, and not before.

## The loop

1. The fields below are enough for most scenes. Only for others ask, all in one
   call: `omablend edit --ops-help curve hair`. `omablend edit --ops-help` alone
   lists every operation in a line each. Send nothing long to your screen: what
   a shell can't show at once costs another call.
2. Build the whole scene in one `edit`, from a script when there are numbers to
   work out. It is all or nothing: an error names the operation, counted from 0,
   and nothing is written.
3. Check it in the same call, and then open the picture:

```bash
omablend edit scene.omablend --new --ops ops.json &&
omablend describe scene.omablend && omablend look scene.omablend sheet.png
```

4. Mend what is wrong with another `edit` (without `--new`), and check again. To
   build your own scene anew from a changed script, give `--replace` for `--new`.

```json
[
 {"op": "add", "kind": "cube", "name": "Leg", "position": [1.1, 0, 0.6], "scale": [0.1, 0.96, 0.1],
  "color": "#6b4423", "onFloor": true,
  "modifiers": [{"type": "array", "count": 2, "offset": [-2.2, 0, 0]},
                {"type": "array", "count": 2, "offset": [0, 0, -1.2]}]},
 {"op": "add", "kind": "cube", "name": "Top", "scale": [2.4, 0.08, 1.4], "color": "#8b5a2b", "restOn": "Leg"},
 {"op": "lathe", "name": "Vase", "profile": [[0, 0], [0.1, 0], [0.16, 0.15], [0.07, 0.35]], "thickness": 0.01,
  "color": "#3a6ea5", "roughness": 0.3, "restOn": "Top"},
 {"op": "add", "kind": "camera", "position": [3.5, 2.4, 4], "lookAt": "Top"},
 {"op": "add", "kind": "sun", "position": [2, 5, 3], "lookAt": [0, 0, 0], "brightness": 0.6},
 {"op": "scene", "width": 1280, "height": 720}
]
```

## Fields

- All objects: `name`, `position`, `rotation`, `scale` (a number or three),
  `parent`, `collection` (made when there is none), `visible`.
- `add`: `kind` is cube, sphere, cylinder, cone, torus, plane, mesh, sun, point,
  spot, area, camera or bone. A mesh takes `"mesh": {"vertices": [[x, y, z], ...],
  "faces": [[0, 1, 2, 3], ...]}`, a face's points counter-clockwise seen from
  outside. A camera takes `fov` (up and down, 50), a light `color` and `shadows`.
- `lathe`: `profile` of `[radius, height]`, `segments` (32), `degrees`, `thickness`
  for an open shell. `extrude`: `outline` of `[x, y]`, `holes` (a list of outlines),
  `depth` along Z, half to each side; `"rotation": [-90, 0, 0]` lays it flat, its y to
  the back. Both take every field of `add`.
- `boolean`: `object`, `with` (a list, removed after), `how`: difference, union or intersection.
- `set`, `remove`, `duplicate` (`count`, `offset`, `linked`): `object` or `objects`.
- `key` starts a movement: `object`, `channel` (position, rotation, scale, color, visible, ...),
  `"keys": [{"frame": 1, "value": [0, 1, 0], "ease": "linear"}, ...]`.
- `scene`: `width`, `height`, `first`, `last`, `fps`, `camera`, `background`, `exposure`.

## Naming and placing

- An object is named by its name when only one has it, its index, or `"#id"`.
  `"objects": [...]` takes several, and `{"collection": "Kitchen"}` all in one.
  Later operations can name what earlier ones added.
- `position` is the middle of a primitive. `onFloor: true` puts a thing's bottom
  on y = 0, `restOn` on top of another and `onSurface` on a hillside under it, so
  heights needn't be worked out.
- `lookAt` turns a camera or a light to a point or an object. They look along
  their own -Z.
- A rotation `[x, y, z]` turns about the scene's axes: Z first, then X, then Y.
- `set` takes any field, or `move`, `rotate` and `scaleBy` from where it is. A
  `parent` carries its children along.
- For an existing scene, `describe` it first, and change only what was asked.

## Which operation

- Boxes, balls, rods: `add`. Turned about an axis (vases, wheels, knobs):
  `lathe`. A flat outline made thick, with holes (brackets, gears, walls with
  windows): `extrude`. Pipes, cables, rails: `curve`. Words: `text`.
- What grows or flows, animals, hands, roots, a handle out of a mug: `blend`, balls
  and limbs with a `soft` radius where they meet, each a named part to change
  later. Don't `boolean` and `remesh` for that.
- Holes and cuts: `boolean`, both solid, the cutter passing a little beyond the
  surface; `"live": true` when it may move later.
- Many of one thing: `duplicate` with `"linked": true`, or an `array` modifier.
- Rows, stairs, fences, books, scattered things, whole furniture: a `recipe`, a
  shape made from numbers. `omablend recipe` lists them, `omablend recipe stairs
  sofa` says what those take.
- A title whose letters come in one by one: a `text` with the recipe
  `builtin:letters` as a modifier (guide `recipes`).
- Rounded edges: the `bevel` modifier; 0.01 to 0.03 on furniture looks real.
- Smooth but for some edges: `"shading": "smooth"` and `sharpen`.
- Two colours on one thing: `paint` gives some faces a material of their own, by
  side, number or place (`{"where": "y > 2 and up > 0.7"}`, `near`, `inside`).
- Panels, tiles, keys, rows of windows: `divide`, then `inset` with `each` and `depth`,
  or the recipe `builtin:panels`.
- Parts that depend on one another's sizes, or motion by formula: `number` and
  `drive`. What goes by where another object is (a piston, a needle): their `reads`.
- Materials are fields of `add` and `set`: `color`, `metallic`, `roughness`,
  `emission`, `transmission` (1 is glass), `clearcoat`, `texture`
  (`{"image": "builtin:wood"}`).
- Anything that walks, on two legs, four or more, and up stairs: bones, then `walk`
  and `ground`, which plan every step (guide `characters`). Don't work steps out yourself.
- Movement: `key`. `ease` is `linear` for what turns evenly, `through` to pass keys
  without stopping; left out, it stops at each. Or four numbers, as a curve in CSS:
  `[0.7, 0, 0.1, 1]` (guide `animation`).
- Group more than a dozen objects by `collection`, so that the person finds their way.

## Light

Give a light a `brightness`, what it adds where its `lookAt` points, and not a
`strength`. A key of 0.5, a fill of 0.15 and a rim of 0.3 come out well where
anything light is in view, twice that where all is dark; about 1 in all is full
white. A `sun` alone at 0.6 will do. With no light at all the scene is lit by a
studio. `render` tells how the picture came out, and what `exposure` would mend it.

## Reading what comes back

- `edit` prints lines with `!`: contacts broken and overlaps made. Read them.
- `describe` gives sizes, places and what touches what. "floats 0.03 above
  Floor", "sunk 0.015 into Floor" and "0.015 short of Seat above" say by how much
  to move a thing. "overlap A and B, 0.1 deep" may be meant, or a mistake. A thing
  on a wall "floats" rightly. A mesh is "closed, volume 0.53" or "open, 12 loose
  edges", and is told of when it is inside out. `--frame N` for a moment of an animation,
  and `--frames` for all of it: what moves, touches and overlaps, and when.
- After animating anything, `describe scene.omablend --motion`: feet that slide,
  jumps, stops, what goes into what, what hangs in the air, joints that cave in,
  each with its frames and how much. Mend those before you render.
- A scene has room for 16 million points and faces that modifiers make, and as many
  again of curves, texts and blends. "aren't worked out" names what is over it and
  shows plain: use fewer levels or copies. Objects alike to the last number take
  little each.
- `describe` also says what the camera sees and warns of what is missing, so
  `check` is only for a file you wrote by hand. Avoid `--json` unless a script
  reads it: it is long. A command exits 1 when it couldn't do its work, never for a
  warning, and then prints `{"ok": false, "error": "..."}` on stdout with `--json`.
- `look` draws the front, right, top, a three-quarter view and the camera's, with
  each object's index. `--object Name` looks closer, `--frame N` at a moment.
- `render scene.omablend out.png --size 960x540` is the finished picture.
  `--traced` bounces light and bends it through glass; it is slow, so try it
  with `--seconds 5`, ask how long with `--estimate`, and only when the picture matters.

If a drawing fails for want of a display, set `DISPLAY`.

## With the person

- When they have the scene open, `edit` changes it in their window as one step
  they can undo, and the other commands see what they see. Never write the file
  yourself then.
- `omablend session scene.omablend` says what they have selected and where they
  look: what "this" and "here" mean.
- What they asked for in so many words ("the seat is 45 cm high") can be kept
  with a `rule`, which later edits are checked against.

## Topics

`omablend guide <topic> [<topic> ...]`:

- `operations`: what `--ops-help` leaves out about each operation, and `edit`'s options
- `modifiers`: mirror, array, subdivision, boolean, bevel, solidify; attributes
- `materials`: textures, and several materials on one object
- `vary`: surfaces that change by formulas: worn edges, dirt in corners, stripes, bumps
- `hair`: fur, hair, grass, brushes: what grows on a surface, and sways in the wind
- `particles`: sparks, rain, snow, dust, embers, confetti, leaves, smoke, swarms
- `recipes`: shapes made from numbers, and writing your own
- `formulas`: numbers and formulas: change one, and the rest follows
- `follow`: things that go along a path, and cameras and heads that go on facing what moves
- `lights`: light and camera fields, cameras without perspective (`height`),
  brightness worked out, softboxes
- `picture`: exposure, environment, sky, depth of field, motion blur
- `animation`: channels, eases, cuts between cameras, changing the timing
- `characters`: bones, skins, poses, feet that stay put, walks over hills and stairs
- `shapes`: smiles, blinks, joints that keep their form
- `blend`: animals, hands, handles, roots: parts that flow into one another
- `sculpt`: rocks, faces, anything soft
- `physics`: things that fall and stack, cloth laid over things or other
  cloth, and cloth that moves: flags, capes, curtains
- `render`: sequences, videos, ray tracing, what is at a pixel
- `describe`: every line it prints, large scenes, faults in an animation, accepting what is meant
- `look`: its views and labels
- `match`: a scene after a photograph or drawings: what is off, and finding the
  camera, the light, places and sizes by itself
- `diff`: what changed between two versions
- `variants`: trying ideas on copies, and taking what is good
- `person`: working on a scene that is open in the window
- `import`: glTF, FBX, USD and OBJ in
- `bake`: an object's look, or a more detailed one's, as pictures on a light
  one, for games and other programs
- `export`: OBJ, glTF, USD and STL out, and what each leaves out
- `file`: the scene file itself, and `check`
