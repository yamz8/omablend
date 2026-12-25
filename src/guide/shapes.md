# Shapes: a smile, a blink, a joint that keeps its form

A mesh can hold other forms of itself, each with a name, and show any of them by
a `weight`: 0 is none of it, 1 all, and they add up. Sculpt straight into one, or
edit a duplicate and take it `from` that (the points must be the same ones):

```json
[{"op": "sculpt", "object": "Head", "shape": "smile", "mirror": "x", "strokes": [
   {"brush": "grab", "at": ["front", 0.12, -0.15], "radius": 0.1, "move": [0.03, 0.04, 0]}]},
 {"op": "key", "object": "Head", "channel": "shape.smile", "keys": [
   {"frame": 1, "value": 0}, {"frame": 12, "value": 1}]},
 {"op": "shape", "object": "Arm", "name": "elbow", "bone": "Lower.L", "weight": "min(bend / 90, 1)"}]
```

- Sculpting into a shape works on the mesh with all of that shape, and leaves
  the mesh itself as it is. To see it, give it `weight` 1 for the while.
- A `weight` that is a formula can go by a number of another object, as one
  slider for a whole face does, or by how far a `bone` is bent: `bend`, in
  degrees, never below 0, or `bendX`, `bendY`, `bendZ` about its own axes. That is
  how an elbow is kept from thinning or a shoulder from sinking: bend it, see
  what is wrong, and sculpt that into a shape the bend brings in.
- Shapes come before the modifiers and the skin, so half a face and a `mirror`
  smiles on both sides, and it is the unbent arm that is sculpted.
- Finish the mesh first. `remesh`, `simplify`, `inset` and the like carry shapes
  along as near as they can; what can't is refused, and says so.
- `describe --json` tells an object's `shapes`, their weights and how many
  points each moves. glTF takes them out and in as morph targets, with their
  keys; USD has the mesh change, a set of points for each frame, without the
  shapes; OBJ and STL have it as it is at rest.
