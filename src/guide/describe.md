# omablend describe

`omablend describe scene.omablend` says what is in the scene in numbers,
with no GPU: per object its size, centre, height range (`y 0.96 to 1.04`),
what it rests on, or how far it floats above or is sunk into what is under
it, and any small gap or clash just over its top; then what overlaps or
touches what, what the camera sees and where in the frame (0 to 1 from the
top left), the lights, the environment (with a sky's sun: where it shines, its
colour and brightness), and warnings (no camera, no light, an object below
the floor, zero-size, coincident objects, a name used twice, a camera that
sees nothing, a missing environment image, a scene sun under a sky).

Run it after every change and read it before rendering:

- Something that should stand reads "on the floor" or "rests on X". "floats
  0.03 above Floor" or "sunk 0.015 into Floor" means move it by that much.
  "0.015 short of Seat above" on a leg means the leg is short. Within 0.005
  counts as touching, or within a fiftieth of an object's longest side when
  that is less, so a scene built in metres is judged as closely.
- "rests on" holds on a slope too: a box flush on a tilted board, a ball on a
  ramp. A side within 10 degrees of upright carries nothing, so what hangs on
  or leans against a wall reads "floats 1.5 above the floor, touching Wall":
  that is right when the wall is meant to hold it. How far it floats is how
  far it would fall before any of its underside met something.
- "overlap A and B, 0.1 deep" means they pass into each other by that much
  (touching is fine). They are measured on the meshes' own triangles, so a vase
  in a bowl rests on the bowl's inside and a post through a ring touches
  nothing. Two pieces of over 1.5 million triangles together are measured by
  their convex hulls instead, which fill a hollow; that is said where it
  happens (`byHull`).
- With over 50,000 pairs that overlap, or that touch, each object keeps only
  its few deepest and the text says how many aren't listed
  (`overlapsLeftOut`, `touchingLeftOut` and an object's `restsOnLeftOut` in
  the JSON). Objects in exactly the same place share one warning.
- "not drawn: only shapes Wall" marks an object that a boolean modifier cuts
  or joins with (`onlyShapes` in the JSON). It still has a place and can be
  moved. A boolean that does nothing is a warning, with why, and so is a recipe
  that can't be made, which the short reading puts first.
- "one made with the other" (`madeWith`) after an overlap: a recipe's or a
  boolean's own input, as the ground stones lie on. That is meant.
- Arrays and mirrors show as parts, with each part's size and centre: four
  legs from one object read as `4 parts`.
- To frame a shot, read `sees` (full or partial, with the screen box) and
  `misses`. This is the camera's frustum only, not what hides what.

A scene that would take over 80 lines is told in short: how large it is, what
stands in one piece, and what is worth a look, likeliest mistake first, with a
count of the rest. The short reading names the command for each thing it leaves
out; read those before the whole:

- `--tree Name` tells of an object and its children, `--collection Name` of
  what is in one, `--object Name` of that alone and in full (each repeatable).
- `--list floats` prints every line of one kind: `floats`, `sunk`, `short`,
  `pokes`, `overlaps`, `warnings`, `touches`, `objects`, `view` or
  `accepted`.
- `--all` tells everything, and `--brief` tells even a small scene in short.

What is meant to float or overlap (a picture on a wall, a cushion pressed into
a seat) can be accepted, so what is left is worth reading. It is kept with the
scene and is quiet until it changes, and then told with what it was:

    {"op": "rule", "rule": "accept", "object": "Sofa", "what": "overlaps", "note": "Cushions sink in"}

`what` is one of the first six kinds or `all`; `with` accepts it for two objects
alone; `collection` in place of `object`, or neither for the whole scene. Look
first, and accept only what you know is meant.

`--frames` sums up a whole animation in one call, or `--frames 1-48`, `1,40,90`
or `1-216/24`: where each thing that moves goes and how fast at most, when it is
below the floor or touches nothing, and in which frames which things touch or
overlap. With `--json` it has the middle, bounds and turn of each at every
frame, for a script to go through. Never call `describe` once for each frame.

`--frame N` describes an animated scene at that frame. An object "hidden by its collection" shows
again when the collection does. `--json` gives the
whole of it with stable keys, however large the scene, and the short reading as
`reading`; it is long, so prefer the text, or `--json --object`.
