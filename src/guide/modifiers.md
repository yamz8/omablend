# Curves, text, attributes and modifiers in the file

## Curves and text

A curve stands where the mesh would, `"mesh": {"curve": {"points": [[0, 0, 0],
[1, 1, 0]], "radius": 0.05}}`, with the fields the `curve` operation takes;
its vertices and faces are made from it and never written. Text does the
same: `"mesh": {"text": {"string": "OPEN", "size": 0.4, "depth": 0.05}}`, with
the fields the `text` operation takes.

## Attributes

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
  materials a face wears. `sharp`, a `flag` on edges,
  marks where light breaks on a surface that is otherwise smooth (below).
  Omablend draws by no other attribute yet: the rest are kept for you to read, and go along in a USD file, where a
  `number` on edges named `crease`, 0 to 1, is USD's own crease.
- Edges marked `sharp`: with `shading` `smooth` they are the only sharp ones,
  with `auto` they are sharp as well as those over 40 degrees, and with `flat`
  all are already. They part the light and leave the form: `sharpen` marks
  them, by `edges`, `angle` or the outline of `faces`. A mark needs others to go
  on from it, all the way round or to a border: one that ends inside a surface
  parts nothing at that end. A subdivision still rounds the form there, and keeps
  the mark along the pieces. A bevel takes the edge away and its mark with it.
  Extruding, cutting, joining, mirroring and booleans keep the marks of the edges
  that stay. `remesh` and `simplify` make new edges, so they lose them and say so
  in `lost`: mark them again. OBJ, glTF and USD take them out as normals, and an OBJ also writes them as `s` groups.
- `omablend describe --json` gives each one's name, kind, count, `min` and
  `max`, and for a flag on edges how many are `marked`; the values themselves are in the file.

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
