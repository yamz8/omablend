# The Omablend agent benchmark

A benchmark of how well an AI agent builds and changes 3D scenes, with two
questions: does a new feature make agents faster and more accurate with
Omablend, and is an agent better off with Omablend than with Blender?
Thirty-one tasks in three tiers, each a plain request with what is judged
stated in it; one scorer that reads a finished `.omablend` or `.blend` through
the same neutral form; and a protocol for runs and what they cost
([run.md](run.md)). The second question was first put on 25 December 2026, one
run a task on the first eight graded tasks: both programs average 99
(`results/2026-12-25-blender-1.jsonl`), and Omablend with a shorter guide 100
(`results/2026-12-25-short-guide.jsonl`). So those eight don't tell the two
apart by score. Three harder ones have been added since, and all
fourteen were run three times on 2 January 2027 (below).

One run each of the three tasks added after it (`results/2026-12-25-harder-1.jsonl`), Omablend and then Blender:
`step-climber` 100 and 100 (280 and 389 s), `from-a-photo` 97.5 and 99.7 (2297 and 1191 s), `carved-bird`
100 and 100 (1295 and 661 s). They don't tell the scores apart either. For the two that go by pictures the agents
left the 3D program and wrote programs of their own to fit a scene to a picture, which Blender's does in one Python
session. In `from-a-photo` the Blender agent saw some of the other's starting values in the list of running
programs, and says that it used none.

The two that go by pictures were done once more by fresh Omablend agents on 26 December, with `match` and `blend`
(`results/2026-12-26-redo-1.jsonl`); Blender's runs are those above. `from-a-photo`: 98.4 in 431 s, where it was 2297 s.
`carved-bird`: 100 in 1204 s, where it was 1295 s: the agent opened some fifty numbers at once, had no answer after
minutes, and wrote a program of its own again. By then it had also seen a few lines of other jobs' output, among them
the names of two of its checks, which it says it didn't use. One run each: the first difference is far larger than
runs vary by, the second isn't.

`carved-bird` once more the same day, after `match` learned to fit many numbers (`results/2026-12-26-redo-2.jsonl`):
99.4 in 768 s. This agent fitted 103 numbers at once in 37 s and wrote no fitter, but did write a script that
rendered its bird from the five sides beside the drawings, as cameras had no view without perspective. The other
builder on this computer was paused meanwhile. One run, so a second or a tenth either way means nothing.

The whole comparison was run on 2 January 2027: fourteen graded tasks, three runs each in both programs, 84 runs, all
by fresh Opus 5.6 agents, none left out (`results/2027-01-02-set-3.jsonl`).

| | Omablend | Blender |
|---|---|---|
| mean score | 99.8 | 99.1 |
| runs at 100 | 38 of 42 | 35 of 42 |
| lowest score | 94.2 | 84.9 |
| median time | 67 s | 154 s |
| all 42 runs | 245 min | 342 min |
| median tokens read | 689,000 | 373,000 |

The scores don't tell the programs apart. The times do: Omablend was first in 33 of the 42 pairs, and a task took 1.5
times as long in Blender (the geometric mean over the tasks; 1.15 to 2.1 when the tasks are drawn again at random).
Mean seconds and scores of the three runs:

| Task | Omablend | Blender | Omablend first |
|---|---|---|---|
| mantel-clock | 41 s, 100 | 235 s, 100 | 3 of 3 |
| from-a-photo | 487 s, 98.8 | 1926 s, 98.2 | 3 of 3 |
| bracket | 56 s, 100 | 118 s, 100 | 3 of 3 |
| alcove | 47 s, 100 | 91 s, 100 | 3 of 3 |
| theatre | 58 s, 100 | 100 s, 100 | 3 of 3 |
| tablecloth | 1116 s, 100 | 1863 s, 100 | 2 of 3 |
| spiral-stair | 53 s, 100 | 80 s, 100 | 2 of 3 |
| weathered-post | 200 s, 100 | 251 s, 100 | 3 of 3 |
| crank | 37 s, 100 | 46 s, 95 | 3 of 3 |
| furry-ball | 204 s, 100 | 253 s, 97.8 | 2 of 3 |
| library | 57 s, 100 | 64 s, 100 | 3 of 3 |
| stacker | 71 s, 100 | 65 s, 100 | 1 of 3 |
| carved-bird | 1787 s, 100 | 1436 s, 100 | 1 of 3 |
| step-climber | 681 s, 98.1 | 320 s, 96.3 | 1 of 3 |

What to know when reading them:

- Blender is ahead in `carved-bird` and, by little, in `stacker`. In `step-climber` one Omablend run took 1426 s and the
  other two about 300, as Blender's did.
- Much of the time is waiting for the computer, and Blender's agents often chose Cycles for a picture to look at, which
  is slow here. That was their own choice, and a quicker one was open to them.
- The `tablecloth` scores are the agents' more than the programs': all three Omablend agents mended or replaced what
  `drape` gave them with code of their own, and two of Blender's three did without its cloth. One `carved-bird` of
  Omablend's was likewise finished by a program its agent wrote.
- Omablend's agents read about twice the tokens, most of it the same text read again at each step.
- The first six runs were alone on the computer; after that the two programs did the same task at the same time, so the
  times are longer than they would be alone, in both. Some agents listed the names of the files in the folder above
  theirs, and some took the work for a test.
- The tasks and the scorer were written by Omablend's makers, and the agents were given Omablend's guide.

```
bench/
  tasks/<id>/task.md            what the agent is asked, word for word
  tasks/<id>/checks.json        how the result is judged, and the task's tier
  tasks/<id>/reference.omablend a correct answer
  tasks/<id>/start.omablend     the scene a task starts from, when it has one
  tasks/<id>/start.blend        the same scene for a Blender agent
  tasks/<id>/measure.py         a graded task's own checks
  tasks/<id>/*.png              the pictures a task shows ("pictures" in checks.json), copied into the run's folder
  neutral.py                    either program's scene as the neutral form everything is judged by
  arms/                         the two exporters that write it, one for each program
  grading.py                    what the graded tasks' checks are written with
  score.py                      scores a scene against a task
  geometry.py                   inside and outside of an exported mesh, for the shape checks
  prompt.py                     sets up a run's folder and prints its prompt
  plan.py                       lays out a whole comparison: folders, prompts, order
  transcript.py                 a run's time, tokens, tool calls and failures, from its transcript
  record.py                     scores a finished run and appends it to results/
  summarise.py                  tables of results per surface, tier and task
  results/<date>-<label>.jsonl  one line per run
  tools/make_references.py      writes the easy tasks' references and test scenes
  tools/make_hard.py            writes the hard tasks' start scenes, references, checks and test scenes
  tools/make_graded.py          writes the graded tasks' checks, start scenes, references and wrong answers
  tools/climber.py, carving.py, photo.py  the step-climber, the carved bird and the table in the photograph
  tools/draw.py                 draws the tasks' pictures, with neither program
  tools/solid.py                meshes from functions of a point, for forms no primitive gives
  tools/model.py, to_blend.py   one scene written as an .omablend or a .blend
  tools/standin_describe.py     describe's output from check and export
  tests/                        the scorer's own tests, fixtures and scenes
```

## The tasks

The **easy** tier is the first ten: each gives exact sizes and places for a
handful of parts, which is arithmetic. In the first comparison every run
scored 100 in under a minute on both surfaces, so they show only speed. The
**hard** tier asks an agent to perceive a scene, change something large
without breaking the rest, or make a shape no primitive gives.

| id | tier | asks for | hard because |
|---|---|---|---|
| `table` | easy | a 2.4 × 1.4 top at height 1 on four inset legs | the easy one: four placements and a stack |
| `table-chair` | easy | the table and a chair with a back beside it, facing it | two objects of parts, a facing |
| `dining-set` | easy | the table and four chairs, one per side, all facing it | 25 parts, chairs turned four ways |
| `bookshelf` | easy | two sides and five evenly spaced shelves, any facing | even spacing, parts held at the sides |
| `staircase` | easy | ten solid steps, 0.18 rise, 0.28 run | ten heights and depths to get exactly right |
| `snowman` | easy | three stacked balls and a top hat | spheres resting on spheres |
| `house` | easy | walls, a pitched roof to a 4.0 ridge, a door | a non-box roof, a door on one face |
| `product-shot` | easy | a ball on a floor, three lights, a camera framing it | aiming a camera and judging the framing |
| `bouncing-ball` | easy | a ball that touches the floor at frames 12 and 36 | keys, timing and a steady speed |
| `turntable` | easy | the camera circles an object once over frames 0–96 | animating a camera that keeps aiming |
| `room-repair` | hard | find and fix what is wrong in a furnished room of 114 objects, changing nothing else | five planted mistakes of five kinds (a chair floating, a vase sunk, a footstool pushed into the sofa, a plant there twice, a lamp shining at the ceiling), and the task doesn't say which or how many; hung pictures and shelves held at their sides are right and must be left |
| `move-table` | hard | move a small table with what stands on it to a given spot and turn it a quarter turn, nothing else; the scene's objects are only numbered | finding the table without names, what stands on it (a tray, a teapot on the tray, cups on saucers on the tray, a vase beside the tray) and what only stands beside it (a basket with a magazine on it), and turning the whole group about the table's middle |
| `chairs-taller` | hard | make the five chairs at a café's round table 10% taller, as they stand | 111 objects; chairs turned at 72° steps, legs as one arrayed object; scaling from the floor, not each part's middle |
| `cart-delay` | hard | make an animated cart, and what moves with it, set off 12 frames later | parented wheels and pole carried by the cart, a flag keyed under the cart, a crate keyed on its own; five other animated things keep their timing |
| `mug` | hard | a hollow mug with a solid bottom and a handle you can put a finger through | a lathe and a swept handle, or many pieces; judged by inside and outside, not boxes |
| `archway` | hard | a 0.4-thick wall with a round-arched doorway through it | a concave outline; no primitive cuts a hole |
| `gear` | hard | a gear with 12 teeth and an axle hole | a ring with teeth; judged round its circumference |

**What the pilot showed.** Each hard task was run once on the baseline
surface by a fresh Opus agent (`results/2026-12-16-pilot-hard.jsonl`): all
seven scored 100, in 31 to 83 s and 4 to 10 tool calls. An agent that may run
Python writes a short script that reads the scene's JSON or generates the
mesh, and the arithmetic is then exact. So "hard" here means hard by design
(perception, scale, shape), not hard for today's best model: these tasks
separate surfaces by time, tool calls and tokens, and will separate them by
score only for weaker models or harder versions (see run.md).

The **graded** tier is for comparing: its checks give part of their points for
being nearly right, so a good answer and a perfect one score apart, and none of
them knows anything of either program.

| id | asks for | where points are lost |
|---|---|---|
| `spiral-stair` | 16 treads, balusters, a helical rail, a landing | every part follows from the one before; the rail must be right between the balusters too |
| `bracket` | one machined solid: boss, bore, counterbored bolt circle, ribs, slots, groove | Booleans and arrays that leave one closed solid; judged a hair either side of every surface, and by volume |
| `mantel-clock` | a clock at 10:08:37, six looks | the hour and minute hands stand between marks; brass, clear glass and plain colours; hands in layers |
| `crank` | a crank, a rigid rod, a piston that pushes a block | right at all 97 frames, not only at keys; contact begins and ends between round frames |
| `stacker` | a gripper piles up three cubes | the motion is free, but every frame must keep the rules: held, touching, nothing inside anything |
| `library` | four changes in a room of 443 numbered objects | finding things by place and colour, look-alikes that must stay, everything else untouched |
| `theatre` | 14 curved rows, 326 seats, tiers, an aisle, a camera | hundreds of turned parts, a rule for which places stay empty |
| `alcove` | a bookcase for a client whose note is wrong three times | the alcove isn't as wide as told, the spacing told doesn't add up, and "nothing stands on" the radiator is untrue |
| `carved-bird` | a carved bird rebuilt from five pictures and one measure | the form is only in the pictures: a turned head, one open wing, a bent leg; judged by shared space, outlines from pictured and other sides, and the surface |
| `step-climber` | a four-legged animal in one skin that walks up three steps | feet that stand still, legs that keep their length, a skin that isn't pinched and motion without jumps, at each of 192 frames; each depends on the others |
| `from-a-photo` | a room's camera, sun and the nine things on its table, from one photograph | the camera must be found first, places and sizes follow from it, and the hidden sides must be judged |
| `tablecloth` | a square cloth at rest over a round table | no one shape is right: the cloth has to keep its size, lie on the top, hang in folds with its corners lowest, and go into nothing |
| `weathered-post` | moss, stains, a painted band and worn edges on one block | nothing but colour: each thing has its share, bounds and borders; read off the four sides through Blender, whatever made them and whatever the light |
| `furry-ball` | fur on the upper half of a ball, combed one way | judged strand by strand: rooted on the surface and only where asked, evenly, its length, its way, and not into the ball |

`carved-bird`, `step-climber` and `from-a-photo` are meant to be harder: they need looking, or a long chain in
which each step rests on the one before. `from-a-photo` is there because
setting a scene to match a photograph is everyday work in 3D (a product put in
a real room, a set rebuilt) and no other task asks for reading perspective. The
author's own attempts are the only runs so far: 89 on the bird, 95.1 on the
photograph and 93.9 on the climber, that one with 8,628 points where the task
now allows 5,000. An author knows more than an agent would.

A graded prompt, whichever the task and the arm, ends by asking for `notes.txt`
if something can't be done as written. Only `alcove` judges it.

Each task says what is judged, and nothing about how to build it. A task with
a start scene names the file the agent finds in its working folder and saves
over.

## One scorer for both arms

`neutral.py` turns either file into the same thing: every visible object's
evaluated mesh, where it is at each frame a check needs, the material of each
face as a few numbers, the lights and the camera, Y up. After that no code
knows which program made the scene. `arms/blender_export.py` runs inside
Blender on the finished file; `arms/omablend_export.py` puts together
`omablend`'s `export` (meshes) and `describe` (poses), and refuses with an
error if the two disagree. Both arms' axes are their own: a task's text is
written once, with `[[y = 0|z = 0]]` for what each agent reads and
`<<x, y, z>>` for a point, and Blender's (x, y, z) is read as (x, z, -y).

Tested (`tests/test_arms.py`): the graded references and 54 deliberately wrong
answers, written for both programs, score the same check by check and lose what
they should; the bracket and the crank made by hand in each program's own way
(live Booleans, arrays, constraints, drivers, formulas) score 100; a Blender
file of everything the exporter must see through; the two start files of every
task hold the same scene; the first seventeen references score 100 as `.blend`.

**What could still favour one arm:**

- *Omablend*: its agent is handed a guide written for agents, the Blender agent
  none. That is how each would be met today, but it is not the same help.
- *Omablend*: the tasks were thought up by people and agents who work on it,
  and the start scenes were made as `.omablend` files and converted. They hold
  only plain meshes, parents, keys and simple materials, one object and one
  material a thing, which is Omablend's way more than a Blender artist's.
- *Omablend*: colours are asked for as sRGB hex, which it takes as they are. In
  Blender they must be made linear first. A forgotten conversion is a real
  mistake that shows in the picture, but only one arm can make it.
- *Blender*: models have read years of Blender scripts and nothing of Omablend.
  Again as it is today; part of what is measured is this, not the program.
- *Omablend*: its guide has a page on characters, with a whole walking figure
  and how to keep a foot planted. That helps with `step-climber`, and the
  Blender agent gets nothing like it.
- *Blender*: its Python comes with numpy and can read a picture's pixels, so an
  agent can fit a camera or a form to `from-a-photo` and `carved-bird` by
  calculation inside the program. An Omablend agent has only the Python there is.
- *Blender*: most sizes are given as numbers, which suits a script. Only
  `carved-bird` and `from-a-photo` ask for looking instead.
- *Either*: only what a render shows counts. A `.blend` is read at its render
  settings; what Blender hides from the viewport but renders is there. An
  Omablend shape that changes over time by a formula is posed frame by frame.
- *Either*: a colour that comes from an image or a node graph can't be read as
  one colour and earns nothing. The tasks ask for plain colours.
- *Neither covers* rendering, lighting, materials beyond those few numbers,
  simulation, or how a person would like working in the file afterwards.

## How a scene is judged

This is the vocabulary of the first seventeen tasks. A graded check is instead a
function in the task's `measure.py` that returns a credit from 0 to 1: whole
within a small tolerance, none from a stated error on, and in between by how
many times too large the error is (`grading.near`). A check marked `multiplies`
is a factor on the whole score, as `unchanged` is.

Every check is a geometric fact about the scene's **parts**: the separate
connected pieces of every visible object's evaluated mesh, as `describe`'s
`objects[].parts` gives them, flattened across the scene. Names, object
counts, object kinds and pixels are never used to decide what is what, so a
table made of four leg objects and one made of a leg with two array
modifiers read the same: four parts 0.1 × 0.92 × 0.1. Lights and the camera
are read from `lights` and `camera`, the frame range from `animation`.

Each check has a weight and a sentence (`says`); the score is the weight of
the checks passed over the weight of all of them, 0 to 100. A check passes or
fails whole. `score.py` prints every check with what it measured:

```
  FAIL [3] The legs' centres are the corners of a 2.2 x 1.2 rectangle about the origin, half way up the legs.
         1 of 4 expected centres have no part within 0.03: nothing at (1.1, 0.46, 0.6); parts there: (1.1, 0.46, -0.6); ...
```

### checks.json

```json
{
  "task": "table",
  "tolerance": 0.02,
  "render": {"width": 1920, "height": 1080},
  "selectors": {"legs": {"size": [0.1, 0.92, 0.1]}, "top": {"size": [2.4, 0.08, 1.4]}},
  "checks": [
    {"id": "legs-place", "type": "points", "select": "legs", "tol": 0.03, "weight": 3,
     "points": [[1.1, 0.46, 0.6], [1.1, 0.46, -0.6], [-1.1, 0.46, 0.6], [-1.1, 0.46, -0.6]],
     "says": "The legs' centres are the corners of a 2.2 x 1.2 rectangle about the origin."}
  ]
}
```

`tolerance` is the default for every distance (scene units); `render` is the
picture size camera checks assume when describe doesn't give one. `tier` is
`easy` or `hard`, for summarise.py. `start: {"file": "start.omablend", "as":
"room.omablend"}` gives a task a scene to start from: prompt.py copies it into
the run's folder under the `as` name, which the task text states.

**Selectors** pick parts. A check's `select` is a selector's name or a
selector written in place. Every condition given must hold; `tol` overrides
the task's tolerance for the selector; `null` in a vector means "any".

| key | a part matches when |
|---|---|
| `size: [x,y,z]` | its size is that, each axis within tol |
| `swapXZ: true` | (with `size`) X and Z may be either way round: a quarter turn about Y |
| `sizeAtLeast`, `sizeAtMost` | each given axis is at least / at most that |
| `min`, `max`, `center` | that corner or centre is there, within tol |
| `centerWithin: {min, max}` | its centre is inside that box |
| `contains: [x,y,z]` | its box contains the point |
| `shape: "round"` / `"not_box"` | it is a ball-like shape / anything but a plain box (see the holes below) |
| `anyOf: [sel, ...]` | it matches any of these selectors |
| `excluding: [sel, ...]` | it matches none of these |

**Checks.** Each has `id`, `type`, `weight`, `says`, and may have `frame: n`
or `frames: [..]` / `{"from", "to", "step"}` (it must pass at every one; no
frame means describe with no `--frame`, the scene's first), and `needs:
[selector, ...]` (it fails, "not judged", unless each of those selectors
matches something, so a check that something is absent can't pass on an empty
scene), and `after: [check id, ...]` (it fails, "not judged", unless those
checks passed, so "nothing else is there" can't pass on a scene with nothing
in it).

| type | passes when |
|---|---|
| `count` | the selection has `equals` / `atLeast` / `atMost` parts |
| `points` | each of `points` (centres; `null` = any) is matched by a distinct selected part within `tol`. `rotateY: "quarter"`, `"half"` or `"free"` lets the whole layout turn about the vertical through `about: [x, z]`; `sets: [{select, points}, ...]` matches several selections that must turn together |
| `range` | `field` (`min.y`, `center.x`, `size.z`, ...) of `each` part, the `lowest`, the `highest`, or the `union` box is `equals` (± tol), `atLeast`, `atMost` |
| `rests_on` | each selected part's bottom is on `on`'s top (within tol, footprints overlapping) on at least `atLeast` of them, or `all` of them; `on: "floor"` means its bottom is at y = 0 |
| `grounded` | nothing floats: every part reaches the floor through boxes it touches or goes into |
| `no_overlap` | no two selected parts (or a part of `select` and one of `with`) go into each other deeper than `maxDepth` (0.01) |
| `evenly_spaced` | the selected parts' centres along `axis` are evenly spaced (within tol), `spacing` apart if given |
| `symmetric` | every selected part has a mirror image about the plane `axis` = `about` |
| `filled` | every sampled point of each of `regions` (boxes) is inside some part |
| `empty` | no part (of `select`, else any) goes into any of `regions` deeper than tol |
| `colors_differ` | each selected part's object colour differs from each of `from`'s |
| `lights` | at least `atLeast` visible lights with strength above 0, above `minY`, and `minApart` from each other |
| `camera_sees` | the active camera sees every selected part whole (box corners, or for a round part points on the ball in its box), and together they fill between `minFill` and `maxFill` of the picture (the larger of their share of its height and of its width) |
| `orbit` | sampled at `frames`, the camera goes `sweep` degrees round `about` one way, keeping its distance within `maxDistanceChange` (a fraction) and height within `maxHeightChange`, its angle within `evenWithin` degrees of a steady turn, and ends within `closes` of where it began |
| `animation` | the scene's range and speed are `first`, `last`, `fps` |

The camera checks compute the view themselves from `camera.position`,
`rotation` (degrees about Z, then X, then Y, as Qt Quick 3D turns a node) and
`fieldOfView` (vertical), with the aspect from describe's `render` or the
task's, and the near plane at 0.05 as the render has it. The per-object
`inCameraView`, `onFloor`, `restsOn` and `relations` that describe gives are
not used: they are per object, and the scorer must not care how parts are
grouped into objects.

### Against the start scene

A task with a `start` is judged on what became of the start's objects. Its
checks name start objects by their place in `bench/tasks/<id>/start.omablend`
(the repository's copy, never the run's), as `subject: [index, ...]`, and find
them in the result by the shape and place of their parts alone, so renaming,
reordering, regrouping or reparenting objects changes nothing. Parts match
when their centres and sizes are within 0.01.

| type | passes when |
|---|---|
| `moved` | the subject's parts are all in the result, moved together by an offset within `offset: {"x": [lo, hi], "y": .., "z": ..}` (default no move), each part's height first scaled from the floor by `scaleY` if given, and the whole turned about the upright through `pivot: [x, z]` by each angle in `turnY` (degrees, quarter turns; default `[0]`) before the offset; and then, as asked: `onFloor` (its lowest point at y = 0), `restsOn` (its bottom on the top of something under it), `clear` (nothing goes into it deeper than 0.01), `once` (no second copy of it there). Any offset that fits is tried, so a fix the task allows in several ways passes each way |
| `shifted` | sampled at `frames`, the subject at frame f is where the start has it at f − `shift` (at the first frame before that) |
| `light_aims` | the start's `light`, within `maxMove` (0.3) of where it was, now points down and reaches the floor inside `floor: {min: [x, z], max: [x, z]}` |
| `unchanged` | not a pass or fail but a factor that **multiplies** the score: every start object no check names, every light and the camera, is found in the result as it was (at each of `frames`), and nothing was added. A thing moved, changed or gone, or one added, counts once (a moved thing is both, counted once); the factor is 1 − `penalty` (3) × that count ÷ the number of things judged, at least 0 |

The subject checks run first and claim the result's parts they find, so
`unchanged` judges the rest; a subject left as it was is judged by its own
check and is not counted again as something added. An untouched start scores
0 on every hard task (no subject check passes), and an empty scene 0.

### Shapes

The shape tasks are judged on the solid the scene's visible meshes make
together: `score.py` exports the scene to OBJ, and `geometry.py` splits each
object into its connected pieces (welding vertices on the same spot, so a
seam written twice still joins), keeps the closed ones, ear-clips their faces
into triangles as the app does, and says whether a point is inside any piece,
by the parity of ray crossings along X, Y and Z, two of three deciding. A
shape built from overlapping pieces reads as their union; an open piece (a
floor plane, a surface with a gap) has no inside and is left out, which the
messages say.

| type | passes when |
|---|---|
| `inside` | every point of `samples` is inside the solid (`expect: "solid"`) or not (`"empty"`); a sampler may give its own `expect`. Samplers: `{"box": [lo, hi], "n": [nx, ny, nz]}` a grid; `{"ring": [x, z], "r": [..], "y": [..], "angles": n}` round a vertical axis; `{"arc": [x, y], "r": [..], "angles": [from, to, n], "z": [..]}` round a centre in the X-Y plane; `{"points": [..]}`. Each may skip `except: [[lo, hi], ..]` boxes, and `exceptHandle: {halfWidth, reach, y}` the slab where the mug's handle may be |
| `teeth` | round the circle of radius `r` about `center` at each of `y`, the solid comes in exactly `count` (or `atLeast`) separate runs; with `spacingWithin`, their middles are that many degrees of an even spacing, and with `width: [lo, hi]` each run is that many degrees wide |
| `handle` | the most solid outside the body (`rBody`, between heights `y`, within `reach`) is taken as the handle, whatever its direction; in the upright plane through the axis and it, an empty hole is ringed by solid at least `minHole: [wide, tall]`, and a straight line square to that plane through the hole's middle meets nothing for 0.3 either side |

Samples keep 0.01 to 0.04 inside the stated surfaces, so a curve made of
straight pieces or small steps within the task's tolerance passes, and stay
above y = 0.02, so a floor of any kind is never judged.

## Running it

```sh
# Score a scene of either program (OMABLEND and BLENDER name other binaries than build/omablend and blender):
python3 bench/score.py table ~/scenes/table.omablend [--omablend build/omablend] [--json]
python3 bench/score.py crank ~/scenes/crank.blend [--blender blender]

# As results before 2026-12-25 were scored, straight from describe:
python3 bench/score.py table ~/scenes/table.omablend --through-describe

# From saved describe output: a file, or a folder of frame-<n>.json (+ default.json):
python3 bench/score.py bouncing-ball scene.omablend --describe-json saved/

# Until describe is built: read the scene through the stand-in.
python3 bench/score.py table scene.omablend --standin

# Every reference; each should score 100:
python3 bench/score.py --all-references              # through describe
python3 bench/score.py --all-references --standin    # through the stand-in

# The scorer's own tests (also run by bin/test as bench_tests):
python3 -m unittest discover -s bench/tests
# With the hard scenes scored too, over a minute: after a change to the scorer, describe or export.
BENCH_FULL=1 python3 -m unittest discover -s bench/tests
```

`score.py` exits 0 whatever the score. A scene that can't be read (no file,
describe fails, saved output missing or not JSON) scores 0, says why, and
exits 1, as do a task that doesn't exist and a wrong command line.

The stand-in (`tools/standin_describe.py`) builds the part of describe's
output the scorer reads from `omablend check` and `omablend export` to OBJ,
posing animated objects itself (constant, linear and smooth as
`src/animation.cpp` eases). It does not carry children with an animated
parent, and refuses such a scene. Once describe is built, scoring the
references both ways and comparing is a good test of each.

`tests/make_fixtures.py` rebuilds `tests/fixtures/` (describe-shaped JSON)
from `tests/scenes/` through the stand-in; the tests read only the JSON. The
hard tasks need the real describe (their start scenes are read through it,
the cart has children of an animated parent) and export, so
`tests/test_hard.py` scores `tests/scenes/hard/` through the binary.
`tools/make_hard.py` writes those scenes, the hard tasks' start and reference
scenes and their checks.json, from fixed seeds; run it after changing any.
With saved describe output, a shape check reads `<file>.obj` beside the JSON
(or `scene.obj` in a folder of frames), and the start scene is read through
the binary.

## Known holes

The first seventeen tasks judge parts as axis-aligned boxes, so:

- A ball and a box of the same size differ only by volume, which the neutral
  form gives for closed pieces. Read with `--through-describe`, `shape` falls
  back on how the object was made.
- The house's roof: a flat-topped block up to the ridge loses only the
  `pitched` check (3 of 19).
- A turned part's box is larger than the part, so only quarter turns can be
  allowed where a size is checked (`swapXZ`, `rotateY: "quarter"`).
- A single mesh in one piece is one box: a staircase modelled as one
  extruded profile fills its box and fails the "nothing above each tread"
  check, though it looks right. Steps as separate blocks, or as stacked or
  arrayed slabs, score 100.
- Extra things outside the subject's outline are never judged: a table task
  answered with a table and four chairs scores 100 for the table.
- A leg running up through the top to 1.0 looks the same as one stopping
  under it, but is the wrong size, so it fails; the tasks say "up to the
  underside", so the sloppier scene loses points on purpose.
- The bouncing ball's motion is judged at the key moments and its height at
  sampled frames, not by whether it eases like a real bounce: one falling
  with a smooth ease (slowing into the floor) scores 100.
- `filled` and `empty` test boxes, so a plain block 1.0 × 1.8 × 2.8 scores
  about 64 on `staircase` (it fails only "nothing above each tread"), and a
  plain box 4 × 4 × 3 about 47 on `house`. A hipped or pyramid roof passes
  `ridge` as long as something reaches 4.0 along the middle.
- A doorway cut through a hollow front wall, leaving wall pieces either side,
  fails `walls` unless the door fills the gap.
- Nothing judges occlusion (the camera checks are about the frustum only) or
  whether the lights reach the subject.
- `symmetric` and `rotateY: "free"` are implemented but no task uses them
  and no test covers them yet.
- The camera checks treat round parts as the ball inscribed in their box and
  all else as the whole box, so a tightly framed non-round shape can read as
  cut off by its box's corners.

The hard tasks' holes:

- `unchanged` counts things, not how far they moved: a chair nudged 0.02 and
  one thrown across the room cost the same, and a light and a 6-part chair
  count one each. Matching is by part boxes, so recolouring, a change of
  material, or a turn that keeps a part's box (a cylinder about its own axis)
  is not seen.
- A part the agent splits or merges (one array object rebuilt as four
  objects) still matches, as parts; an object rebuilt with a different mesh
  of the same box matches too.
- `room-repair` accepts any fix of each mistake within its allowed moves; a
  footstool moved 0.6 away, or a lamp aimed at a far corner, passes. Its
  footstool may be fixed by moving the sofa instead, which `footstool` then
  fails (the stool hasn't moved) though the room is right.
- A subject part moved to the wrong place is counted twice: its own check
  fails, and `unchanged` counts it as added (`move-table-not-turned` scores
  30.6, not 37.5).
- In `move-table` only the tray shows the quarter turn: the round table,
  teapot, cups and vase look the same turned, so `turnY` is judged mostly on
  one part. `turnY` accepts quarter turns only.
- `shifted` samples every third frame, so a two-frame glitch between samples
  is not seen.
- The shape checks sample points: a thin wrong feature between samples (a
  pin through the mug's cavity, a sliver in the doorway) can slip through.
  The handle is found as the direction with the most solid outside the body,
  so a second lump elsewhere is judged by `nothing-else`, not `handle`.
- Faces are taken as the app triangulates them; a mesh whose faces cross
  each other, or pieces that are not closed, read as the parity says, which
  may not be what a render shows.

The graded tasks' holes:

- Round parts may fall 6% short in volume, so a bar of 12 sides passes for a
  round one.
- `stacker` judges the motion only at whole frames, and scales what its rules
  earn by how many cubes arrive, so one box piled perfectly earns a third.
- A thing more than its check's reach from where it belongs (0.03 to 0.3) earns
  nothing however right it is otherwise: a spiral stair climbing the wrong way
  loses the treads, balusters and rail together.
- `alcove` looks for the true width, the true spacing and the vase in
  `notes.txt` by number or word (the vase in English). A note that says it all
  in other words loses 3 of 18 points.
- Each reference is made by the same author as its checks. The answers made by
  hand and by agents are the check on that, and there are few of them.
- In Blender, `hide_viewport` keyed over time is not followed; hiding by
  `hide_render` is.
- `step-climber` tests a leg going into the ground at its points and the middles
  of its faces only, and doesn't ask whether the trunk goes into itself. It
  judges rules, not beauty: a stiff walk that keeps them scores 100. A skin of
  many more than 5,000 points can't be read and earns nothing; the task says so.
- `carved-bird` measures from the answer's surface to the bird's, not back, so a
  part left out shows only in the shared space and the outlines.
- In `from-a-photo` space is compared in a box round each thing, so a thin wall a
  little out of place (the mug, the bowl) loses more than a block as far off.
  A camera and a sun that are right earn 27 of 100 with the table left empty.
