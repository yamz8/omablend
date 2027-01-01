# Several materials on one object, and textures

A table's top and its legs, a window's frame and its pane: give the faces a
material by name with the operation `paint`, rather than making an object of
each.

```json
[{"op": "paint", "object": "Table", "material": "Top", "faces": "top", "texture": {"image": "builtin:wood"}},
 {"op": "paint", "object": "Table", "material": "Top", "roughness": 0.3},
 {"op": "paint", "object": "Table", "material": null, "faces": [7, 8]}]
```

The first makes "Top" and has faces wear it, the second changes it, and the
third gives two faces back to the object's own material, which `set` changes.
By place, with no numbers: `"faces": {"where": "up > 0.7 and y > 3"}` is snow on
what looks up, `{"near": "Fire", "within": 0.5}` soot, `{"inside": "Dip"}` paint
as far as a closed object reaches (`guide operations`).
`rename` and `remove` do as they say. `faces` are the object's own, before its
modifiers, which carry the materials along. Faces are smoothed across the
seam. `shading` is the whole object's, but for edges marked with `sharpen`, and only
its own material can be keyed.
`describe` lists an object's `materials` with how many faces wear each, once
it has any but its own.

In the file they stand with the material as `"parts": [{"name": "Top",
"color": "#aa5522", "roughness": 0.3}]`, and the mesh says which faces wear
them in the `whole` attribute `material` on `face`: 1 for the first, 2 for the
second, 0 for the object's own. Give a `mesh` that attribute and `paint` the
names in that order to make a shape with its materials at once.

An object joined into another brings its materials: its own is named after it
("Knob"), unless the other looks the same or has one that does, and its parts
keep their names, numbered where one that looks different has the name
("Legs 2"). While the join is live they follow that object, so change them
there: `describe` says `joinedFrom`. Once baked they are the object's, to
`paint`. Together they can have 64. A texture that isn't laid by a `uv` is laid
anew over the whole.

What changes over a surface by itself, with no picture, as stains or snow on
what faces up, is `"vary"`: `omablend guide vary`.

An object with a mesh may carry a `"texture"`, an image on its surface:

```json
"color": "#ffffff",
"texture": {"image": "builtin:wood", "size": 1.0, "rotation": 0}
```

- `"image"`: a builtin pattern (below), or a PNG or JPEG file,
  relative to the scene's folder. It multiplies the object's colour, so set
  the colour to `"#ffffff"` to see it as it is, or tint it (fabric is white
  for that). One picture of any kind is enough: a texture may be without an
  `image`.
- `"normal"`, `"roughness"`: optional maps, files as the image is. A normal
  map is OpenGL style (green up); the roughness map's red multiplies the
  `roughness` value. A builtin brings its own of both.
- `"metallic"`: a grey picture, white where it is metal, times the material's
  `metallic`: set that to 1, or the picture does nothing (`describe` says so).
- `"emission"`: a picture in colour of what glows, black where nothing does,
  times the material's `emission` and not its colour. Without it a glowing
  object glows all over, as its `image`.
- `"occlusion"`: a grey picture, dark in corners that little light gets into.
  It darkens the light from all around in the quick render and the window, and
  goes into exports. The traced render finds what lies in shade by itself and
  leaves the picture out, or corners would be dark twice.
- `"opacity"`: a grey picture, white where there is a surface, in the place of
  the image's own alpha.
- `"alpha"`: what the clear parts of the `image`, or of the `opacity` picture,
  do. `"cut"`: where they are less solid than `"cutoff"` (0.5) there is
  nothing, as for leaves, fences and decals with crisp edges. `"soft"`: they
  let through as much as they are clear, as smoke or a worn label. `"solid"`:
  they are drawn like the rest. `edit` chooses `cut` or `soft` by the picture
  itself when it is put on and says no `alpha`. Prefer `cut` where it will do:
  soft surfaces behind one another can be drawn in the wrong order in the quick
  render, where a soft surface also casts a shadow only from what is all but
  solid in it; the traced render has both right. What glows behind such a
  surface has its halo through the holes, unless the surface glows as well: in
  the quick render that hides the halo as if it had none. Shadows, `look`, `match`,
  `render --passes` and clicks in the window all go through what is clear. What
  is soft counts as there from half for `match` and `--passes`, and for a click
  wherever it can be seen.
  A file without an `alpha` draws its image solid, clear parts too, as every
  scene did before there was one, and `describe` says when that is so.
- `"size"`: the scene units one tile of the image covers, whatever the
  object's scale: a 4 × 3 wall with brick at 0.9 shows about 4.4 tiles
  across. Leave it out for the builtin's own size.
- `"rotation"`: degrees the image turns on the surface; `90` turns wood's
  grain the other way.
- `"fit"`: how the image lies. For a poster, a screen, a label or a book
  cover use `"face"`: the picture exactly once over the object's broadest
  side, whichever way that faces, with no `size` to work out. `"front"`,
  `"top"` or `"side"` name the side instead (across Z, Y or X). Give the
  object the picture's proportions (`describe` says its `pixels`) or it is
  stretched to the side. The opposite side shows it too, unmirrored.
  `"keep"` repeats it in tiles `size` wide, as high as the picture's
  proportions make them; `edit` writes it for a file's image that names no
  fit. `"stretch"` makes every tile a square: it is what a file without a
  `fit` means, so scenes from before look as they did, and `describe` says
  when it squeezes a picture that isn't square.

What bones, shapes or cloth bend carries its texture along: that is laid by the
shape with nothing bending it.

Coordinates are made from the shape: a sphere, and the side of a cylinder
or cone, are wrapped; every other face takes the image straight on from the
side it faces most. On a long object the image's horizontal runs along the
longest side, so wood's grain follows a table top, a leg, a shelf; brick,
tile, concrete, fabric and checker stay upright on walls. A rounded,
subdivided object shows seams where its faces turn from one side to the next.

The builtins, at their own tile size:

- `builtin:wood` light oak, grain along the image's horizontal; tile 1
- `builtin:planks` oak floor planks 0.2 wide, joints staggered; tile 2
- `builtin:brick` red brick in running bond, 0.225 by 0.075; tile 0.9
- `builtin:tile` pale ceramic tiles 0.3 square, grey grout; tile 0.6
- `builtin:concrete` grey cast concrete, pores and stains; tile 2
- `builtin:fabric` a white weave, dyed by the colour; tile 0.1
- `builtin:checker` black and white squares 0.5 across; tile 1

A URL, a `:/` path, or an unknown builtin makes the file fail to check. A
file that is missing, can't be read, or is larger than 16384 pixels on a
side never stops the scene: the object is drawn without it, and `check`,
`render` and the window say which file. Images over 4096 are drawn scaled
to it. Save As keeps paths working, relative where it can.

What it costs, warm, `render --size 640x360` on a laptop: a scene of 3
small file textures as fast as one without (about 0.8 s); one builtin
about 0.15 s more; a room using all seven builtins 1.36 s against 0.69 s without.
The first use of a builtin on a machine draws it, about half a second each,
and keeps it in the cache folder. glTF export embeds the images and the
coordinates; OBJ writes `vt`, `map_Kd` and copies the images beside the
.mtl. The window shows textures in the material view, not in solid, but for
what they cut out, which is gone in every view.
