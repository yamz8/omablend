# Lights, cameras and the render

Objects of kind `sun`, `point`, `spot` and `area` are lights and `camera` is a
camera. They have a position and rotation but no mesh (don't give them one)
and no scale (it is read as 1). A light's `color` is the colour it shines; a
sun shines along its local -Z, as do a spot and an area light, so a spot
pointing straight down has rotation `[-90, 0, 0]`. A camera looks along its
local -Z too. X tilts it (below 0 is down), Y is its heading (0 looks along
-Z, 90 along -X, -90 along +X, 180 along +Z) and Z rolls it; `edit` works them
out from `lookAt`.

```json
{"name": "Key", "kind": "sun", "position": [0, 4, 0], "rotation": [-50, 20, 0],
 "scale": [1, 1, 1], "color": "#fff4e0", "light": {"strength": 0.5}},
{"name": "Lamp", "kind": "spot", "position": [2, 3, 1], "rotation": [-90, 0, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "light": {"strength": 0.4, "angle": 50, "shadows": false}},
{"name": "Softbox", "kind": "area", "position": [-2, 2.5, 2], "rotation": [-35, -45, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "light": {"strength": 1.5, "width": 1.2, "height": 1.8}},
{"name": "Camera", "kind": "camera", "position": [4, 3, 6], "rotation": [-20, 33, 0],
 "scale": [1, 1, 1], "color": "#ffffff", "camera": {"fov": 40, "active": true}}
```

Every field of `light` and `camera` is optional:

- `light.strength`, 0 to 1000 (default 1 for a sun, 4 for an area light, 10 for a point or spot
  light; `edit` adds point and spot lights at 4). What it gives is under
  "Lighting that works the first time" here: much less than you may guess.
- `light.angle`: a spot's cone, edge to edge, 1 to 170 degrees (default 45).
- `light.width`, `light.height`, `light.shape`: what an area light shines
  from, in scene units (default 1 by 1), and `rectangle` (default) or `disc`,
  whose `width` is its diameter. See "Softboxes" below.
- `light.shadows`: whether it casts shadows (default true). They suit the
  scene's size: a lamp 10 cm tall in a scene built in metres casts one too.
- `camera.fov`: its vertical field of view, 5 to 150 degrees (default 50).
- `camera.height`: a camera without perspective, as in a drawing from the front
  or a plan: so many scene units from the picture's top to its bottom, 0.001 to
  100000. Left out, or 0, it has perspective. `fov` then does nothing, and
  moving the camera nearer makes nothing larger: change `height`. What is
  behind the camera isn't seen, so stand it well outside the scene. With `edit`:
  `{"op": "add", "kind": "camera", "position": [10, 1, 0], "lookAt": [0, 1, 0], "height": 2.4}`,
  and `"height": 0` gives perspective back. (Blender's `ortho_scale` is the
  picture's longer side: in a wide picture divide it by width / height.)
- `camera.active`: the camera renders come from; at most one. With none
  marked, the first camera renders.
- `camera.focus` and `camera.blur`: depth of field, in `omablend guide picture`.

A render is lit by the scene's own lights once it has at least one visible
light, with a built-in studio image dimly behind them for metal to reflect;
a scene with no visible light gets the studio's own key light instead, so it
is never black. In a new scene something glowing brightly (a screen, a lamp's
shade) counts as a light too and puts that key light out; see `key` under
`omablend guide picture`. (The window's material preview is lit the same way; its
solid and wireframe views always use the studio lighting.) A sky or an image
can light the scene instead of the studio: see `omablend guide picture`.
Suns, points, spots and cameras go along in `.glb`, `.usda` and `.usdz`, and
area lights in USD alone: glTF has none, so they are left out of a `.glb` and
named in `leftOut`. `.obj` and `.stl` hold shapes alone. No export holds the
environment.

## Lighting that works the first time

A render shows each surface as its own colour times the light falling on
it. In a scene whose `view` is `standard` (any file that doesn't say) that is
clipped at white: a white surface is full white at a brightness of 1, and
anything over that is lost. A new scene is `filmic`: the same up to 0.4, and
above that easing toward white, which takes a light of 16 (see
`omablend guide picture`). The light
on a surface adds up from every light that reaches it:

- a sun gives 0.96 × strength;
- a point or spot light gives 0.95 × strength / (1 + d² / 10), with d the
  distance to the surface (so strength 10 at 4 units gives 3.7, far too
  much);
- an area light gives 5 × strength / d² from well away, as much as a point
  light of its strength 3.2 units off, and levels off nearer than its own size;
- each times the cosine of the angle it strikes at (full when the surface
  faces the light);
- and the studio image adds about 0.3 wherever the scene has lights.

So aim for about 1 in all on the brightest surface the camera sees. The
simplest way is `edit`'s `brightness`, the light wanted where the light
points, with `lookAt`; it works out and stores the strength:
`{"op": "add", "kind": "spot", "name": "Key", "position": [2.5, 3.5, 2.5],
"lookAt": "Ball", "brightness": 0.5}`. It is measured at the point or the
object's centre that `lookAt` names; on a point light, which shines every
way, `lookAt` only says where. These brightnesses come out well exposed
first time, with lights 2 to 10 units away; they already allow for lights
striking at an angle and overlapping, so use them as they are:

| light | light or mid surfaces in view | only dark surfaces in view |
|-------|-------------------------------|----------------------------|
| key   | 0.5                           | 1.0                        |
| fill  | 0.15                          | 0.3                        |
| rim   | 0.3                           | 0.6                        |

"Dark" means nothing in the picture lighter than about `#505050`, floor
included; if anything lighter is in view, use the first column. A spot makes
a good key and rim, a point light a good fill; in a room, a sun through the
window can be the key and a lamp the third light. A light near a wall or
floor lights that surface most: give it a brightness for the nearest
surface, not for what it is aimed at beyond. It works for an area light too,
whatever its size. Written by hand as a strength, a
sun's is the brightness, and a point or spot light's at d units is brightness ×
(1 + d² / 10) / 0.95: a key at 4 units 1.37. One light alone (a single sun or
spot) can be the key with no fill or rim. A light behind the subject also
lands on the floor the camera sees, so aim it at the subject. Don't fix a
white floor by darkening it: lower the light.

**Softboxes.** An `area` light is a flat panel that shines from its front,
evenly: what lights products, portraits and most interiors. The larger it is
beside its distance the softer its shadows; its size doesn't change how much
light it gives in all. A softbox 1.2 by 1.8 at 2 units from a bottle, one pale
strip (0.3 by 1.8) behind it for the edge, is a product shot:
`{"op": "add", "kind": "area", "name": "Softbox", "position": [-2, 2, 1.5],
"width": 1.2, "height": 1.8, "lookAt": "Bottle", "brightness": 0.6}`. A window's
daylight is one as large as the window, just inside it, pointing in. Glossy
things show it as a bright panel; the camera doesn't see it itself, nor does it
cast a shadow. `--traced` draws all that as it is. The window and the plain
render light by it from its middle, a little softened, and show no panel in
what shines, so judge a softbox by a traced draft.

`render` says how the picture came out on its second line, `Exposure: 0.3%
blown out to white, 0.0% black, mean brightness 0.62 ...`, leaving out the
background and what glows. More than 2% blown out is too bright. A mean under
0.2, or a quarter black, with hardly anything brighter than 0.5 is too dark (a
lit thing on black is fine). It adds a sentence saying so, with the exposure
that would put it right when one would. `--json` has the same under
`exposure`: `blownOut`, `black`, `brightness`, `highlight` (what a
twentieth of the picture is brighter than), `counted` (the share that
isn't background), `verdict` (`ok`, `too bright`, `too dark`), `advice`, `stops`
(the exposure used) and, when it isn't ok, `recommendedStops`: the `exposure`
that would put it right.

The render's settings sit at the root, all optional: `"render": {"width":
1920, "height": 1080, "background": "#404040", "transparent": false}`
(sizes 16 to 4096; a transparent background leaves the PNG's alpha clear).
