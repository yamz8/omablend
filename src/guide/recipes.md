# Recipes: shapes made from numbers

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

- `omablend recipe` lists those Omablend comes with: a sofa or
  armchair, table, bed, lamp, plant, bookcase, books, cushions, curtain,
  kitchen, door, window, stairs, spiral stairs, fences, bricks, a softbox on
  its stand, panels (windows, tiles, keys) on any shape, gears and knurls, copies in a circle, marks round a dial, things
  scattered over a surface (or round an area of it) or set along a curve, a
  text's letters arriving one after another.
  `omablend recipe stairs sofa` says what the inputs of those are, and
  `omablend recipe stairs --whole` prints one as it is written, to start your
  own from.
- `omablend recipe --nodes` lists every node, field and function. Read it
  before writing a recipe. `omablend recipe mine.json` checks yours.
- Every number can be a formula: `"index * run"`,
  `"if(index % 5, 0.01, 0.02)"`, `"0.8 + 0.2 * random(index)"`.
- `parts` moves, turns and sizes each separate part of a shape by formulas of
  its own: a text's `letters`, `words` or `lines`, or the loose `pieces` of
  anything else, as of an assembly taken apart. The text stays text.
- The object's own mesh is `base` in the recipe; one that doesn't use it makes
  its shape from nothing, so any kind will do. Leave the object's scale at 1,
  or everything the recipe makes is scaled by it.
- `noise` and `random` here give other numbers than a material's `vary` does for
  the same place, so a stain can't be put on a recipe's bump by the same formula.
- An input can be another object, given by name or index: the ground stones
  lie on, the curve a fence follows. Move or reshape that one, and the shape
  follows. It stays visible; hide it with `"visible": false` if it is only a
  guide.
- A recipe can name `materials` and paint its parts with them (a node
  `paint`, or `raise` for panels): the window's panes are in its `Glass`, the bookcase's books in its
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

## Titles that come letter by letter

`builtin:letters` has a text's letters drop, rise, turn or grow into place one
after another, by one number that goes from 0 to 1:

```json
[{"op": "text", "name": "Title", "string": "HELLO", "size": 1},
 {"op": "number", "object": "Title", "numbers": {"in": 0}},
 {"op": "modifier", "object": "Title", "type": "recipe", "recipe": "builtin:letters",
  "inputs": {"arrive": "in", "stagger": 0.7, "rise": 0.8, "turn": 90}},
 {"op": "key", "object": "Title", "channel": "number.in", "keys": [{"frame": 1, "value": 0, "ease": "linear"}, {"frame": 40, "value": 1}]}]
```

For another way of moving write a recipe with `parts`: a wave is
`"move": [0, "0.1 * sin(phase - index * 40)", 0]` with `phase` driven by `frame`.

In `.glb` and USD each letter is an object with its own keys (`omablend guide export`).

In the file each recipe is written once, in `"recipes"`, by name:

```json
"recipes": {"Posts": {"inputs": {"count": 5}, "nodes": {...}, "result": "posts"}},
"objects": [{..., "modifiers": [{"type": "recipe", "recipe": "Posts", "inputs": {"count": 9}}]}]
```
