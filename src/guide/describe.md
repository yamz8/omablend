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
- A mesh reads "closed, volume 0.53" (`closed`, `volume` in the JSON), in cubic units,
  less its hollows and with pieces that overlap counted twice; or "open, 12 loose
  edges" (`looseEdges`): those with no face on the other side. One that is closed and
  has its faces wound the wrong way is warned of as inside out (`insideOut`, how many
  of its pieces), and gives a boolean its inside for its outside.
- To frame a shot, read `sees` (full or partial, with the screen box; of more than
  six, those all in the picture are told together, and `--list view` has each) and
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
overlap; what of that is wrong, `--motion` below says. With `--json` it has the middle, bounds and turn of each at every
frame, for a script to go through. Never call `describe` once for each frame.

## What looks wrong in an animation: `--motion`

`omablend describe scene.omablend --motion` looks at every frame of the scene's
range, or of `--frames 1-48`, and says what an animator would see wrong, the
worst first, then what stands on what, what moves and what the lens does. Run it after animating,
mend what it says, and run it again:

    1. slides  Foot.L [4] of Walker [0] on Floor [10], in 1-14: slides 0.074 while it stands there (by 0 0 0.074), most at 11, at 0.18 0.0036 0.589
         it goes where Step.L goes: give that the same place at both ends of the stand

In it are the bone, the frames, how much in scene units, the frame where it is
worst, the place there, and often what would mend it. The kinds:

- `slides`: a foot, or a leg made of solid parts, goes over what it stands on
  while it stands, the first and last two frames left out, as it then lands or
  leaves. On something that moves, it is to go along with that. A wheel
  that turns too much or too little for its way slides as well; rolling doesn't.
  So does what stands still while the thing it stands on moves on under it.
- `jumps`: a place, a turn or a size is another from one frame to the next, or
  is off for one frame and back. A jump made by a key with the ease `constant`,
  and what is shown or hidden, is a cut and no fault; cuts are listed at the end.
- `jerks`: a row of `smooth` keys that stops at each on the way (use `through`),
  a sharp turn at a `linear` key where nothing is hit, trembling, or a limb too
  short to `reach` its target, which goes straight and snaps back.
- `into`: two things are in each other by more than where the range begins, or
  one is below the floor, or two parts of one body are in each other. How far to
  move which is a way to part them at that frame; look at the frames round it.
- `hovers`: for a third of a second or more it keeps the same small height
  over what it should stand on. What falls or flies is no fault.
- `bends`: a joint loses near half its volume or more, or skin is stretched to
  over 2.5 times its length.
- `focus`: what a camera aims at, or has in its middle, is blurred for over half a
  second and the focus hasn't gone to something else that is seen. A zoom or a
  focus that is another from one frame to the next is under `jumps`. `Lens` says
  how each camera's `fov`, `focus` and `blur` go. Only while it is looked through.
- `loops`: the end isn't where the beginning is. It is told unasked only where
  nearly all else comes back; `--loop` asks it of everything, and that the speed
  is the same too. A character that walks on may end elsewhere, as a whole.

"Nothing looks wrong" is about these alone: whether it is a good walk, only
`render` or `look --frame N` shows. `Moves` says when each thing goes, from where
to where, and how fast at most: compare it with what you meant. `--object Foot.L`
(repeatable) or `--collection` tells of those only, and is quicker. `--json` has
all of it: `faults`, `accepted`, `contacts` (also what only brushes by), `moves`, `cuts`.

Up to 2000 frames go in one call, which takes no more than about half a minute.
In a crowded or long scene that isn't enough for all of it: then every so many
frames are looked at, or only the pairs that overlap most, and a `note:` at the
top says what was left out. What slides isn't told with more than 3 frames from
one to the next. Ask again with fewer `--frames`, or with `--object` or
`--collection` for those that matter.

What is meant is accepted as above, with one of these kinds as `what`, or
`motion` for all of them. It is measured over the scene's own range, and told of
again when it gets worse by a tenth:

    {"op": "rule", "rule": "accept", "object": "Walker", "what": "slides", "note": "He skates"}

`--frame N` describes an animated scene at that frame. An object "hidden by its collection" shows
again when the collection does. `--json` gives the
whole of it with stable keys, however large the scene, and the short reading as
`reading`; it is long, so prefer the text, or `--json --object`.

## How high the ground is: `--at`

    omablend describe scene.omablend --at 1.5,-2 --at 3,0 --object Hill
    omablend describe scene.omablend --at places.json --frame 12 --json

gives the height at each place X,Z, how steep it is there and whose surface it
is; `--json` the `normal` too, pointing up, and `null` for the height where there
is nothing. It is the highest surface seen from above, as drawn at the frame, of
everything visible or of the `--object`, `--tree` or `--collection` named: name
the ground, or a place under a tree gives the top of its crown. A file (or `-`
for standard input) holds `[[x, z], ...]` or a place a line, and thousands take
no longer than one. To stand things there `onSurface` does it by itself
(`omablend guide operations`), and `ground` has a walk go over it
(`omablend guide characters`).
