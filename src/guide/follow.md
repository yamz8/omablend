# Following a path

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
  rotation free, as for a camera on a rail that has `lookAt` keys.
- `offset` is to the left of the path, up and ahead: `[0, 0.45, 0]` stands on it.
- A wheel is a child of what follows, and turns `along / radius * 57.2958`
  about its axle.
- Past an end it goes straight on, and round a closed path for as long as
  `along` grows. The result's `path` says how long the path is.
