# A scene after a picture: match

Making something after a photograph or a drawing, don't judge by eye: `match`
says how far each thing is from where the picture has it.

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
  behind it has no edge to go by.
- What is in brackets is in scene units, square to the view. "can't tell up or
  down": its edges slide along themselves that way.
- **Look at the sheet** (`--out`): green lies on the picture, orange is off,
  with a red line to where the picture has it, pink found nothing; shadows are
  dotted. Below are the worst places, larger. If all is off the same way, the camera is.
- The scene needs a camera about where the picture was taken from (`--camera`
  names another than the active one). The picture's shape is the view's shape.

## Drawings from several sides

```sh
omablend match jug.omablend --view front.png=front --view side.png=right --view photo.png=Camera
```

`front`, `back`, `right`, `left`, `top`, `bottom`, or `from=1,0.5,1` for the way
to the eye, are views with no perspective. How large such a drawing is and what
is in its middle is found by itself where it is on a plain or clear background;
otherwise say it: `"side.png=right height=2 at=0,0.75,0"`, the scene units from
its top to its bottom, and the point in its middle. Cameras in a scene always
have perspective; to render such a view use one far off with a small `fov`.

On a plain or clear background the outlines are matched with the outline of what
the picture shows, so begin with something of about the right size and form.
