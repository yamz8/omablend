# Numbers and formulas: change one, and the rest follows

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
  `omablend guide follow`). Functions are those of recipes; angles are in degrees.
- A recipe's number can be one too: `"inputs": {"steps": "round(height / 0.18)"}`.
- A number can have keys, on the channel `number.` and its name, and then all
  that is made of it moves, a recipe's shape as well: `{"op": "key", "object":
  "Curtain rail", "channel": "number.open", "keys": [{"frame": 1, "value": 0},
  {"frame": 60, "value": 1}]}`. One that is a formula can't.
- A formula can go by another object too: see below.
- What a formula sets can't be set by hand: the refusal names the formula.
  `null` takes a formula or a number away, and the object stays where it is.

# Going by another object

`reads`, beside `drives` or `numbers`, gives a name to what another object shows
at the frame: its keys, formulas, aim, reach and path all counted. From there on
it is a number like any other, for everything under the object as well.

```json
"reads": {"near": {"distance": ["Door", "Visitor"]},
          "turn": {"object": "Crank", "channel": "rotation.x"},
          "load": {"object": "Sofa", "number": "width"}}
```

- `distance` is between the two origins in the scene, and takes nothing beside it.
  The object itself may be one of them: a lamp's `strength` by how near a hand is,
  a camera's `focus` on a runner.
- A `channel` is named as in `drives`, and measured as there: from the parent of
  the object read, so an engine can be moved and turned without its insides
  noticing. `"space": "world"` has it in the scene, as for a height.
  `"from": "Engine"` measures a position or rotation along the axes of another
  object, as for a pin on a crank and a piston beside it.
- For something that turns, read it from its parent: a crank keyed from 0 to 720
  reads so. In the world, or `from` another, a turn is folded to within half a
  turn and may jump, and under a parent of uneven scale it is a guess.
- What is read can't go by the reader in turn, also not through a parent, an aim,
  a reach, a path or a number; the refusal says who goes by whom.
- `describe --frame 20` tells each such number and what it came to at that frame.
- When the object read is removed the number stays at what it was at rest, and the
  result says so in `keptNumbers`. Copies made together read each other.

A piston, with crank and piston both children of the engine, at whose origin the
crank turns; the rod is 1 long:

```json
[{"op": "number", "object": "Engine", "numbers": {"throw": 0.3, "rod": 1}},
 {"op": "drive", "object": "Piston",
  "reads": {"turn": {"object": "Crank", "channel": "rotation.x"}},
  "drives": {"position.y": "throw * cos(turn) + sqrt(rod ^ 2 - (throw * sin(turn)) ^ 2)"}}]
```

A door that opens as somebody comes within 3, and stands wide at 1:

```json
{"op": "drive", "object": "Door", "reads": {"near": {"distance": ["Door", "Visitor"]}},
 "drives": {"rotation.y": "(1 - smooth(1, 3, near)) * 90"}}
```

A gauge's needle that shows a height from 0 to 10:

```json
{"op": "drive", "object": "Needle",
 "reads": {"height": {"object": "Balloon", "channel": "position.y", "space": "world"}},
 "drives": {"rotation.z": "120 - clamp(height, 0, 10) * 24"}}
```
