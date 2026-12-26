# Animation

Objects can be animated with keyframes. The scene's frame range and speed
sit at the root, all optional and whole numbers: `"animation": {"first": 1,
"last": 120, "fps": 24}` (frames 0 to 100000, `last` not before `first`;
1 to 120 frames a second; those are the defaults). An object animates with
`tracks`, at most one per channel, each with its keys in frame order, one
key per frame:

```json
{"name": "Ball", "kind": "sphere", "position": [0, 0.5, 0], ...,
 "tracks": [
   {"channel": "position", "keys": [
     {"frame": 1, "value": [0, 0.5, 0], "ease": "smooth"},
     {"frame": 24, "value": [3, 0.5, 0], "ease": "linear"},
     {"frame": 48, "value": [3, 2, 0], "ease": "smooth"}]},
   {"channel": "rotation", "keys": [
     {"frame": 1, "value": [0, 0, 0], "ease": "linear"},
     {"frame": 48, "value": [0, 720, 0]}]},
   {"channel": "visible", "keys": [{"frame": 40, "value": 0, "ease": "constant"}]}
 ]}
```

- Channels: `position`, `rotation`, `scale` and `visible` on any object;
  `color` on a mesh or a light; `metallic`, `roughness` and `emission` on a
  mesh; `strength` on a light; `fov`, `height`, `focus`, `blur` and `active` on a
  camera (keys on `height` make it one without perspective in every frame: to
  go from one kind to the other, cut); `along` on what follows a path; and `number.width` and the like on
  an object with numbers of its own.
- `active` cuts between cameras: a key on it (its value is always `true`)
  has the scene looked through that camera from its frame until another
  camera has one. Before the first cut it is the scene's own active camera.
  Give each shot a camera of its own and cut to it, rather than jump one
  about: `{"op": "key", "object": "Close-up", "channel": "active", "frame":
  88}`. Renders, videos, `describe` and `look` follow the cuts.
- `value` is three numbers for position, rotation, scale and color (each
  colour part 0 to 1), one number for the rest, in the same ranges as the
  object's own fields; `visible` is 0 or 1.
- Rotation keys are degrees exactly as keyed, never wrapped: 0 to 720 turns
  twice, and 170 to -170 goes the long way, by 0. What `edit` works out for
  itself (`lookAt` at a `frame`) is keyed with the angles nearest the keys
  beside it, so it goes the short way. To keep facing what moves, don't key it
  at all: `aim` (`omablend guide follow`).
- `ease` is a key's own, and says how the value goes on from it to the next
  key; the last key's says nothing. Before the first key a channel holds the
  first key's value, after the last the last's. Visibility always steps.
  - `smooth` (the default): starts and stops at rest. A row of these stops at
    every key.
  - `through`: goes past keys without stopping at them and without passing a
    value and coming back. For anything that goes on: a camera's path, a thing
    along a road. Give it to every key of the move, the first included; it is
    at rest at the first and last key and wherever the value turns round.
  - `easeIn`: starts slowly and arrives at speed, as a thing falls. `easeOut`:
    leaves at speed and comes to rest. Next to a `through` they join it at its
    speed: `easeIn`, `through`, ..., `easeOut` is one move.
  - `overshoot`: a tenth too far, and back. `bounce`: lands, and bounces lower
    and lower. `elastic`: swings past and back as on a spring, a third too far
    at first. All three are for the move that ends at the next key.
  - `anticipate`: a tenth back first, then off, arriving at speed: for what
    leaves or strikes. `anticipateOvershoot`: that, and a tenth too far.
  - `linear`: evenly, for what never starts or stops, such as a wheel.
    `constant`: stands still, then jumps.
  - `[x1, y1, x2, y2]`: a curve of the key's own, for any other timing (below).
- A key added with no `ease` keeps the one it replaces, or is `through` among
  `through` keys, else `smooth`.
- `set` with a `frame` takes an `ease` too, for the keys it sets there, and so
  does `pose`.
- A channel with no track shows the object's own field at every frame: the
  object's `position`, `rotation`, `scale`, colour and the rest are its rest
  pose.
- Keys are where things are in the scene, like the rest pose, never relative
  to a parent. A child is carried by how far its parent is shown from the
  parent's rest pose at that frame, so a child of an animated parent moves
  with it; its own keys come before that carry. In the window, an edit to a
  channel with a track sets a key at the current frame; moving a parent's
  rest pose (a channel it has no track of) carries its children's rest poses
  as before but leaves their keys alone, and a parent's key carries nothing
  until a frame is shown, so nothing is ever carried twice.

A channel the object can't have, a track with no keys, and more than 10000
keys in a track make the file fail to check.

**A timing of your own.** Where no named ease is right, give four numbers, the
same as CSS's `cubic-bezier`: `"ease": [0.7, 0, 0.1, 1]`. The curve goes from 0, 0
to 1, 1; x is the share of the time, y the share of the way, and the two points
pull it.

- `x1, y1` is how it leaves: `y1` 0 from rest, the slower to get going the
  larger `x1`; `y1` over `x1` faster than even; `y1` below 0 draws back first.
- `x2, y2` is how it arrives: `y2` 1 to rest, the longer in settling the smaller
  `x2`; `y2` over 1 goes too far and comes back.
- x is 0 to 1; y is free, but a value stops where its channel does (a roughness
  at 1, a scale at 0).

| | |
|---|---|
| `[0.7, 0, 0.1, 1]` | slow, a very fast middle, a long settling: a camera's whip, a title |
| `[0.16, 1, 0.3, 1]` | off at once, nearly there in a third of the time, then drifts in |
| `[0.7, 0, 0.84, 0]` | hardly moves, then shoots away: a harder `easeIn` |
| `[0.3, 0, 0.8, 0.9]` | from rest, and arrives at half speed: for a hit that is not too hard |
| `[0.6, -0.4, 0.3, 1]` | draws back a little, then goes, and comes to rest |
| `[0.3, 1.8, 0.6, 1]` | a sixth too far, and back |

```json
{"op": "key", "object": "Hammer", "channel": "rotation", "keys": [
  {"frame": 1, "value": [0, 0, 0], "ease": [0.6, -0.4, 0.9, 0.4]},
  {"frame": 18, "value": [0, 0, -80], "ease": "elastic"}, {"frame": 40, "value": [0, 0, -76]}]}
```

A curve passes too far once at each end; more swings are `elastic`, or more keys.
A `through` beside it takes up its speed. Exports have it on every frame, and in
the window the keys keep it, and the last of the timeline's ease buttons opens
it to be pulled into another.

**Seeing what is wrong.** `describe scene.omablend --motion` looks at every
frame and says what jumps, stops at a key, slides, goes into something or hangs
over the ground, when and by how much (`omablend guide describe`).

**Changing the timing.** Never work new frames out key by key: `retime` moves
everything alike, so what happened together still does. A director's notes:

- "Everything after the turn half a second later", the turn being at frame 88,
  at 24 a second: `{"op": "retime", "from": 88, "shift": 12}`. Keys from 88 on
  come 12 frames later and so does the scene's end. What has a key at 88
  waits there for the 12 frames. What is half way through a move at 88 takes
  12 frames longer over it, unless `"hold": true` stops it on the spot. A
  thing keyed on every frame stops dead there and goes on after.
- "The approach 20% slower, but the ending stays in sync": `{"op": "retime",
  "from": 40, "to": 88, "stretch": 1.2}`. Frames 40 to 88 take 1.2 times as
  long (`length` gives the number of frames instead) and everything after
  follows, together. `"ripple": false` leaves what follows at its frames.
- To make time without anything standing still, stretch the frames around the
  place rather than shift from it.
- For some things only, give `object` or `objects` (a collection too:
  `[{"collection": "Birds"}]`); the scene is then only made longer if their
  keys need it. `"keepLast": true` never touches the last frame.
- Keys that would land on others, or pass them, refuse it, named with their
  frames; `"replace": true` lets them go and the result names them.
- The result's `retimed` says what it did: `keys` moved, `last` (the last
  frame before and after), `longer` (moves that were under way at an edge and
  take another time now), `held` (what stands still), `recorded` (tracks with
  a key on every frame, worked out anew rather than spread) and `replaced`.
  Read `longer`: it is where a cut or a hit may have come apart.
