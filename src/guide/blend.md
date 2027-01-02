# Blend: forms that flow into one another

`blend` makes one closed skin of balls, limbs and boxes that run softly into
each other: an animal, a hand, a handle on a mug, roots on a trunk. `boolean`
leaves a hard seam where two things meet, and `remesh` keeps that seam's form.
It stays a list of parts, so one part can be moved at any time.

```json
[{"op": "blend", "name": "Bird", "soft": 0.08, "detail": 0.02, "color": "#8a5a3a", "parts": [
  {"name": "body", "ball": [0.5, 0.35, 0.3], "at": [0, 0.5, 0], "rotation": [0, 0, 15]},
  {"name": "neck", "from": [0.3, 0.6, 0], "to": [0.45, 0.95, 0], "radius": [0.14, 0.08]},
  {"name": "tail", "points": [[-0.4, 0.45, 0], [-0.7, 0.45, 0], [-0.95, 0.6, 0]], "radius": [0.12, 0.07, 0.03]},
  {"name": "wing", "ball": [0.4, 0.2, 0.05], "at": [0, 0.55, 0.25], "soft": 0.03, "mirror": "z"},
  {"name": "eye", "ball": 0.03, "at": [0.5, 1, 0.07], "cut": true, "soft": 0.005, "mirror": "z"}]}]
```

A part is one of:

- `ball`: a radius, or `[x, y, z]` radii. (Radii: a `ball` of 0.5 is 1 across.)
- `box`: its size edge to edge, with `round` for its edges.
- `from`, `to` and `radius` (or `[first, last]`): a limb with round ends; with
  `"flat": true` a cylinder or a cone with edges of `round`.
- `points` and `radius` (one, or one for each): a limb that goes smoothly
  through them: tails, fingers, handles, roots. A radius of 0 ends in a point.

`at` moves it and `rotation` turns it, in the object's own space; `mirror` has it
on both sides of the object's middle, so build an animal about x or z = 0.

- `soft` is the radius of the fillet where a part meets those before it, in
  units: 0 is a hard seam. A part's own goes before the whole's. Large for a neck
  or a root, small for a wing lying on a body or an eyelid. Parts closer than
  half of it grow together: give fingers a small one.
- Let a part begin well inside what it grows from, or it hangs on by a thread.
- `cut` takes a part away from **those before it** in the list. A mug is a `flat`
  limb, its handle, and then the inside cut out, so that the handle doesn't
  show in it.
- `detail` is how wide the faces are. What is thinner is lost, and features need
  some 4 faces across. Halving it makes 4 times the faces; a mesh of 10,000
  takes well under a tenth of a second. Left out, `soft` and `detail` are chosen, told, and kept.

## Changing one

```json
[{"op": "blend", "object": "Bird", "part": "neck", "to": [0.5, 1.05, 0]},
 {"op": "blend", "object": "Bird", "part": "crest", "ball": [0.1, 0.05, 0.02], "at": [0.44, 1.03, 0], "before": "eye"},
 {"op": "blend", "object": "Bird", "part": "tail", "remove": true},
 {"op": "blend", "object": "Bird", "soft": 0.1}]
```

A `part` it has is changed by what you give, one it hasn't is added (at the end,
or `before` another), and `describe` lists them all with their numbers. It says
which can't be seen: they are inside the others, or thinner than `detail`.

Anything else is done to it as to any mesh: `modifier`s keep the parts; `sculpt`,
`paint`, `bevel`, `unwrap`, `skin` and the like make a plain mesh of it, told in
`noLongerBlend`, so do those last. For another colour (a beak, eyes) make another
object with the `parent` set.

## After a picture

Every number moves the surface smoothly, so `match --fit` finds them, a hundred
at once if need be, `soft` too: of a plain thing it goes by the light and dark
between the outlines as well. Rough parts first, about where they go; then open what isn't
known, seen from two sides or more:

```sh
omablend match bird.omablend --view side.png=front --view front.png=right --fit - <<'JSON'
[{"op": "blend", "object": "Bird", "part": "neck", "to": {"fit": [0.15, 0.15, 0]}, "radius": [{"fit": 0.05}, {"fit": 0.04}]},
 {"op": "blend", "object": "Bird", "part": "body", "ball": {"fit": [0.1, 0.1, 0.1]}}]
JSON
```

Begin with each part where it can be seen: one inside the others changes nothing
in the picture, and is told as UNDETERMINED.

A pin can name a part, `{"op": "pin", "object": "Bird", "part": "eye", "at": [412, 160]}`:
its middle, or a `point` of the part's own box.
