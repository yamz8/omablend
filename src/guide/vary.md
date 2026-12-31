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
  to a ramp, 8 painted numbers (a colour is three), and a limit on the work of all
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
  changes over time. `.stl` has no materials. Edges and hollows are not part of a vary yet.
