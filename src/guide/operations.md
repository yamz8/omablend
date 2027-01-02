# Building and changing a scene: edit, describe, look

Build a scene with `omablend edit`, check it in numbers with `omablend
describe`, and look at it with `omablend look`. Writing the file by hand
still works, but is slower and easier to get wrong. The loop is: edit,
describe, fix, and look once it reads right.

## omablend edit

Change a scene with a JSON array of operations. It is all or nothing: the
first operation that can't be done stops the batch, nothing is written, and
the error names it by its place in the batch (from 0) and says what would be
accepted.

    omablend edit scene.omablend --ops - --json <<'EOF'
    [ ...operations... ]
    EOF

- `--new` starts an empty scene (the file must not exist). `--replace` does too, and
  writes it over the one that is there: for building your own scene again from a
  changed script. It refuses one the
  person has open, and a file that is no scene.
- `--out other.omablend` writes elsewhere.
- `--ops file.json` reads from a file.
- `--dry-run` checks and reports without saving the scene. You can still
  draw the proposed change with `--picture change.png`.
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
  the object and its visible children together. On a hillside use `onSurface`
  (an object or a collection) instead of `restOn`: it goes by the height under
  the thing, not by the highest point of what it stands on, and sets it in so
  far that no gap shows on the lower side. With `"lean": 30` it is turned square
  to the slope too, by 30 degrees at most; a rock wants that, a tree doesn't.
  All at once: `{"op": "set", "objects": [{"collection": "Trees"}], "onSurface": "Hill"}`.
  What has no ground under it is named, and nothing is changed. Leaning takes
  the thing's most upright axis for its up, so one that was tipped on purpose is
  set straight first. The height is that seen from above, so nothing can be stood
  under a roof that is part of it.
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
  Its letters can move one by one: `omablend guide recipes`.
- `editText`: change any of `text`'s fields. What changes its
  faces or corners makes it a plain mesh, told in `noLongerText`.
- `blend`: balls, limbs and boxes that flow into one another with a `soft`
  radius, kept as named parts that the same operation changes, given the
  `object`. `omablend guide blend` has it all. `boolean` leaves a hard seam.
- `boolean`: cuts `with` [objects] out of `object`, or joins or intersects them
  (`how`). They are removed unless `keep` is true. Every
  one must be solid (closed); a cutter should pass a little beyond the
  surface it cuts through. One that doesn't reach into the object is an
  error, so nothing is lost when it is in the wrong place. The object is
  worked on as it is seen: a mirror, array, subdivision, bevel, solidify or recipe on it is
  baked first, told in `modifiersApplied` (live cuts stay live). What is
  joined to it keeps its own materials, which become the object's (see
  `omablend guide materials`); the walls of a cut and an overlap are in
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
- Panels, tiles, keys, a tower's windows: `divide` cuts four-cornered faces into
  `across` and `up`, or pieces of about a `size`, and `inset` with `"each": true`
  frames every face by itself, moves the middles by `depth` (in below 0) and
  puts them in a `material`. Without `each`, faces side by side are one.
  `extrudeFaces` takes `each` too. To change the counts later, wear the recipe
  `builtin:panels` instead.
  ```json
  [{"op": "divide", "object": "Tower", "faces": {"where": "up < 0.5 and up > -0.5"}, "across": 6, "up": 20},
   {"op": "inset", "object": "Tower", "faces": {"where": "abs(up) < 0.5"}, "each": true, "amount": 0.05, "depth": -0.04, "material": "Glass"},
   {"op": "paint", "object": "Tower", "material": "Glass", "color": "#24384a", "roughness": 0.1}]
  ```
- `faces` and `edges` are a side of the scene's, numbers (`inset` and
  `extrudeFaces` leave them as they were; a cube's are 0 front, 1 back, 2 right,
  3 left, 4 top, 5 bottom), or a place: `{"where": "y > 2"}`, `inside` a closed
  object, `near` an object or a point with `within`, all given holding. A face is
  where its middle is, at rest. `where` knows `x y z` in the scene (`"space":
  "object"` for the thing's own axes: the rungs of a leaning ladder), `height` 0 to
  1 up the thing, `up` 1 to -1, and numbers painted with `attribute`.
  Large faces have few middles: `divide` them first.
- `attribute`: a named value on a mesh's points, edges, faces or corners
  (see `omablend guide modifiers`).
- `paint`: gives some faces a material of their own by its name, or changes,
  renames or removes one (see `omablend guide materials`). Which face
  wears what is the mesh's: painting faces of an object that shares its mesh
  and not its material gives it a mesh of its own, told in `noLongerShares`.
- `sharpen`: marks edges as sharp, or with `clear` unmarks them, on an object
  whose `shading` is `smooth` or `auto`: `edges` ("sharp", a side, or pairs of
  vertices), an `angle` they turn by, or the outline of `faces`. Only the light
  breaks there; for an edge that is really worked, use a bevel. The result's
  `sharpEdges` counts the marked (see `omablend guide modifiers`).
- `unwrap`: lays the mesh out flat as its
  `uv` (see `omablend guide modifiers`), so any shape takes a texture without stretching.
  The result's `unwrapped` gives `islands`, `coverage` (how much of the image
  is used, 0 to 1) and `stretch` (1 is none; over about 1.2 shows). To choose
  where it parts, mark edges first with an `attribute` named `seam`, a `flag`
  on `edge`: a tube wants both rims and one line along its back. Unwrap last,
  after the shape is done; before applying modifiers is fine, they carry it.
- `import`: adds what a .glb, .gltf, .fbx, .usda, .usdc, .usdz or .obj `file` holds. The
  result's `leftOut` says what didn't come in (a second animation, a USD's curves). Its images go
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
  which by its path: `"House / Kitchen"`. A `collection` on `add`, `set` and the like
  makes the one it names when there is none, and says so; a name one letter off
  another's is refused. Group anything over a dozen
  objects: the person finds their way in the list, and you can then change,
  hide, look at and export a part of the scene by its name.
- `rule`: has the scene keep a promise, saved with it and checked after every
  change, yours or the person's. `rule` is `restsOn`, `touches` or `gap` (with
  `with`, the other object), `apart` (overlaps nothing, or not `with`),
  `onFloor`, `size` (with `axis`), `top` (the height of its highest point),
  `place` (at `at`, or where it is), `inView`, or `accept`, which promises
  nothing but quietens `describe` (see `omablend guide describe`). `size`, `top` and `gap` take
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
  channels: see `omablend guide formulas`. A text is a formula, `null`
  removes one.
- `reach`: has a limb of bones bring its end to an object: see `omablend guide characters`.
- `walk`: has a character walk or trot somewhere, and `ground` puts that on hills
  and stairs: in the same guide.
- `follow`: puts objects on a curve: see `omablend guide follow`.
- `aim`: has a camera, a lamp, a head or an eye go on facing another object,
  wherever either goes: in the same guide. `lookAt` turns one once.
- `retime`: moves keys in time, all channels alike: see `omablend guide animation`.
- `unkey`: removes keys, of one `channel` or at some frames; `clearAnimation`:
  all of them, keeping one frame's pose.
- `scene`: the render's size and background, `exposure`, `view` and
  `whiteBalance` (see `omablend guide picture`), `shutter` and `halo` (see the same; none can be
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
