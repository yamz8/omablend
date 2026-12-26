# Sculpting: rocks, faces, anything soft

`sculpt` pushes the points a mesh has and makes none, so give it enough first:
`remesh` with a `size` about a fifth of the smallest brush you will use. Then
one `sculpt` with a list of `strokes`, large shapes first and details last. A
primitive's flat faces show through a remesh: for skin, begin with a `smooth`
over all of it (`"at": "all"`, `radius` 0.2 of its size).

A stroke says where it goes in the way a `look` at the object shows it, in
scene units: `["front", 0.3, 0.1]` is 0.3 to the right of the object's position
and 0.1 above it as seen from the front (the front's right is +X, the left
side's is +Z), on whatever is met first there. `["toward", 1, 1, 0]` is where a
line from its middle that way comes out, and `[x, y, z]` the nearest place on it
to a point in the scene. A list of places is a smooth line through them.

- `draw` raises by its `amount` (below 0 sinks), `crease` cuts a line in, or
  raises one above 0; `inflate` swells; `grab` moves a part by `move`: use it
  for proportions. For these `amount` is what you get: 0.05 is 0.05 high,
  however the line runs or crosses itself.
- `flatten` cuts facets, `pinch` sharpens an edge, `smooth` evens out what is
  smaller than its `radius`, `rough` makes bumps about as wide as its `radius`
  with `"at": "all"`, and `mask` holds places still for later strokes (amount
  -1 takes it off).
- `"mirror": "x"` does both sides alike, for faces and animals.
- `"pressure": [0.2, 1, 0.4]`, one for each place, thins a stroke out as a pen
  does.

```json
[{"op": "add", "kind": "sphere", "name": "Rock", "scale": [1.6, 1.1, 1.3]},
 {"op": "remesh", "object": "Rock", "size": 0.018},
 {"op": "sculpt", "object": "Rock", "strokes": [
   {"brush": "rough", "at": "all", "radius": 0.7, "amount": 0.18},
   {"brush": "flatten", "at": ["toward", 0.7, 0.8, 0.6], "radius": 0.55},
   {"brush": "crease", "at": [["front", -0.5, 0.35], ["front", 0.1, -0.2]], "radius": 0.09, "amount": -0.06},
   {"brush": "rough", "at": "all", "radius": 0.16, "amount": 0.025}]}]
```

Look after every few strokes, from two sides at least, and mend with small ones.
Pulled far, a surface gets long faces: `remesh` again. For a body with a
neck and limbs begin with a `blend`, whose parts flow into one another, and sculpt
that. To grow one on a mesh there is, join a solid with `boolean`, `remesh` the two
into one skin and `smooth` where they met. `remesh` keeps materials, weights and texture coordinates as near as
it can, but values on edges are lost (told in `lost`) and hard edges come out
rounded. When the shape is done, `simplify` it to the `faces` it needs.
