# Hair, fur and grass

`hair` has a surface grow strands, which belong to the object from then on:
they move with it, bend with its bones and shapes, and stay rooted on the same
spot of skin at every frame. Say it again to change only what you name.

Short fur, lying back towards the tail (the comb is in the object's own axes):

```json
[{"op": "hair", "object": "Fox", "strands": 60000, "length": 0.05, "comb": [0, -0.3, -1],
  "clump": 0.25, "clumpSize": 30, "color": "#7a3d16", "tipColor": "#d99a5b"}]
```

A head of hair, parting at the crown and hanging down, on the part of the head
that wears the material "Scalp":

```json
[{"op": "hair", "object": "Head", "name": "Hair", "part": "Scalp", "strands": 40000, "length": 0.35,
  "comb": [0, -1, -0.4], "lift": 40, "droop": 0.9, "wave": 0.3, "turns": 3, "clump": 0.5, "clumpSize": 120,
  "color": "#2a1a10", "tipColor": "#5a3a20"}]
```

A lawn, on a plane 4 units across:

```json
[{"op": "hair", "object": "Ground", "name": "Grass", "density": 3000, "length": 0.12, "thickness": 0.006,
  "tipThickness": 0.001, "droop": 0.25, "random": 0.7, "clump": 0.3, "clumpSize": 15,
  "color": "#23420f", "tipColor": "#7fa83a", "otherColor": "#6b6426", "otherTip": "#c8b45e", "otherShare": 0.15, "roughness": 0.6}]
```

- **How much**: `strands` in all, or `density` for how many to a square unit,
  which suits what may change size. 20,000 is a start, 60,000 a thick coat on
  something seen near. The most is 200,000 for one hair.
- **Sizes** are scene units at the object's scale. Left out, `length` is a
  twelfth of the object's longest side, and `thickness` what covers what it
  grows on and hangs over at that many strands: more strands, finer hair. If skin shows
  through, give more strands or a higher `thickness`; if it looks like wire,
  give more and thinner ones. Also colour the skin like the roots.
- **How it lies**: without `comb` it stands straight out, as on a brush.
  `comb` lays it along the surface that way; `lift` is how many degrees it
  stands off, 10 for sleek and 60 for shaggy. `droop` lets it hang down in the
  scene, whichever way the object is turned; the longer the hair, the more it
  needs. Hanging hair is kept out of its own object, if that is closed, but
  not out of others, as shoulders that are an object of their own.
- `curl` makes ringlets and `wave` bends from side to side; `turns` says how
  many along a strand, which is also what they cost.
- `clump` gathers tufts, each of about `clumpSize` strands: the one thing that
  most makes fur look real. 0.2 to 0.4 for a coat, 0.8 for wet or matted.
- `random` is how uneven it all is; 0 is a new brush.
- **Its material is its own**, not the object's: `color` at the root, `tipColor`,
  `roughness`; `shades` for how much strands differ in lightness (0 none, 1, up to
  3); and `otherColor`, `otherTip` for an `otherShare` of them, as grey in a beard
  or straw in a lawn.

**Where it grows.** `part` names a material of the object's: `paint` the faces
that are to have hair with it, in whatever colour the skin should have.
`where` names a Number attribute from 0 to 1 that says how thickly it grows at
each place, and `lengthBy` one that says how much of its length it has there,
as for a muzzle with shorter fur (see `omablend guide modifiers` for setting
attributes). `comb` may name a Vector3 attribute, for a way of its own at every
point. `strands` are all grown where it may grow: half the surface gets them
twice as close.

**Several.** One object may have up to eight, by `name`: a coat, a mane,
whiskers. `{"op": "hair", "object": "Lion", "name": "Mane", "remove": true}`
takes one off, and without a name, all.

**Seeing it.** The plain render draws at most 40,000 strands of each hair, wider
so that they cover as much. `render --traced` draws all, and follows light
through them: pale hair glows against the light there, and only there.
`omablend look` shows it too. `describe` says what grows; its sizes, contacts
and gaps are of the surface, without hair.

**Taking it elsewhere.** `.usda`, `.usdc` and `.usdz` have it as `BasisCurves`
beside the object's mesh, as wide as here, with each strand's colours in
`displayColor`; where the skin bends, hair hangs from what turns or wind blows, with its points for
every frame. All hair in a file has at most 30 million points, all frames counted
(360 MB as `.usdc`, three times that as text): what has more gets fewer and wider strands,
and `leftOut` says how many. A strand has 4 points, 7 if it lies, hangs, blows or is in tufts, and
more with curls, so fewer strands or frames keep a file small. Blender takes the curves in but not
their material: give them one whose Base Color comes from an Attribute node named
`displayColor`. `.glb`, `.obj` and `.stl` have no hair and leave it out: as strips it
would be a hundred times the size of most models, thin out at the edges and not
bend with bones. Omablend's own import of USD passes over it.

**Wind.** `wind` is which way the air goes and how fast, [x, y, z] in units a
second as for cloth, and `gust` (0 to 1, 0.5 unless given) how much of it comes and goes:

```json
[{"op": "hair", "object": "Ground", "name": "Grass", "wind": [3, 0, 1]}]
```

1 stirs it, 4 bends it half over, 12 lays it nearly flat. It goes over a lawn in waves, and every strand
stays rooted and as long as it is. It needs no keys and no simulating: it is worked
out from the frame, and runs on for as long as the scene does without repeating, so a
film that loops shows a step where it starts again. `gust` 0 bends it and holds it still. Every
frame has its strands made anew, as on a body that bends. An object can have only the wind it is
given, so give everything in one scene the same, `cloth` too. Hair doesn't lag or swing when its
object moves, and wind isn't kept off by what stands before it.
