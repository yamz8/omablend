# omablend look

`omablend look scene.omablend sheet.png` draws one PNG sheet: front, right
and top (orthographic, one shared scale), a three-quarter `persp`, and
`camera` (the render) when there is one, plus a legend. Open the PNG:

- Captions say which way the axes run ("right · -Z → · +Y ↑ · grid 0.2").
- Labels are `index name`: pass the index back to edit. A faint dashed label
  means that object's middle is hidden in this view, and a white dashed box
  shows where the hidden object is.
- On a crowded scene only what shows the most is labelled, and objects that
  belong together share one label (`9-14 Chair`); the legend still lists every
  index, and the command suggests an `--object` to look closer at the rest.
- Colours in the tiles other than the camera's are shaded per object so
  neighbours separate; only the camera tile shows true colours.
- An object hidden behind an identical one (a leg behind a leg) shows only
  from the other side or in a close-up; glass (`transmission` from 0.5) is
see-through and hides nothing: `--object <ref>` (repeatable) frames
  the views on those objects, `--collection <name>` on what is in one, and
  `--views front,right,back,left,persp`
  chooses the sides.
- `--json` says where each tile and label is, and each orthographic tile's
  `unitsPerPixel`, to turn a pixel into scene units.

`--frame n` for an animated scene, `--no-labels` for a clean picture,
`--size 512x512` for bigger tiles. It needs a GPU, like render (set
`DISPLAY` if the shell has none), and never writes the scene.
