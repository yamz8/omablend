# A scene after a picture: match

Making something after a photograph or a drawing, don't judge by eye and don't
write a fitting program: `match` says how far each thing is from where the
picture has it, and with `--fit` finds the numbers itself.

```sh
omablend match room.omablend photo.png --out sheet.png
```

```
photo.png from Camera, 1280 × 960
  6 "Vase": to lie on it: 13.8 px (0.0256) right, 3.7 px (0.0068) down, 2.0% smaller; 77% of its edges found
  7 "Cone": not found: 14% of its edges have one of the picture's near, and chance gives 3%
  3 "Box": fits, 0.1 px off; 98% of its edges found
```

- It goes by edges: where things end, where they turn, and where shadows end.
  Colours and light needn't be right, but a thing of the same colour as what is
  behind it has no edge to go by. Particles and hair have none either: they are
  left out, and it says so.
- What is in brackets is in scene units, square to the view. "can't tell up or
  down": its edges slide along themselves that way.
- **Look at the sheet** (`--out`): green lies on the picture, orange is off,
  with a red line to where the picture has it, pink found nothing; shadows are
  dotted. Below are the worst places, larger. If all is off the same way, the
  camera is. The large part is the picture as it is, up to 1600 pixels wide.
- Below it, side by side: **the picture and the scene's forms** drawn from the
  same place in the picture's own light and colours. Edges say where things
  end; this says how they are formed between. Where the shade differs the
  surface faces another way than it should: too flat, too round, a hollow
  missing. For a plain material there is a third, the difference: grey is alike,
  orange is where the scene is lighter, blue where it is darker, yellow what
  the scene has too much and purple what it lacks. An even, faint colour is
  nothing; a patch with a clear border is a form to mend. Of a thing with a
  pattern go by the first two.
- `its form explains 93% of its light and dark; it is 6% too light at 767,575
  (chest, neck)`: the same in words, for a round thing of a plain material. There
  the surface faces another way than the picture has it, by those parts of a
  `blend`. A cast shadow or a stain is told as well, so look. Nothing is said
  where the light doesn't go by the form.
- A picture over 2560 pixels a side, as a phone's, is matched at that size. It
  says so, and the pixels it tells are then of that.
- The scene needs a camera about where the picture was taken from (`--camera`
  names another than the active one). The picture's shape is the view's shape.

## Finding the numbers

`--fit` takes operations as `edit` does, with open numbers in them:

```sh
omablend match room.omablend photo.png --out sheet.png --fit - <<'JSON'
[{"op": "set", "object": "Camera", "position": {"fit": 0.6}, "rotation": {"fit": [15, 15, 0]}, "fov": {"fit": [30, 60]}},
 {"op": "set", "object": "Sun", "rotation": {"fit": [30, 60, 0]}},
 {"op": "set", "object": "Vase", "position": {"fit": [0.2, 0, 0.2]}, "scaleBy": {"fit": [0.7, 1.4]}, "onFloor": true},
 {"op": "set", "object": "Tin", "scale": [{"fit": 0.1, "name": "wide"}, {"fit": 0.2}, {"as": "wide"}]}]
JSON
```

- `{"fit": 0.2}` is so much to either side of what it is, `{"fit": [0.7, 1.4]}`
  from one to the other. For three numbers at once `[0.2, 0, 0.2]` is so much
  for each, and `[[-1, 0, -1], [1, 0.5, 1]]` the least of each and the most of
  each. `from` says where to begin, and `"as"` is the same number as the one
  with that `name`, before or after it (with `times` and `plus`, if need be).
- Any operation will do, also one that makes the thing: a `lathe`'s or `sweep`'s
  points, a recipe's inputs, a `number` that formulas follow. An object to be
  made anew is removed first in the same operations.
- Leave some large things as they are, a floor, a wall, a table: by those it
  finds the camera. If everything is open, nothing says what moved.
- Open what you don't know, within what it could be. What stands on something
  can't go up: leave that number out, or use `restOn` and `onFloor`.
- It saves as `edit` does, in the open window too. `--save-as` writes to another
  scene. `--dry-run` leaves the scene alone. Even then, `--out` writes the sheet
  and `--ops-out` writes the operations with the numbers found. Give each its
  own file. It takes some 5 to 60 seconds, and every few of them it says
  on stderr how it goes and how long it may take at most.
- Within the outlines it fits the light and dark too, where that goes by the
  form: a chest's depth, how softly a wing flows into the body. Open `soft` as
  well, and all the numbers of a `blend` at once; one fit at a time is quickest,
  as each uses the whole processor. The light needn't be right for it.
- Many numbers are no trouble, up to 200: a hundred of a `blend` in five pictures
  take under a minute. A number that makes a shape of other faces, as text or a
  cut does, takes longest, as the shape is made again for each.
- It does so much work and no more, counted and not timed, so the same comes out
  each time. `STOPPED EARLY`: it wasn't done yet. What it says is the best so
  far; go on from it with another fit, or give it more with `--effort 3`.

What it says of each number:

- `give or take 0.002`: found. Over pictures made to be like photographs nine of ten
  lay within that, and the tenth mostly within three times as much. In a real
  photograph it is less sure, so look at the sheet.
- `at its bound`: give it more room.
- `UNDETERMINED`: the picture doesn't tell, or only together with another, as a
  thing's size with how far off it is. Fix one of the two, or add a view.
- `DOUBTFUL`, `NOT TO BE TRUSTED`: too little, or nothing, of what tells it is
  found in the picture, or what stays put isn't where the camera has it. Look at
  the sheet, and mend that thing's form first. How long a pipe or a leg is only
  its end tells: where that is hidden, cut off by the picture's edge or under
  something, pin it.
- What repeats itself, shelves, slats, a row of books, can come to lie one step
  off and look sure. The sheet shows it; a pin on a corner settles it.
- `TAKING SHAPE`, `so far`: the scene covers what the pictures show, but few of its
  edges are in place yet. It is written; another fit from there goes on with it.
- `A lens bends photo.jpg`: a real lens does, and it is counted with. The scene's
  camera doesn't bend, so toward the corners a render is off by what is said.
- `NO MATCH`: nothing was written. The camera is most likely too far off.

## When the camera is far off: pins

Say where in the picture four to six corners are, a few pixels wrong or not (in
pixels of the picture itself, so mind if you looked at it smaller):

```json
[{"op": "pin", "object": "Table", "point": [-1, 1, 1], "at": [212, 640]},
 {"op": "pin", "object": "Table", "point": [1, 1, 1], "at": [903, 655]}]
```

`point` is in the object's own box, -1 to 1 along each axis: `[1, 1, 1]` is a
corner, `[0, 1, 0]` the middle of its top. Without `object` it is a point of the
scene. Take them on several things and heights, not on one line, and put them in
the same list as the open numbers. They say where to begin, and hold it near
there, to about a hundredth of the picture's width; how far they are off in the
end is told, and one that is far off was read wrong. A thing that
stays under NOT MATCHED or DOUBTFUL though the picture shows it needs two or three pins of
its own.

Of a `blend`, `"part": "neck"` beside `object` makes it the box of that part, and
without `point` its middle.

## Drawings from several sides

```sh
omablend match jug.omablend --view front.png=front --view side.png=right --view photo.png=Camera --fit ops.json
```

`front`, `back`, `right`, `left`, `top`, `bottom`, or `from=1,0.5,1` for the way
to the eye, are views with no perspective. How large such a drawing is and what
is in its middle is found by itself where it is on a plain or clear background;
otherwise say it: `"side.png=right height=2 at=0,0.75,0"`, the scene units from
its top to its bottom, and the point in its middle. A camera in the scene with
a `height` (`omablend guide lights`) is such a view as well, for `--view
side.png=Side` and to render it.

The sheet then has a row for each drawing: the scene's edges over it, the drawing,
the scene's forms, the difference. For one of them larger give that `--view` alone.

On a plain or clear background the outlines are matched with the outline of what
the picture shows, so begin with something of about the right size and form.
