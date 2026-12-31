# Baking: a detailed look on a light object

`omablend bake` works out pictures of a surface from the traced scene and puts
them on the object. Use it for a game, the web or another program, which take
pictures and know nothing of recipes, builtin patterns, several materials or
layers. It changes the scene as `edit` does: all or nothing, one step to undo in
an open window. It needs no GPU.

Two ways:

```sh
# The object itself: its materials, patterns and parts become one set of pictures.
omablend bake scene.omablend --object Chair --json
# From detailed objects onto a simple one that stands in the same place.
omablend bake scene.omablend --object Low --from High --hide --json
```

`--from` takes an object or a whole collection, and again for more. Make the
simple object from the detailed one (`duplicate`, then `simplify`, and
`"shading": "smooth"`), or build it round it: a `lathe` with few segments, a box.
It should follow the outline, which no picture mends. `--hide` hides the detailed
ones afterwards.

What the material varies by formulas (`omablend guide vary`) is in the pictures
then, and taken off the object, if colour, roughness and metallic are all baked.

**Maps**, by name with `--maps color,normal`: `color`, `normal`, `roughness`,
`metallic`, `emission` and `occlusion` unless you say otherwise, and `opacity`
where a source has clear parts. Ask for `opacity` yourself to bake leaves or a
fence onto a plain square: where a ray finds nothing it is clear. What is the
same all over becomes a number and no picture, which the result tells
(`"file": null` with its `value`).

- `light`: the light that falls on it, lamps, sky and what other things send
  on. A file for you to use, times its `strength`; the object doesn't wear it.
- `look`: all that is seen, light and colour in one. The object then glows with
  it, black otherwise, and looks so whatever the light is: for a place where
  nothing moves. Hide or remove the lamps, or it is lit twice where the others
  aren't baked. What it mirrors is as seen straight on.

**Coordinates.** An object without its own `uv` is laid out, several `--object`
together so that they share the pictures, each as large as it is. One whose own
`uv` fit is kept as it is; one whose own overlap, or go out of the square, is
refused: give `--unwrap` to have it laid out anew. A mirror or an array repeats
the coordinates, so it is applied then, which `warnings` says. One that shares
its mesh and material with others dresses them too; from any that shares only one
of the two, and would look different, it is unlinked.

**Numbers.** `--size 1024` pixels a side, up to 4096, and `--samples 64` rays a
pixel: enough for surfaces, more for `light` and `look` in dim places (the grain
left is cleaned). A surface takes 16 of them at most. `pixelsPerUnit` says how
fine it came out. `--margin` is the space between pieces, a 128th of the size
unless given, and all that is empty is filled with what lies beside it, so
smaller copies of the picture show no seams.

**When it isn't right.** `missed` is the share that found nothing. `reach` is how
far was looked, out from the simple object and into it, worked out from the
shapes: give `--reach` in scene units when something far off was taken (less) or
something is missing (more). Dark or bent patches where two parts nearly touch:
bake them onto objects of their own, together in one picture. Look at the
pictures themselves, and at both objects side by side in a `render`.
Grey bands in steep grooves in the quick render alone are its own way (see
`render`). On a round simple object of uneven scale the normals are some 2
degrees off in other programs: make its mesh at its size, with a scale of 1, for
a closer match.

Pictures go to `textures` beside the scene (`--pictures` for elsewhere), as
`Low-color.png`; one that is there already is left, for undo, and the new one
numbered, unless `--replace`. Even then, links and pictures used by another
object, the scene of a variant or another variant are left alone.
With `--out copy.omablend` the original scene keeps its pictures too.
`--dry-run` says the layout, the reach and the names
and bakes nothing. Not in any picture: glass, a clear coat, sheen and light under
the skin, which are carried over only when all that is baked has them alike, and
hair. At 2048 the maps take a minute or two together, `light` and `look` several
minutes each; try it at 512 first.
