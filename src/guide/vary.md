# Surfaces that vary by themselves

`"vary"` makes a material change over its surface by formulas, with no picture:
stains, snow on what faces up, bands, a shade of its own for each object. It is a
list of layers, each laid over the one before and over the material's own colour
and textures.

```json
[{"op": "set", "object": "Rock", "vary": [
   {"where": "smooth(0.5, 0.8, up + 0.2 * noise(x*8, y*8, z*8))", "color": "#f4f7fb", "roughness": 0.9, "bump": 0.01}]},
 {"op": "set", "object": "Post*", "vary": [
   {"along": "random(object)", "ramp": [[0, "#7a5230"], [1, "#a87848"]]},
   {"where": "0.6 * smooth(0.3, 0, height)", "color": "#2a1c10"}]}]
```

- `where`: how much the layer counts, 0 to 1. Left out, everywhere.
- What it brings, one or more of: `color`; or `ramp`, places and colours in rising
  order, with `along`, a formula for the place; `roughness`, `metallic` and
  `emission`, numbers or formulas; and `bump`, how many scene units the surface
  stands out there (a few thousandths go a long way).
- A formula knows `x`, `y`, `z` (scene units from the object's origin, along its
  own axes), `height` (0 at its lowest to 1 at its highest, along its own Y), `up`
  (1 where it faces up, 0 a wall, -1 down), `object` (a number of its own for each
  object, for `random`), and every number painted on the mesh, by its name (guide
  `sculpt`, `modifiers`). `"color": {"attribute": "tint"}` is a painted colour.
- `edge(0.05)` is how near an outward edge or point a place is, and `hollow(0.1)` how
  far into an inner corner, a crease or a gap: see below.
- All of it goes by the object at rest and is carried along when that moves, bends
  or is keyed. `up` is by how it stands in the scene without its animation.
- Functions are those of recipes. `noise(x*8, y*8, z*8)` has lumps an eighth of a
  unit wide, from -1 to 1. Here `noise` and `random` give other numbers than in
  recipes and drives for the same place. Nothing is without a number: a division by
  zero or the root of a negative number counts as 0, where elsewhere it is an error,
  and `describe` warns where that happens.
- `describe` also warns of a layer that is hardly to be seen anywhere, and of a name
  that is painted nowhere.
- `set` changes the object's own material, and `paint` with `vary` one of its parts.
  `null` takes it away. Objects may share a `vary`. The most is 8 layers, 16 colours
  to a ramp, 8 painted numbers (a colour is three, and each width of `edge` or `hollow` one), and a limit on the work of all
  formulas together, which the error names; noises cost most.
- The traced render runs the formulas at each place. The quick render, `look` and
  the window do not: the processor works them out into pictures, which the card
  only looks up, through the same path as an image texture. Copies that come out
  the same share one picture. A layer that is one number for a whole object, such
  as `random(object)`, is that number and needs no picture, so a thousand copies
  stay within the 256 MB the pictures may take. A layer that changes over the
  surface and differs on each copy, because of `object` or of how it stands
  (`up`), gets a smaller picture, or is left out with advice: give each a shade
  with `random(object)`, or `bake`. `describe` says which. Noise finer than a
  texel is lost in the quick one; the traced one keeps it. Glass, coats and sheen
  don't vary, nor do hair and particles but for copies.
- `.glb`, USD and `.obj` files get it as pictures, made for the export, with texture
  coordinates to lay them by; the scene keeps its formulas. `leftOut` names those it
  was left out for: no room, or in USD a colour, roughness, metallic or glow that
  changes over time. `.stl` has no materials.

## Worn edges, and dirt in the corners

A crate whose paint is worn off along its edges, with dirt where the frame meets
the boards:

```json
[{"op": "add", "kind": "cube", "name": "Crate", "position": [0, 0.5, 0], "color": "#2f5d57", "roughness": 0.45, "vary": [
   {"where": "smooth(0.35, 0.5, edge(0.05) + 0.35 * noise(x*9, y*9, z*9) + 0.18 * noise(x*30, y*30, z*30))",
    "color": "#b9a184", "roughness": 0.85, "bump": -0.002},
   {"where": "0.85 * smooth(0.1, 0.8, hollow(0.1) + 0.25 * noise(x*12, y*12, z*12))", "color": "#1f1710", "roughness": 1}]},
 {"op": "inset", "object": "Crate", "faces": "all", "each": true, "amount": 0.13, "depth": -0.05}]
```

- The number in the brackets is how far it reaches, in scene units: a plain number,
  the same everywhere. Beside a square edge `edge(0.05)` falls evenly from 1 at the
  edge to 0 at 0.05 from it, and `hollow(0.05)` does beside a square inner corner.
  A point, or an edge sharper than square, is worn farther in, a blunt one less.
- Add noise to it, and cut it with `smooth`, for an edge that is worn unevenly:
  plain, it is a straight band. Two widths in two layers are bare metal within rust.
- It goes by the shape and not by how that is cut into faces: a flat seam, the facets
  of a round thing and an open border are no edges, and a bevel narrower than the
  width is one. A ball much larger than the width has none; on a stone, or another soft
  shape, ask for a width about as large as its bumps, and for less of it (`smooth(0.1, 0.4, ...)`).
- It sees all of the object, whichever materials its parts wear, and nothing else:
  for dirt where it stands on the floor take `height`. The copies an `array` makes, and
  what is joined, are part of it.
- It is worked out once for a shape and a width, so copies cost nothing more. A
  mesh of a million faces takes some ten seconds for each width.
- `edge` without brackets is a number painted on the mesh by that name, as ever.
