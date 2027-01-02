# The picture: exposure, highlights and white balance

Three more fields of `render` say how the scene's light becomes a picture,
the same in the window's material and traced views, a plain or traced render
and every frame of a video. `edit`'s `scene` operation sets them:
`{"op": "scene", "exposure": 1.5, "view": "filmic", "whiteBalance": 3200}`.

- `exposure`: stops, -10 to 10 (default 0). Each doubles or halves the light,
  so 1 is twice as bright. When a picture is well lit but too dark or bright as
  a whole, change this and leave the lights alone.
- `view`: `filmic` lets highlights roll off, so a bright lamp or a window
  keeps its shape and colour rather than ending in flat white; colours in
  ordinary light (up to 0.4 of full white, `#aaaaaa`) are exactly as given. A
  white card in a light of 1 is `#dadada`. `edit --new` and the window's new
  scenes write it. `standard`, what a file without the field means, is as
  scenes always looked; turn an old one to `filmic` if its highlights burn out.
- `whiteBalance`: the temperature in kelvin of the light that comes out
  white, 2000 to 12000 (default 6500, daylight). In a room lit by warm lamps,
  3200 to 4500 takes the orange out; above 6500 warms the picture.

**Let it be found**: `render --exposure auto` finds the stops that suit the
picture, draws it with them and says which, changing nothing in the scene;
keep them with the `scene` operation. In a video the first frame's serve for
all. `--exposure 1.5` tries a number. The background colour stays exactly as
chosen whatever these are (but for one above `#dadada` in a quick `filmic` render
with glass in it, which comes out as that), and `--passes` keeps the light as it was.

## The environment: studio, sky or image

What lights the scene from all round, and shows in metal, sits at the root
too, all optional: `"environment": {"kind": "sky", "sunHeight": 35,
"strength": 1, "rotation": 0, "visible": false}`. Without it the scene has
the studio, exactly as above.

- `kind`: `studio` (the default), `sky` (made by Omablend, with a sun) or
  `image` (a panorama of your own).
- `sunHeight`: the sky's sun, 0 (on the horizon) to 90 degrees (default 35).
  Low suns are warm, dim and long-shadowed; high ones white.
- `image`: an equirectangular panorama, twice as wide as it is high: a
  Radiance `.hdr` (best), or a `.png` or `.jpg`, read as low range. A local
  path, relative to the scene's folder; URLs are refused. OpenEXR isn't
  read. The middle of the image faces +X, its left edge -X.
- `strength`: scales the environment's light, 0 to 100 (default 1).
- `rotation`: turns it about the vertical, 0 to 360 degrees. At 0 the sky's
  sun is behind a camera that looks along -Z, a little to its right, so
  the front is lit; 90 puts it on the right (+X), 180 ahead (backlight).
- `key`: whether the studio's key light shines: `on`, `off`, or `auto`, which
  new scenes have: off once a light, or something that glows enough to light
  the scene, is there. A file without it follows the old rule, in which only a
  light puts it out; `describe` warns when what glows then shares the scene with
  it. `{"op": "scene", "environment": {...}}` without `key` leaves it as it is.
- `visible`: shows it behind the scene instead of `background`. A
  `transparent` background still wins.

The sky's sun is a real sun light with a shadow, and it always shines;
the scene's own lights add to it. So don't add a scene sun under a sky:
`describe` warns of two suns. Light a sky or image scene with nothing
else, or add the odd spot at fill strength (0.15) for an accent. An image
is scaled so its brightest side gives about 1.2 to a matte surface facing
it, whatever the file's own levels; it lights softly and casts no shadow.

Measured on a light floor with a chrome, a glossy and a matte ball, with no
other light (the exposure report's mean brightness; all `ok`, none blown
out):

| environment     | sun brightness, colour | mean |
|-----------------|------------------------|------|
| studio          | (key light)            | 0.70 |
| sky, sunHeight 0 | 0.43, #ff8542         | 0.36 |
| sky, 5          | 0.44, #ff8745          | 0.40 |
| sky, 15         | 0.48, #ffa36f          | 0.46 |
| sky, 35         | 0.64, #ffefde          | 0.56 |
| sky, 55         | 0.76, #fff5e6          | 0.63 |
| sky, 70 or 90   | 0.77, #fff5e6          | 0.65 |
| image, an interior panorama | none       | 0.48 |
| image, a sunny sky panorama | none       | 0.59 |

Adding a key spot at brightness 0.5 takes sky 35 from 0.56 to 0.58 and a
key and fill to 0.61; a scene sun of strength 0.5 to 0.69. `strength` 2
takes sky 35 to 0.74. A visible sky counts as background in the exposure
report, as a background colour does.

Set it with `edit`'s `scene` operation, the whole environment at once
(`null` puts the studio back):
`{"op": "scene", "environment": {"kind": "sky", "sunHeight": 15, "rotation": 200, "visible": true}}`.
An image that is missing or can't be read is refused there; in a file it
only warns (`describe`, `check` and `render` all say so) and the studio
lights the scene in its place. The window's stage panel has the same
controls under Environment, with a file picker for the image; the material
preview (Z) shows the same light as the render.

The first render with a new sky height or image prepares its light, about
0.1 seconds more (0.15 for a large panorama); it is kept in the user's cache folder
(`~/.cache/omablend/environment`, at most 64 MB), so later renders take no
longer than with the studio. Exports leave the environment out and say so.

## Depth of field

A camera can blur what is nearer or farther than where it focuses, as a
real lens does: `"camera": {"focus": 5.1, "blur": 0.5}`. `blur` is the
lens's width in scene units (0, the default, is off; up to 10); `focus` the
distance along the camera's view that is sharp (0.05 to 10000). Set them
with `edit`, which takes the focus as a distance, an object's name, a point
`[x, y, z]`, or `{"object": 3}` by index, and stores the distance to the
middle of the object or to the point:
`{"op": "set", "object": "Camera", "focus": "Vase", "blur": 0.5}`. A blur
with no focus set focuses on what is in the middle of the picture.

A point at the distance d along the view is spread over a disc this wide,
as a share of the picture's height (fov the vertical field of view):

    blur × |d − focus| / (2 × d × focus × tan(fov / 2))

(For a camera without perspective, which has a `height`:
`blur × |d − focus| / (focus × height)`.)
With the focus 5 away (where a new camera stands) and fov 50: blur 0.25 is
gentle, 0.5 blurs what is twice as far over 5.4% of the height (a product
shot's soft background), 1 is strong. The same blur in a scene built ten
times smaller blurs ten times as much, so scale it with the scene.
`describe` gives, for a camera with a blur, the focus, what it cuts
(`atFocus`), the depths that stay sharp, and how blurred each object it sees
is, and warns `nothing-in-focus` when no object is; check it before
rendering.

The blur is real, not painted on: `render` draws the picture many times
through different points of the lens and averages them, so edges, shadows,
glow and a transparent background all blur right. It costs: from 16 frames
for a slight blur to 256 for a strong one (a floor running up to the camera
counts), each about 16 ms at 640x360 and 70 ms at 1920x1080 on a laptop
GPU, so a strong blur takes about 5 s at 640x360 and 20 s at 1920x1080 (a
scene that glows, twice that, for the exposure). Try it at `--size 640x360`,
and render an animation's frames at the final size only once the look is
settled. `look` never blurs. `focus` and `blur` can be keyed like `fov` and `height`, for
a focus pull: `{"op": "key", "object": "Camera", "channel": "focus", "keys":
[{"frame": 1, "value": 2.5}, {"frame": 48, "value": 9}]}`.

## Motion blur

`{"op": "scene", "shutter": 0.5}` has renders smear what moves, as a camera
does. `shutter` is the share of a frame it is open, 0 (the default, no blur) to
1, half of it before the frame and half after; 0.5 is what film uses. `render
--shutter 0` leaves it out of one render, and `--shutter 0.5` tries it.

- Things that move, turn, change size, go with a parent, a formula or a path are
  all blurred along the way they really go, a wheel round its arc. So are lamps
  and what glows, with their light, and a camera that moves, turns, zooms or
  changes focus, together with its depth of field, and particles.
- What jumps isn't smeared: at `constant` keys, `visible` keys and cuts between
  cameras the frame has only what is there from that frame on.
- Colours, materials and a light's strength are those of the frame itself.
- **Shapes that change** (a skin its bones bend, shape keys, a recipe with
  `frame` in it, cloth, a Boolean whose cutter moves), and the hair on them, are
  blurred too. A shape that gets other points meanwhile can't be followed: it is
  held as it is on the frame's side of the change.
- A plain render draws the frame at 8 to 128 moments, one for each 1.5 pixels
  that anything goes, and adds up their light; `--json` has the number in
  `motionBlur`, the text a line. Each costs a drawing of the scene, and a frame where nothing
  moves is drawn once. Beyond 192 pixels it says that the smear may show as
  steps. `look` never blurs. The window's traced view blurs what moves as a traced
  render does, when it looks through the scene's camera and all is at rest: the first
  picture is sharp, and the blurred one follows. Looking around freely, while a value
  is dragged, and in every other view, it is sharp.
- Traced, it takes more samples to be as clean where much is smeared: give
  `--samples 256` or more. With `--passes`, light, albedo and normal are blurred;
  `depth`, `position` and the ids are those of the frame itself, which the smear
  reaches beyond.
- What is brighter than white leaves a streak as bright traced as drawn. Scenes
  traced before that was so have brighter streaks now, as from sparks.

## The halo round what glows

`{"op": "scene", "halo": true}` lays a soft halo round what has `emission`, in
plain and traced renders alike; `false` has none in either. New scenes have it
on. A scene that says nothing, as older files do, has it in plain renders only,
and `render --traced` says so where something glows. Sparks and other particles
have none, and `--passes` are without it. With `--region` it is as wide as in the
whole picture, but what glows outside the part isn't seen, so its halo is missing.
