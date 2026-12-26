# Following a path, and facing what moves

`follow` puts objects on a curve. How far along it they are, in scene units, is
the channel `along`, to key like any other. A train:

```json
[{"op": "follow", "objects": ["Loco", "Wagon 1", "Wagon 2"], "path": "Track", "along": 6, "gap": 2.4},
 {"op": "key", "object": "Loco", "channel": "along", "keys": [
   {"frame": 1, "value": 6, "ease": "easeIn"}, {"frame": 120, "value": 30}]},
 {"op": "drive", "objects": ["Loco wheel 1", "Loco wheel 2"], "drives": {"rotation.x": "along / 0.45 * 57.2958"}}]
```

- Each of several `objects` with a `gap` keeps that far behind the one before,
  on the same path, whatever it does; key only the first. `behind` adds one.
- They face the way the path goes, +Z ahead and level across; a camera or a
  light looks ahead. `turn` is for one built facing another way
  (`[0, -90, 0]` where its +X is its front) and `"face": false` leaves the
  rotation free, as for a camera on a rail that has `lookAt` keys, or that
  `aim`s at something (below).
- `offset` is to the left of the path, up and ahead: `[0, 0.45, 0]` stands on it.
- A wheel is a child of what follows, and turns `along / radius * 57.2958`
  about its axle.
- Past an end it goes straight on, and round a closed path for as long as
  `along` grows. The result's `path` says how long the path is.

# Facing what moves

`aim` has an object go on facing another, wherever either goes, so no turn has to
be keyed. A camera on a rail that keeps a runner in the middle, and a head that
glances at them:

```json
[{"op": "follow", "object": "Camera", "path": "Rail", "face": false},
 {"op": "aim", "object": "Camera", "target": "Runner"},
 {"op": "number", "object": "Head", "numbers": {"look": 0}},
 {"op": "aim", "object": "Head", "target": "Runner", "share": "look", "most": 70},
 {"op": "key", "object": "Head", "channel": "number.look", "keys": [
   {"frame": 20, "value": 0}, {"frame": 32, "value": 1}, {"frame": 70, "value": 1}, {"frame": 84, "value": 0}]}]
```

- It faces the target's middle. `offset` is another place on it, from where it
  stands along its own axes: `[0, 1.6, 0]` for the face of one whose origin is
  at the feet. A figure with bones moves by those: aim at its head bone.
- `side` is the one that faces the target: -Z of a camera or a light, +Z of all
  else. An eye's bone that points ahead takes `"y"`, a gun built along X `"x"`.
- `level` keeps it upright, as a camera should be. `false` turns it the shortest
  way from how its keys and its parent have it, as bones do unless told.
- `most` stops a head from turning further than a neck does, and `share` is how
  much of the turn it makes.
- `"target": null` stops it, and it stays as it then faced. One whose turn has
  keys goes back to those, and a bone to its rest.
- An aim that does all of the turn leaves nothing for keys or a formula on
  `rotation` to do, so those are refused: to roll a camera that aims, put it
  `level: false`, or hang it under an object that aims and turn it there.
