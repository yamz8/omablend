# The Omablend agent benchmark

A small benchmark of how well an AI agent builds 3D scenes with Omablend, so a
new feature can be judged by whether agents get faster and more accurate with
it. Ten tasks, each a plain request with the numbers needed to judge it; a
scorer that reads the finished scene through `omablend describe --json` and
checks geometric facts; and a protocol for runs and their results
([run.md](run.md)).

```
bench/
  tasks/<id>/task.md            what the agent is asked, word for word
  tasks/<id>/checks.json        how the result is judged
  tasks/<id>/reference.omablend a correct answer, written by hand
  score.py                      scores a scene against a task
  prompt.py                     sets up a run's folder and prints its prompt
  record.py                     scores a finished run and appends it to results/
  summarise.py                  tables of results per surface and per task
  results/<date>-<label>.jsonl  one line per run
  tools/standin_describe.py     describe's output from today's check and export
  tests/                        the scorer's own tests, fixtures and scenes
```

## The tasks

| id | asks for | hard because |
|---|---|---|
| `table` | a 2.4 × 1.4 top at height 1 on four inset legs | the easy one: four placements and a stack |
| `table-chair` | the table and a chair with a back beside it, facing it | two objects of parts, a facing |
| `dining-set` | the table and four chairs, one per side, all facing it | 25 parts, chairs turned four ways |
| `bookshelf` | two sides and five evenly spaced shelves, any facing | even spacing, parts held at the sides |
| `staircase` | ten solid steps, 0.18 rise, 0.28 run | ten heights and depths to get exactly right |
| `snowman` | three stacked balls and a top hat | spheres resting on spheres |
| `house` | walls, a pitched roof to a 4.0 ridge, a door | a non-box roof, a door on one face |
| `product-shot` | a ball on a floor, three lights, a camera framing it | aiming a camera and judging the framing |
| `bouncing-ball` | a ball that touches the floor at frames 12 and 36 | keys, timing and a steady speed |
| `turntable` | the camera circles an object once over frames 0–96 | animating a camera that keeps aiming |

Each task says where to save the scene and nothing about how to build it.

## How a scene is judged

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
picture size camera checks assume when describe doesn't give one.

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
scene).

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

## Running it

```sh
# Score a scene (runs `omablend describe --json` once per frame its checks need):
python3 bench/score.py table ~/scenes/table.omablend [--omablend build/omablend] [--json]

# From saved describe output: a file, or a folder of frame-<n>.json (+ default.json):
python3 bench/score.py bouncing-ball scene.omablend --describe-json saved/

# Until describe is built: read the scene through the stand-in.
python3 bench/score.py table scene.omablend --standin

# Every reference; each should score 100:
python3 bench/score.py --all-references              # through describe
python3 bench/score.py --all-references --standin    # through the stand-in

# The scorer's own tests (also run by bin/test as bench_tests):
python3 -m unittest discover -s bench/tests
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
from `tests/scenes/` through the stand-in; the tests read only the JSON.

## Known holes

Parts are axis-aligned boxes, which is all describe promises about shape, so:

- A ball and a box of the same size read the same. `shape: "round"` and
  `"not_box"` fall back on how the object was made (a sphere, a mesh, or a
  subdivision modifier; a cube turned off the axes or with other than eight
  corners a copy). An edited cube that keeps eight corners passes as a box; a
  hand-made mesh passes as round. A per-part volume in describe would settle
  it (the scorer uses `parts[].volume` when it is there).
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
