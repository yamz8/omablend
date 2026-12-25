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
- What a formula sets can't be set by hand: the refusal names the formula.
  `null` takes a formula or a number away, and the object stays where it is.
