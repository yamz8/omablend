![Omablend showing a few primitives with metal, clay and glowing materials under a sun, in the material preview](docs/screenshot.png)

# Omablend

Omablend is an agent-first 3D studio for Omarchy: you and your coding agent
model, light, animate and render the same scene, at the same time. You drive
it from the keyboard the way you would Blender: add primitives, move, rotate and scale them with G, R and S, shape
their meshes in edit mode, give them materials, light the scene, and render a
camera's view to a PNG. A scene is one readable `.omablend` JSON file, and
coding agents work on it from the command line, on the same scene you have
open: what an agent changes appears in your window as one step you can undo.
It follows the Omarchy theme and language live.

## What it does, and doesn't

It does:

- Primitives (cube, sphere, cylinder, cone, torus, plane), each with its own
  polygon mesh.
- Edit mode on vertices, edges and faces: move, rotate, scale, extrude,
  inset, bevel, loop cut, subdivide, delete.
- Curves with a thickness, for pipes, cables, rails and frames: drag their
  points and handles at any time, make them thicker or twist them at a point,
  and cut with them.
- Text made solid, for signs, titles and labels, which stays words that can be
  changed: in any installed font, or in one that comes with Omablend and so
  looks the same on every computer.
- Balls, limbs and boxes that flow softly into one another, for animals, hands,
  handles and roots, which stay parts that can be moved: made in `omablend edit`,
  with how soft each is in the panel.
- Exact amounts typed into any of them: `G` `X` `2` moves two units along X.
- Solids cut out of, joined into or intersected with one another.
- An agent beside you: `/` asks your Omarchy agent to change the scene, and
  its changes appear in the window.
- Image and built-in textures on materials: colour, normal, roughness, metallic, occlusion, emission and opacity, with leaves and fences cut out by an image's own clear parts.
- Multi-selection by click, Shift+click and box; hiding and showing objects;
  undo and redo.
- Parenting: an object linked to another moves, turns and scales with it.
- Collections: named groups of objects, one in another, shown as folders and
  hidden, selected, exported or looked at together.
- Rules: what the scene is to keep, such as a cup resting on its tray, checked
  after every change, yours or an agent's.
- Mirror, Array, Subdivision, Bevel, Thickness and Boolean modifiers, which
  repeat, smooth, round, wall, cut or join a mesh without changing it: move a
  window and its hole goes along, its rounded rim too.
- Recipes: stairs, fences, bookshelves, brick walls, things scattered over the
  ground or set along a curve, each made from a few numbers you can change at
  any time, and new ones from nodes and formulas that you or an agent write.
- Materials: colour, metallic, roughness, emission, glass, a clear coat, the
  sheen of cloth, light under the surface as in skin and wax, and flat, smooth
  or automatic shading; several on one object, each worn by the faces you
  choose.
- Solid, wireframe and material preview views.
- Scenes of many thousands of objects: like ones are drawn together, and far
  ones with fewer triangles.
- Sun, point, spot and area lights (softboxes, rectangular or round), and
  cameras; looking through the active camera.
- Exposure in stops, a filmic view that rolls highlights off, and white
  balance, as settings of the scene.
- Rendering the camera's view to PNG, with the materials, shadows, ambient
  occlusion and a glow around emissive objects.
- Traced renders, `omablend render --traced`: light bounces, glowing objects
  light the room, shadows soften, metal reflects the scene and glass bends
  what is behind it. They need no GPU and no display. Sheen and light under
  the surface show only here and in the traced view: the material preview has
  neither, though it does have the clear coat.
- Motion blur: what moves, turns, grows, follows a path or a parent, and the
  camera itself, smeared over as much of a frame as the scene's shutter is open.
  Plain renders blur shapes that change too; the traced view shows stills.
- A traced view in the window, which clears up while nothing changes: soft at
  first, readable in a second or two, and as a traced render after minutes. It
  runs at the lowest priority on at most four threads, and not while you drag.
- Render passes, `--traced --passes`: the light, albedo, normals, position,
  depth, and which object and material each pixel shows, in one OpenEXR file
  that Blender and compositing tools read.
- glTF (`.glb`, `.gltf`), FBX, USD and OBJ import, and export to OBJ (with its `.mtl`),
  glTF (`.glb`), USD (`.usda`, `.usdz`) and STL. A glTF or FBX brings its textures, and an
  export takes them along; a USD file also holds the parents, attributes,
  lights, cameras, keyframes, bones and shapes.
- Work not saved is kept through a crash, and a scene changed by another
  program is never saved over without asking.
- Keyframe animation of an object's transform, colour, material, a light's
  strength, a camera's field of view and whether it is shown.
- Sculpting with brushes that draw, inflate, crease, grab, smooth, flatten,
  pinch, roughen and mask, mirrored if you like and by a pen's pressure; a remesh
  to even quads, and a simplify to fewer faces. An agent draws the same strokes
  in `omablend edit`.
- Bones that bend a mesh, with the weights found for you; poses with keys, and
  feet and hands that stay where they are planted. Characters come in from glTF
  and go out to it.

Traced renders are saved from the command line only. Where it is going is in
[docs/roadmap.md](docs/roadmap.md).

## Lights and the views

Solid and wireframe always use a built-in studio lighting, so modelling looks
the same whatever the scene's lights do. The material preview (`Z` twice) and
the render use the scene's own lights once it has a visible one, with a dim
studio image behind them for metal to reflect, and the studio lighting when it
has none, so a scene is never black. Emissive objects glow in both.

Light adds up and the render clips at white: a surface facing a sun gets
about its strength, and from a point or spot light d units away about
strength / (1 + d² / 10), with the studio image adding 0.3; about 1 in all
is full white on a white surface. A new scene's view is filmic, which rolls
off what is brighter instead of clipping it. `omablend render` prints how much of the
picture is blown out, and `omablend edit` can set a light by the brightness
wanted where it points (`"brightness": 0.5` with `"lookAt"`).

## Parenting

`Ctrl+P` links the other selected objects to the active one, its children;
moving, turning or scaling a parent then carries its children, and theirs,
along. Each object still keeps its own place in the scene, so a link never
moves anything by itself, and removing a parent leaves its children where
they are. The one limit: scaling a parent unevenly while a child is turned
against it would shear the child, which an object's scale can't hold, so
the child is stretched along its own axes instead.

## Collections

`M` puts the selected objects in a collection: a new one, which you name at
once, or one there is. Collections are the folders in the object list, and
one can be in another. A click on a folder selects what is in it, its eye
hides all of it, a double click renames it, and a right click offers a
collection inside it and removing it, with or without its objects. Drag rows
into a folder, or below the last row to take them out. An object is in one
collection at most.

`omablend export scene.omablend chairs.glb --collection Chairs` exports one
collection, and `describe` and `look` take `--collection` too.

## Rules a scene keeps

`K` has the scene keep something as it is: one object where it is, on the
floor, clear of everything, at its size or height, or in the camera's view; or,
with two selected, the other one resting on the active one, touching it, clear
of it or as far from it as now. Rules are saved with the scene and listed under
the objects, broken ones first with what was measured. A rule changes nothing
by itself. Its lock makes it one that must hold: an agent's edit that would
break it is refused, and the agent is told why. You can still break it by hand.

Agents make them with the operation `rule`, which also takes a range, a whole
collection and a note on why the rule is there. `describe` and `check` say how
each stands, and `edit` and `diff` which were broken or are kept again. Rules
are about the first frame, and one that would need more than 1,000 objects
measured says that it wasn't checked.

## Changes you can read

`omablend diff before.omablend after.omablend` says what is different between
two versions of a scene: what was added, removed, moved or recoloured, with the
values before and after, and which contacts were broken. Named alone, a scene
open in the window is compared with its saved file. `omablend edit` says the
same in short after every edit: "Moved 1, 1 contact broken".

With `--picture change.png` both draw it too: before and after side by side,
framed on what changed, with what was added, removed and changed outlined.
`omablend edit --dry-run --picture` shows a change without making it.

When an agent changes the scene you have open, a card in the view lists what
came, went or changed, and the same objects are outlined: added in green,
removed in red, changed in amber, with a grey box where one was before. `B`
shows the scene as it was, and `B` again the change; a click on a line selects
the object. Edits in a row add up into one change, so it also says what was done
while you were away. `Shift+B` dismisses it, and so does working on. From the
scene as it was, working on leaves the change out, as after undo.

## Variants

To try something without touching the scene, or several ideas at once, make
variants of it: `omablend variant new room.omablend cosy` copies the scene to
`room.variants/cosy.omablend`, to be worked on like any other, by you or by an
agent. `omablend variant look room.omablend compare.png` draws them all side by
side, and `omablend variant take room.omablend cosy` brings one back, or with
`--only Lamp` some of its objects. The scene may be worked on meanwhile: what
each side alone changed is kept, and where both changed one thing it asks.
`omablend variant --help` has the rest.

In the window `V` shows the scene and its variants side by side, all seen from
one eye that a drag in any of them turns. `←` and `→` choose one, `↑`, `↓` and
`Space` leave out what you don't want of it, and `Return` takes it as one step,
which `B` then shows before and after. A variant an agent is still working on
changes before your eyes.

## Modifiers

The properties panel's Modifiers part adds a Mirror, an Array, a
Subdivision, a Bevel, a Thickness, a Boolean or a Recipe to the active object, and shows each as a card,
applied first to last. They change what is drawn, picked, rendered and exported, not the
object's own mesh, which edit mode goes on editing: an edit shows in every
copy at once.

- **Mirror** adds a copy reflected about the object's own origin along each
  axis switched on (X to start with). Vertices on the mirror plane are
  shared, so half a shape mirrors into a whole one with no seam.
- **Array** makes a count of copies in all, each the offset further on.
  The offset is in scene units along the object's own axes, whatever its
  scale: a table leg scaled to 0.1 across with an offset of 2.2 has its copy
  2.2 units away. A new array's offset is the object's width along X, so the
  copy shows at once, just touching it.
- **Subdivision** smooths the mesh by Catmull-Clark, 1 to 4 levels, each
  splitting every face into quads, so a cube rounds into a ball; with Auto
  shading the result is drawn smooth, and applying it sets the object Smooth.
- **Bevel** cuts back the edges sharper than an angle, 30° to start with, flat
  or in up to 32 segments. After a Boolean it rounds the rim of the hole too,
  wherever the hole goes. The width is in scene units, and narrows just where
  there is no room for it; the card says so. "Or marked by" names an attribute
  on the edges to go by instead, whose numbers scale the width.
- **Thickness** (`solidify` in files and for agents) turns a sheet into a
  closed solid and hollows out a closed mesh. Side says where the wall goes:
  -1 inside, 1 outside, 0 half each.
- **Boolean** cuts the other selected objects out of the active one, joins
  them into it or keeps what they have in common, as `Ctrl+-`, `Ctrl++` and
  `Ctrl+*` do. The others stay, drawn as outlines: move, turn or reshape one
  and the cut follows as you drag. They go along with the object they shape,
  and are neither rendered nor exported unless Shown is on. A cut that can't
  be made says why on its card.
- **Recipe** makes the shape from numbers: 14 steps instead of 12, a longer
  fence. Pick one from the menu and its numbers are on the card. Some follow
  another object, such as the curve a fence runs along: select that one too
  and press its button. `omablend recipe` lists those there are, and
  `omablend recipe --nodes` what to write your own from.
  "Nodes" on its card, or `N`, opens the board: each node and what it is made of, laid
  out by itself. Choose one with the arrows or a click to change its fields,
  `A` adds one, `Delete` takes one away and `Escape` closes the board. The
  shape in the viewport follows each change.

The switch on a card turns a modifier off and on; Apply bakes it, with any
before it, into the mesh; Remove drops it. Each is a step to undo. Arrays
of arrays multiply, and each level of subdivision has four times the faces,
so an object's copies stop at 250,000 faces and a subdivision at the highest
level under it, and the panel says when they did. `docs/table-legs.omablend`
makes a table's four legs from one.

## Numbers, formulas and paths

Type `=` in a field and it takes a formula: `= width / 2` in a position, a
size or a recipe's number. The names in it are the numbers of the object or of
the ones it belongs to, which the panel lists and changes under Numbers: write
`width = 2.1` to add one. Change it, and everything made from it follows. A
field with a formula shows what it comes to in the accent colour, and the
formula itself while you edit it; a plain number typed takes its place.
A number has a ◆ too: animate a curtain's `open`, and the whole curtain draws.

With a curve selected along with an object, "Follow the curve" puts the object
on it. "Along it" says how far, and has a ◆ to animate it. With more objects
selected, the rest follow behind, as wagons do. With any two objects selected,
"Aim at the other object" has the active one go on facing the other, wherever
either goes: a camera that keeps a runner in the picture.

## Animation

The timeline along the bottom of the window shows the frame range, the
current frame and the keys of the selected objects (other objects' keys
dimmer). Click or drag in its numbers to go to a frame, or use `←` and `→`;
`P` plays and pauses, looping unless the loop button is off; Start, End and
FPS set the range and the speed, saved with the scene.

`I` sets a key on the selection's position, rotation and scale at the
current frame, `Alt+I` removes the keys there. In the properties panel each
value that can be animated has a small diamond beside it: hollow with no
animation, outlined when the value is animated but has no key at this frame,
filled when it has one here. Clicking it keys just that value, or removes its
key. Once a value has keys, editing it in the panel or the viewport sets a
key at the current frame. Clear animation in the panel removes all of the
selection's keys, leaving each object as it shows at the current frame.

Keys on the timeline select with a click (Shift+click adds), move with a
drag (with `Ctrl` held at the release they are copied instead), and the
buttons beside the frame set how the selected keys go on to the next one:
constant, linear, smooth, through (past the keys without stopping), a slow
start or a slow end, overshoot or bounce. The last of them opens the curve
itself, with two handles to pull and every ready one below it: the scene
follows, letting go makes one step, and `Esc` before that puts it back. With
the keyboard, `Tab` goes from handle to handle, the arrows move one and with
`Shift` farther. The window goes on beside it: move along the
timeline, play or turn the view to see a pull between the keys. It stays while
keys are chosen, and `Esc` closes it. `Shift+I` retimes: everything from a frame on comes later or earlier, or a range is played slower or faster with
what follows carried along; the scene's last frame goes with it. A key on a
camera's ◆ beside "Renders come from this camera" cuts to it there. Moving through frames never changes the scene
or its undo; every key change is one step to undo. The timeline is off in
edit mode, which holds the frame still.

`Shift+G` lets the selection fall: as solid things of wood, rubber and so on,
which become ordinary keys, or as cloth, which falls and stays so or moves over
the frames, held by an edge, its corners or the points selected in edit mode.
It is worked out beside the window, on a copy, with a card that says how far it
is and stops it. What you or an agent change meanwhile stays, and the result
goes in as one step to undo. If what falls was itself changed, nothing goes in
and the card says so; if only what it lands on was, it goes in and the card
offers to do it again.

## Keys

`?` shows all of these in the window.

### Objects

| Key | Action |
| --- | --- |
| `Space` | Add an object |
| `Shift+D` | Duplicate the selection |
| `Alt+D` | Make linked copies: a change to the shape or material of one changes all |
| `Alt+U` | Give a linked copy a shape and material of its own |
| `Delete` | Remove the selection |
| `↓` / `↑` | Select the next / previous object |
| `Tab` | Edit the active object's mesh |
| `Ctrl+Tab` | Sculpt the active object with brushes |
| `F2` | Rename the active object |
| Click / Shift+click | Select an object / add or remove one |
| Drag / Shift+drag | Select / add what a box takes in |
| `A` | Select all |
| `Alt+A`, `Esc` | Select none |
| `H` | Hide the selection |
| `Alt+H` | Show every object |
| `M` | Put the selection in a collection |
| `K` | Have the scene keep something as it is |
| `V` | Compare the scene's variants and take from them |
| `B` | See the scene as it was before an agent's change, or after |
| `Shift+B` | Dismiss an agent's change |
| `Ctrl+P` | Parent the selection to the active object |
| `Alt+P` | Clear the selection's parents |
| `Ctrl+-` / `Ctrl++` / `Ctrl+*` | Cut the others out of the active object / join them into it / keep what they have in common, all still editable |
| `Ctrl+Alt+-` / `Ctrl+Alt++` / `Ctrl+Alt+*` | The same, for good: the others are used up |

### Move, rotate, scale

| Key | Action |
| --- | --- |
| `G` / `R` / `S` | Move / rotate / scale the selection |
| `X` `Y` `Z` | Lock to an axis |
| `0`–`9` `.` `-` | Type an exact amount |
| `Ctrl` | Snap while held |
| `Return`, click | Confirm |
| `Esc`, right click, `Ctrl+Z` | Cancel |

### View

| Key | Action |
| --- | --- |
| `1` `3` `7` | Front, side, and top view |
| `Alt+1` `3` `7` | The same, in edit mode too |
| `Home` | Show the whole scene |
| `.` | Frame the selection |
| `Z` / `Shift+Z` | Next / previous view: solid, wireframe, material preview, traced |
| Middle drag, Alt+drag | Orbit |
| Shift+middle drag | Pan |
| Wheel | Zoom |

### Lights and camera

| Key | Action |
| --- | --- |
| `Space`, then `7` `8` `9` `A` `0` | Add a sun, point light, spot light, area light, or camera |
| `0` | Look through the camera, or back |
| `Ctrl+Alt+0` | Put the camera at this view |
| `Ctrl+0` | Make the selected camera the one that renders |
| `F12` | Render the camera's view to a PNG |
| `Ctrl+F12` | Render the animation to a video or a PNG per frame |

### Animation

| Key | Action |
| --- | --- |
| `I` | Key the selection's position, rotation and scale |
| `Alt+I` | Remove the selection's keys at this frame |
| `Shift+I` | Retime: move, slow or speed up keys |
| `Shift+G` | Let the selection fall, or be cloth |
| `P` | Play or pause |
| `←` / `→` | The frame before / after |
| `Shift+←` / `Shift+→` | The key before / after |
| `Ctrl+←` / `Ctrl+→` | The first / last frame |
| Click a ◆ in the panel | Key that value, or remove its key here |
| Drag a key / Ctrl at release | Move the selected keys / copy them |

### Properties

| Key | Action |
| --- | --- |
| `F2`, `Tab` | Into the fields, and on to the next |
| `↑` `↓` | Nudge the number being typed |
| `←` `→`, `1` `2` `3` | Pick the shading, once Tab is on it |
| `Space`, `Return` | Press a modifier's button, once Tab is on it |
| `Esc` | Put back what was typed, or a slider's drag |

### Edit mode

| Key | Action |
| --- | --- |
| `Tab` | Back to object mode |
| `1` `2` `3` | Pick vertices, edges, or faces |
| Click / Shift+click | Select a vertex, edge, or face / add or remove one |
| `A` | Select all |
| `Alt+A`, `Esc` | Select none |
| `G` `R` `S` | Move, rotate, or scale the selection |
| `E` | Extrude, then move along the normal |
| `I` | Inset the selected faces |
| `Ctrl+B` | Bevel the selected edges (`↑` `↓` or the wheel change the segments) |
| `Ctrl+R` | Cut a loop across the edge under the pointer (`↑` `↓`, the wheel or a number say how many) |
| `W` | Subdivide the selected faces |
| `M` | Mark the selected edges as seams, or unmark them |
| `Shift+M` | Mark the selected edges as sharp, or unmark them |
| `X`, `Delete` | Delete the selection |

### Sculpt mode

`Ctrl+Tab`, the brush on the toolbar or the menu. The circle on the surface is
what the brush reaches; beside the object a drag turns the view. The panel has the
brush's size and strength, the axes it works across, and a remesh and a simplify,
each with a number: a brush only moves the points there are, so a shape as coarse
as a new cube is remeshed first. While you sculpt an object its modifiers are
hidden, and one with bones is as it is before they move it. One with shapes asks in
the panel which to sculpt: strokes go into that alone, or into the mesh they all
start from. A stroke is one undo step.

| Key | Does |
| --- | --- |
| Drag | Draw with the brush |
| `Ctrl`+drag | The brush turned round: carve in |
| `Shift`+drag | Smooth it out |
| `F` | Change the brush's size: move, then click, or `Esc` |
| `Shift+F` | Change its strength |
| `X` | Draw |
| `I` | Inflate |
| `Shift+C` | Crease |
| `G` | Grab |
| `S` | Smooth |
| `Shift+T` | Flatten |
| `P` | Pinch |
| `R` | Rough |
| `M` | Mask: hold it still for the other brushes |
| `Esc` | Take back the stroke being drawn |
| `Tab`, `Ctrl+Tab` | Back to object mode |

### Editing a curve

`Space`, then `C`, adds one, and `Tab` edits its points.

| Key | Action |
| --- | --- |
| Drag | Move a point or a handle |
| `Ctrl`+click | Add a point on the curve, or after its end |
| `E` | Extend the selected end |
| `W` | Add points between the selected ones |
| `V` | Make a corner, or smooth again |
| `C` | Join the ends, or part them |
| `Alt+S` | Change the thickness at the selected points |
| `Ctrl+T` | Twist the curve at the selected points |
| `X`, `Delete` | Delete the selected points, or make a selected handle's point smooth |

`G`, `R`, `S`, `A` and the clicks work as on a mesh. "Make a mesh of it" in the
panel gives it vertices, edges and faces to edit instead.

### Editing text

`Space`, then `T`, adds one, ready to be typed over, and `Tab` goes back to its
words. `Return` starts a line, `Ctrl+Return` is done and `Esc` takes the typing
back. The font, size, thickness and spacing are in the panel under the words.

### Scene

| Key | Action |
| --- | --- |
| `Ctrl+Z` / `Ctrl+Shift+Z` | Undo / redo |
| `Ctrl+N` | New scene |
| `Ctrl+O` | Open a scene |
| `Ctrl+S` / `Ctrl+Shift+S` | Save / save as |
| `Ctrl+E` | Export as OBJ, glTF, STL, USD, or USDZ |
| `F10` | To the toolbar, then `←` `→` and `Return`; the menu when it is hidden |
| `T` | Hide or show the toolbar |
| `Ctrl+I` | Import a glTF, FBX, USD or OBJ |
| `/` | Ask your agent to change the scene |
| `?` | Show or hide the shortcuts |
| `Q` | Quit |

## Command line

```sh
omablend scene.omablend                        # open the window
omablend check scene.omablend --json           # validate and list the objects
omablend edit scene.omablend --ops ops.json    # change it by a JSON list of operations, all or none
omablend describe scene.omablend               # the scene in numbers: sizes, what rests on or overlaps what
omablend look scene.omablend sheet.png         # the scene from several sides on one labelled PNG
omablend match scene.omablend photo.png        # how far each thing is from where a picture has it
omablend bake scene.omablend --object Low --from High  # a detailed object's look as pictures on a simple one
omablend export scene.omablend out.glb         # .obj (+ .mtl), .glb, .usda, .usdz or .stl
omablend import model.glb model.omablend       # a glTF, FBX, USD or OBJ as a new scene
omablend session scene.omablend                # what you have open in the window: selection, view, unsaved changes
omablend render scene.omablend out.png         # the active camera's view, and how well exposed it is
omablend render scene.omablend shot.png --frames   # a PNG per frame: shot-0001.png ...
omablend render scene.omablend shot.mp4        # the animation as an H.264 MP4 (ffmpeg)
omablend render scene.omablend out.png --traced --passes   # and out.exr: depth, normals, ids ...
omablend pixel out.exr 320,180                 # which object is at a pixel, and where in the scene
omablend recipe                                # shapes made from numbers; --nodes: what they are written from
omablend skill install                         # the skill for coding agents
omablend guide lights animation                # more of it, by topic
```

Every command takes `--json`, exits 0 or 1, and writes errors to stderr;
`omablend help <command>` lists its options. `omablend skill` prints
the guide for agents, and `omablend guide` the topics that go deeper.

While a window has the scene open, the commands work on it there: `edit`
appears in the window at once, saved too unless you have unsaved changes, and
the others see what you see. They meet over a socket in `$XDG_RUNTIME_DIR`
that only your own programs can reach.

A scene file may carry keyframe animation: the frame range and speed as
`"animation": {"first": 1, "last": 120, "fps": 24}` at its root, and per
object `"tracks"`, one per animated channel (position, rotation, scale,
colour, metallic, roughness, emission, a light's strength, a camera's fov,
visibility, a cut to a camera), each a list of keys with a frame, a value and
an ease (constant, linear, smooth, through, easeIn, easeOut, overshoot,
bounce, anticipate, anticipateOvershoot or elastic, or a curve of its own as
four numbers, as CSS's `cubic-bezier` has them). Keys are world-space values like the object's
own, which are its rest pose. A scene without animation writes neither, so
older files are written back byte for byte. `omablend guide animation`
has the details and `omablend check` lists and counts the keys.

`render` draws one frame (the first, or `--frame N`), the scene's whole
range with `--frames` (or `--frames 10-20`, `1,40,90`, `1-216/24`), one PNG per frame named after
the output, or an MP4 at the scene's frame rate when the output ends in
`.mp4` (or with `--video`), its PNG frames removed after unless
`--keep-frames`. A video needs `ffmpeg` on `PATH`; a transparent render is
laid over its background colour, since MP4 has no alpha. Progress goes to
stderr, and `--json` lists every file written. An export to `.glb` carries
the cameras, the lights (`KHR_lights_punctual`) and the animation too, every
moving object baked a key per frame, and names what glTF can't hold on stderr
and as `leftOut` in `--json`.

An export to `.usda` keeps each object under its parent with its polygons as
they are, writes a mesh that several objects share once, and takes along
attributes, creases, colours and the clear coat. Its paths come from the
objects' lasting ids, so exporting again after a change leaves the others'
where they were. A texture's images go into a folder `textures` beside it, and
never over another file there; a `.usdz` is the same with the images inside.
Lights, cameras and every keyframe are in it. A character goes along with its
skeleton, its weights, its blend shapes and its motion, baked a sample per
frame, and cloth has its points at every frame. A sun is as bright there as here;
lamps fade faster in USD, so theirs are matched at 3.2 units, brighter nearer
and down to half as bright farther off. Blender's import takes a USD sun for
four times as bright as the standard says, and doesn't read keys on lights,
materials or visibility. `export` names what it leaves out on stderr, and as
`leftOut` in `--json`.

An object of several materials stays one object in glTF, USD and OBJ, with a
primitive, a `GeomSubset` or a `usemtl` for each, and a part's material is named
after the part. An import does the same the other way: the first material of a mesh is
the object's own, and the others its parts.

Importing a glTF, an FBX or a USD brings each material's images (colour, normal, roughness, metallic, occlusion, emission and what is clear).
They go into a folder `textures` beside the scene, which names them there, so
the two can be moved together. In a window whose scene isn't saved yet they
wait in `$XDG_STATE_HOME/omablend/images` until it is, and an import that is
undone first leaves nothing behind. A glTF, an FBX or a USD brings
its bones, skins, shapes (morph targets) and one animation. An FBX comes in Y up and in metres, with
its objects parented as they were. So does a USD, whose objects keep their motion as
keys. It may refer to other files in its folder or below, and to no others.

## Building and testing

Omablend is C++ with Qt 6 (Quick, Quick Controls, Quick 3D) and CMake.

Built with:

- [Qt 6](https://www.qt.io): the window, and Qt Quick 3D for the 3D view.
- [Embree](https://www.embree.org) and
  [Open Image Denoise](https://www.openimagedenoise.org), for traced renders.
  Without them Omablend builds all the same, and says so when asked for one.
- [ffmpeg](https://ffmpeg.org), a program of its own, for videos.
- [ufbx](https://github.com/ufbx/ufbx), in `third_party/ufbx`, to read FBX.
- [Liberation Sans](https://github.com/liberationfonts), in `src/fonts`, the
  font text has when it names none.

```sh
bin/build                                 # into build/
bin/test                                  # builds, then runs every suite offscreen
cmake --install build --prefix ~/.local   # the binary, launcher entry and icon
```

The tests run on Qt's software renderer, where Qt Quick 3D draws nothing, so
they check the scene, the window and its keys rather than pixels.

## Limits worth knowing

- Rendering needs a GPU. In the window F12 says so when it can't draw; the
  command line reaches the GPU through an X display (XWayland on a Wayland
  desktop), so `DISPLAY` must be set, and it fails rather than write a blank
  picture.
- A render is at most 4096 pixels on a side.
- An OBJ import is at most 64 MiB, and a glTF, FBX or USD 256 MiB with its images
  and a million faces.
- Translations are English and Danish.

## License

MIT; see [LICENSE](LICENSE). FBX files are read by
[ufbx](https://github.com/ufbx/ufbx), whose own licence is in
[third_party/ufbx](third_party/ufbx/LICENSE).
