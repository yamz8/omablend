# Things that fall, hang and blow: simulate, drape and cloth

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
- What isn't in `objects` stands still, or goes and bends as its keys, bones
  and shapes have it, and pushes what it hits: a foot kicks, a back carries.
  Without a floor, things fall for ever (`fellOff`).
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
  finer by itself (`detail`). It takes a few seconds, 10 or
  more with a high `detail` (60 and up), which gives finer folds and no more stretch.
- `pins` keep points where they are: `[[-0.5, 2, 0], [0.5, 2, 0]]` hangs a
  curtain or a flag by its corners.
- `throughOthers`, `throughCloth` or `throughItself` in the result mean it isn't
  clean: look closely there, and try a higher `detail` or `thickness`. `stretched`
  means it is caught on something, as on the point of a cone. Silk that slides
  off and crumples in a heap may not come to rest: `atRest` is false then.
- Several `objects` fall together and lie on each other, a napkin on a
  tablecloth: begin with one above the other. What was draped by an operation
  before lies there like any other thing. Linked copies among them get a mesh
  each.
- A pin can be a line, `[[-0.5, 2, 0], [0.5, 2, 0]]` inside the list, and holds
  every point along it: `"pins": [[[-0.5, 2, 0], [0.5, 2, 0]]]`.
- Drape after `simulate`, with `frame` the last one, to lay cloth on what fell.

`cloth` lets a mesh move as cloth over the scene's frames: a flag, a cape, a
curtain something goes through, a sheet that falls off a table. A flag on a pole:

```json
[{"op": "add", "kind": "plane", "name": "Flag", "position": [0.78, 2.5, 0], "rotation": [90, 0, 0], "scale": [1.5, 1, 0.9]},
 {"op": "cloth", "object": "Flag", "pins": [[[0.03, 2.05, 0], [0.03, 2.95, 0]]], "wind": [7, 0, 1.5], "made": "silk", "before": 48}]
```

- What it hits may move, by keys, by bones or because it was simulated: do
  that first, and `cloth` last.
- Name cloths that touch in one operation, `"objects": ["Skirt", "Cape"]`, and
  they push each other; in operations of their own, the later gives way to the
  earlier, which is quicker and enough where that one wouldn't yield. `pins`,
  `made` and `pinnedTo` can say something for each: `{"Skirt": "silk",
  "Cape": "wool"}`. A cape and a skirt that touch take some twice as long as
  one by one, sheets that lie on each other all over three to six times.
- Pins go with the cloth object. A cape's go with who wears it:
  `"pinnedTo": "Chest"`, a bone or any other object.
- A cape is a `mesh` made round its wearer: the top edge close about the neck,
  the rest out over the shoulders and arms, clear of all. Pin the top points by
  number, and name in `over` the body and the floor, not the collar it is sewn
  to. Pins by number hold those points alone: where the cloth is cut finer, the
  ones between them hang free. 5 000 points take about half a second a frame.
- `before` lets it hang and settle unseen first, so that frame 1 isn't a flat
  board. The wind blows then too.
- Do it again after changing anything it hangs from or hits: it replaces what
  it did, and begins as its mesh was. It says at which frame it goes through
  something or is stretched: look at that one.
- Cloth that begins or gets in itself, in another cloth or in a closed body
  works its way out over some frames. `throughItself`, `throughCloth` and
  `throughOthers` say `from` which frame it was so and in how many places it
  still is `atEnd`: what pins or a tight body hold there stays there.
- It is kept as a shape for every frame, `cloth 2` and so on. glTF carries them,
  and USD has the cloth's points at every frame. A long scene with a high
  detail makes a large file.

A person can do the same in the window with `Shift+G`, which works on a copy
beside the scene. An edit of yours goes through meanwhile; if it changes what is
falling there, yours is kept and theirs is dropped.
