# Characters: bones, skins and poses

A `bone` is an object like any other, with a `length` in place of a mesh. It
goes from its `position` along its own Y axis, is moved, parented, keyed and
named as any object, and is never rendered. A `skin` modifier has one mesh
follow bones: where a bone turns, the points it holds go with it, and those
between two bones go part of the way with each. **How the scene stands at
rest is how the mesh was made around the bones**, so moving a bone without a
key only puts it elsewhere in the mesh; `pose` it to bend the mesh.

This is a whole character, a body on two legs that walks a cycle of 24 frames:

```json
[{"op": "add", "kind": "mesh", "name": "Walker", "color": "#d98a5b", "mesh": {
   "vertices": [
     [0, 0.8, -0.16], [0.08, 0.8, -0.16], [0.08, 0.8, 0.14], [0, 0.8, 0.14], [0.08, 1.0, 0.14],
     [0, 1.0, 0.14], [0, 1.0, -0.16], [0.08, 1.0, -0.16], [0, 1.35, -0.16], [0, 1.35, 0.14],
     [0.08, 1.35, 0.14], [0.08, 1.35, -0.16], [0.28, 0, -0.16], [0.28, 0.12, -0.16], [0.28, 0.12, 0.14],
     [0.28, 0, 0.14], [0.08, 0, -0.16], [0.08, 0, 0.14], [0.08, 0.12, 0.14], [0.08, 0.12, -0.16],
     [0.28, 0.12, 0.34], [0.28, 0, 0.34], [0.08, 0, 0.34], [0.08, 0.12, 0.34], [0.28, 0.42, -0.16],
     [0.28, 0.42, 0.14], [0.08, 0.42, 0.14], [0.08, 0.42, -0.16], [0.28, 0.52, -0.16], [0.28, 0.52, 0.14],
     [0.08, 0.52, 0.14], [0.08, 0.52, -0.16], [0.28, 0.8, -0.16], [0.28, 0.8, 0.14], [0.28, 1.0, -0.16],
     [0.28, 1.0, 0.14], [0.28, 1.35, -0.16], [0.28, 1.35, 0.14]],
   "faces": [
     [0, 1, 2, 3], [3, 2, 4, 5], [0, 6, 7, 1], [8, 9, 10, 11], [5, 4, 10, 9],
     [6, 8, 11, 7], [12, 13, 14, 15], [16, 17, 18, 19], [16, 12, 15, 17], [16, 19, 13, 12],
     [15, 14, 20, 21], [17, 22, 23, 18], [18, 23, 20, 14], [17, 15, 21, 22], [22, 21, 20, 23],
     [13, 24, 25, 14], [19, 18, 26, 27], [18, 14, 25, 26], [19, 27, 24, 13], [24, 28, 29, 25],
     [27, 26, 30, 31], [26, 25, 29, 30], [27, 31, 28, 24], [28, 32, 33, 29], [31, 30, 2, 1],
     [30, 29, 33, 2], [31, 1, 32, 28], [32, 34, 35, 33], [2, 33, 35, 4], [1, 7, 34, 32],
     [34, 36, 37, 35], [11, 10, 37, 36], [4, 35, 37, 10], [7, 11, 36, 34]]},
  "modifiers": [{"type": "mirror"}, {"type": "subdivision", "levels": 2}]},
 {"op": "skeleton", "mirror": true, "bones": [
   {"name": "Hips", "head": [0, 0.8, 0], "tail": [0, 1.3, 0]},
   {"name": "Thigh.L", "parent": "Hips", "head": [0.18, 0.84, 0], "tail": [0.18, 0.47, 0.02]},
   {"name": "Shin.L", "parent": "Thigh.L", "tail": [0.18, 0.1, 0]},
   {"name": "Foot.L", "parent": "Shin.L", "tail": [0.18, 0.05, 0.3]},
   {"name": "Step.L", "head": [0.18, 0, 0.25], "tail": [0.18, 0, 0.45]}]},
 {"op": "skin", "object": "Walker", "method": "volume", "root": "Hips"},
 {"op": "reach", "object": "Foot.L", "target": "Step.L", "turn": true},
 {"op": "reach", "object": "Foot.R", "target": "Step.R", "turn": true},
 {"op": "pose", "frame": 1, "ease": "through", "bones": {"Hips": {"move": [0, -0.06, 0]},
   "Step.L": {"move": [0, 0, 0.25], "turn": [0, 0, 0]},
   "Step.R": {"move": [0, 0, -0.25], "turn": [-20, 0, 0]}}},
 {"op": "pose", "frame": 7, "ease": "through", "bones": {"Hips": {"move": [0, -0.02, 0.25]},
   "Step.L": {"move": [0, 0, 0.25], "turn": [0, 0, 0]},
   "Step.R": {"move": [0, 0.1, 0.25], "turn": [-25, 0, 0]}}},
 {"op": "pose", "frame": 13, "ease": "through", "from": 1, "flip": true, "bones": {"Hips": {"move": [0, -0.06, 0.5]},
   "Step.L": {"move": [0, 0, 0.25]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "pose", "frame": 19, "ease": "through", "from": 7, "flip": true, "bones": {"Hips": {"move": [0, -0.02, 0.75]},
   "Step.L": {"move": [0, 0.1, 0.75]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "pose", "frame": 25, "ease": "through", "from": 1, "bones": {"Hips": {"move": [0, -0.06, 1]},
   "Step.L": {"move": [0, 0, 1.25]}, "Step.R": {"move": [0, 0, 0.75]}}},
 {"op": "add", "kind": "plane", "name": "Floor", "scale": [6, 1, 6], "color": "#8d949c"},
 {"op": "add", "kind": "sun", "position": [3, 5, 2], "lookAt": [0, 0, 0]},
 {"op": "add", "kind": "camera", "position": [3.4, 1.2, 2.4], "lookAt": [0, 0.65, 0.6], "fov": 32}]
```

- Model it standing straight, in one mesh, with an edge across each joint;
  half of it and a `mirror` is enough. The skin goes last, after `mirror` and
  `subdivision`: it is then quick to play, as only points are worked out again.
- `skeleton` makes a tree of bones. Name the sides `.L` and `.R` (+X is a
  character's left when it faces +Z): `mirror` makes the other side's bones.
  `add` with `"kind": "bone"`, `head` and `tail` makes one.
- `skin` finds how much each bone holds each point from where they lie.
  `"method": "volume"` keeps twisted joints full; glTF bends the linear way.
  To correct weights by hand, set the number attribute on points named
  `weight:` and the bone's name with the `attribute` operation; they needn't
  come to 1, and the four largest count. `skin` again finds them anew, but
  with `"weights": "keep"`. `describe --json` tells `looseVertices`, those no
  bone holds.
- `pose` keys many bones at once, in degrees from how they lie at rest about
  each bone's own axes: X swings its end to the front, or up where it points
  to the front; Z swings it to the side, Y twists it. So a knee bends by a
  negative X and a thigh swings forward by a positive one. `move` is in scene
  units along the scene's axes. An arm made straight out to the left hangs
  by `[0, 0, -80]`, and swings by its Y after that.
- `from` takes a pose from another frame and `flip` turns it left for right:
  the second step of a walk is the first one flipped, and its last frame is
  its first.
- `reach` has a foot or a hand go with another object, its target, and bends
  the two bones above it (`bones` for more) to bring it there. The end does
  what the target has moved and turned since rest, so at rest nothing moves,
  wherever the target stands. Key the target and the hips, not the leg: a
  planted foot is two keys with the same `move`, and stays put to a fraction
  of a millimetre. `turn` keeps the foot flat, or rolls it on its ball where the
  target stands there. A channel holds its first key before it: give `turn`
  in the first pose too. A limb bends the way it is bent at rest, so model
  a knee a little forward and an elbow a little back, or give a `pole` to bend
  towards. What is too far off is pointed at, unless it may `stretch`: lower
  the hips. No target can be under its own limb. Keys can't turn a reach on
  or off.
- A head that looks at someone is an `aim` of its bone, with `most` as far as the
  neck turns and `share` keyed for when it looks (`omablend guide follow`).
- `describe scene.omablend --motion` says which feet slide and by how much, where
  a leg is too short for its target, and where a body goes into itself or a step
  (`omablend guide describe`).
- In the window, a bone that a skin follows gets a key when it is dragged, so
  the mesh bends; with the skin turned off it is moved in the mesh instead.
- glTF and USD take bones, skins, shapes and their motion along, a reach as the
  motion it makes, and bring them back in as keys. A skin that keeps its volume
  does so only in programs that know how: glTF has no word for it, and Blender
  must be told (`omablend guide export`). OBJ and STL have it as it is at
  rest. Motion blur blurs a bend, drawn or traced, and the hair with it.

## A walk from here to there

`walk` keys all of that, for two legs or any number, on level ground:

```json
[{"op": "walk", "object": "Hips", "points": [[0, 3], [2, 5]], "speed": 1.2}]
```

- `object` is the bone that carries the legs. Its feet are found by what they
  `reach` for, those of hands left out. Their targets hang from
  nothing that goes along. It may face any way at rest: as its toes point, or four
  legs stand, or as `facing` says in degrees, 90 for +X.
- It sets off from where it stands through the `points`, or goes along a `path`,
  a curve, from its start. It begins and ends standing. `"gait": "trot"` is
  faster, and on two legs a jog. Four walk one foot after the other and trot with
  two at once; six go three and three.
- `speed` and `stride` have defaults by how long the legs are. `frame` begins it
  later, and a second walk from the frame where the first ended goes on from
  there. The result says what `frames` it takes and where it `ends`.
- They are ordinary keys on the targets and on that bone: change them, and key
  arms, a tail and the head yourself. Have `ground` do the rest.

A beast is no more work. This one has its legs at x = 0 and 0.9, faces +X, and
goes up three steps. Put your mesh round the bones, and right after them
`{"op": "skin", "object": "Beast", "root": "Body", "method": "volume"}`: these knees
bend by up to 100 degrees, which pinches the usual skin:

```json
[{"op": "skeleton", "bones": [
   {"name": "Body", "head": [0, 0.9, 0], "tail": [0.9, 0.9, 0]},
   {"name": "Head", "parent": "Body", "head": [1.1, 1.1, 0], "tail": [1.5, 1.3, 0]},
   {"name": "Thigh.HL", "parent": "Body", "head": [0, 0.76, -0.2], "tail": [-0.01, 0.42, -0.2]},
   {"name": "Shin.HL", "parent": "Thigh.HL", "tail": [0, 0.1, -0.2]},
   {"name": "Foot.HL", "parent": "Shin.HL", "tail": [0.12, 0.05, -0.2]},
   {"name": "Step.HL", "head": [0, 0, -0.2], "tail": [0.1, 0, -0.2]},
   {"name": "Thigh.HR", "parent": "Body", "head": [0, 0.76, 0.2], "tail": [-0.01, 0.42, 0.2]},
   {"name": "Shin.HR", "parent": "Thigh.HR", "tail": [0, 0.1, 0.2]},
   {"name": "Foot.HR", "parent": "Shin.HR", "tail": [0.12, 0.05, 0.2]},
   {"name": "Step.HR", "head": [0, 0, 0.2], "tail": [0.1, 0, 0.2]},
   {"name": "Thigh.FL", "parent": "Body", "head": [0.9, 0.76, -0.2], "tail": [0.91, 0.42, -0.2]},
   {"name": "Shin.FL", "parent": "Thigh.FL", "tail": [0.9, 0.1, -0.2]},
   {"name": "Foot.FL", "parent": "Shin.FL", "tail": [1.02, 0.05, -0.2]},
   {"name": "Step.FL", "head": [0.9, 0, -0.2], "tail": [1, 0, -0.2]},
   {"name": "Thigh.FR", "parent": "Body", "head": [0.9, 0.76, 0.2], "tail": [0.91, 0.42, 0.2]},
   {"name": "Shin.FR", "parent": "Thigh.FR", "tail": [0.9, 0.1, 0.2]},
   {"name": "Foot.FR", "parent": "Shin.FR", "tail": [1.02, 0.05, 0.2]},
   {"name": "Step.FR", "head": [0.9, 0, 0.2], "tail": [1, 0, 0.2]}]},
 {"op": "reach", "object": "Foot.HL", "target": "Step.HL", "turn": true},
 {"op": "reach", "object": "Foot.HR", "target": "Step.HR", "turn": true},
 {"op": "reach", "object": "Foot.FL", "target": "Step.FL", "turn": true},
 {"op": "reach", "object": "Foot.FR", "target": "Step.FR", "turn": true},
 {"op": "add", "kind": "cube", "name": "Step 1", "position": [1.65, 0.06, 0], "scale": [0.5, 0.12, 1.6]},
 {"op": "add", "kind": "cube", "name": "Step 2", "position": [2.15, 0.12, 0], "scale": [0.5, 0.24, 1.6]},
 {"op": "add", "kind": "cube", "name": "Step 3", "position": [3.4, 0.18, 0], "scale": [2, 0.36, 1.6]},
 {"op": "add", "kind": "plane", "name": "Floor", "scale": [12, 1, 8]},
 {"op": "scene", "first": 1, "last": 192},
 {"op": "walk", "object": "Body", "points": [[3.1, 0]], "speed": 0.45, "stride": 1},
 {"op": "ground", "objects": ["Step.HL", "Step.HR", "Step.FL", "Step.FR"], "on": ["Step 1", "Step 2", "Step 3", "Floor"], "stride": 10}]
```

A knee bends the way it is bent a little at rest. The stride is two treads, as the
steps are 0.5 deep.

## Over hills, stairs and rubble

Make the walk on level ground, and have `ground` put it on what is there. After
the walker above, a hill it goes up:

```json
[{"op": "add", "kind": "sphere", "name": "Hill", "position": [0, -1, 4], "scale": [10, 2.8, 10], "color": "#7d9b6a"},
 {"op": "ground", "objects": ["Step.L", "Step.R"], "on": ["Hill", "Floor"], "tilt": true}]
```

- `objects` are what the feet `reach` for, not the feet. A ball, a wheel or a
  car goes over it as well: name the thing with the keys on its position, and
  what hangs from it counts as its underside.
- What stands is raised by the ground under it and stays where it was put, to a
  hair; what rolls or slides follows the ground at every frame; in the air it
  goes from the one height to the next in an arch that clears what is between. A heel
  or toes may hang over the edge of a stair a little, as anyone's do.
  A foot right before a stair waits a few frames while it is lifted.
- `on` is one mesh, several or a collection, as drawn at each frame, moving or
  not. The highest of them at a place counts, but feet stay on the floor they are
  on: under a bridge, or the next turn of a winding stair. Leave out the crowns
  of trees. What is hidden in a collection is left out;
  name a hidden one by itself to have it count.
- `tilt` leans what stands with the slope, by `most` (35 degrees) at most. What
  turns over as it goes, as a ball, isn't leaned.
- The hips, or whatever over the legs has keys, go up and down with the feet
  evenly, and lower where a leg would be too short. On more than two legs they lean
  with the feet too, by `most`, with or without `tilt`. `body` names them otherwise,
  and `[]` leaves them out. They stay together: doing it again, or undoing it, for
  one foot does it for the other and the body too. `level` is the height the walk was made for.
- It sets ordinary keys, more of them where the ground needs it. **Doing it again
  doesn't add up**: the scene remembers the walk as it was on level ground, and
  begins there each time, so do it again whenever the ground or the walk was
  changed. Keys you changed or added since are kept, as so much more or less than
  what it had made, and `retime` and `duplicate` take the memory along. With a key
  it made taken away they can't be told apart, and it asks for `"from": "before"`
  or `"now"`. `"undo": true` gives back the walk on level ground. `said` tells
  when an edit made it forget: then undo by hand or go back a version, as doing
  it again would raise the keys twice.
- The result says what stood partly over an edge, what was set a little aside
  because its toes were just on the next stair, where there was no ground (it goes
  on at the height it had) and whose legs can't reach. Then run
  `describe --motion`.
- Steps go where they went, and on stairs of another depth feet land on edges.
  `"stride": 25` lets each step be as much as 25 percent shorter or longer, all
  of them chosen together, so that every foot lands on one tread; the hips go
  with them, and the timing stays. The walk may then end elsewhere: `steps` in
  the result has where (`ends`), by how much (`moved`) and what couldn't be
  fitted (`unfitted`), and `trouble` names what went along by keys of its own
  and wasn't moved. Without it, `said` tells how much would do. Steps
  turn with the way round a bend or a winding stair. None are added, and the
  ground has to stand still. For treads much deeper or shallower than its steps,
  make the walk with a `stride` of two treads first: each foot then takes the next.
- A foot is lifted higher, or waits, where the leg over it would go into a stair
  as it swings. One that is in it as it stands is only told of: down stairs that
  takes deeper treads, or `stride`. Up steep ones the knees bend deep: `"method":
  "volume"` keeps them full. A ball turns as it did on the level though the way
  over bumps is a little longer, and what follows a path has no keys to raise:
  raise the path.
