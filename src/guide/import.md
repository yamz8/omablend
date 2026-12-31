# Importing: glTF, FBX, USD and OBJ

To bring a model in: `omablend import model.glb model.omablend --json` reads a
glTF into a new scene: an object for each mesh, its cameras and its lights (those of a `.glb`
of Omablend's own with their strength, shadows, focus and blur as they were).
A mesh of several materials is one object: the first is its own, and the others
are its `parts`, named as in the file, 64 at most. Materials bring
their images as the object's `texture` (colour, normal, roughness, metallic,
occlusion, emission, and what is clear), laid by
the mesh's own `uv`. The images are written to `textures/` beside the scene,
never over another file; keep the folder with the scene. `leftOut` in the JSON
(and stderr) has a sentence for each thing that didn't come in as it was, such
as a second animation, or images laid otherwise than the first: read it before saying the model is all there. A figure comes
with its bones, its skin and its shapes, standing as it was bound: `pose` it. The
file's first animation comes as keys, from frame 1 at the file's own speed, and the
scene's range is set to it; a scene that moves already keeps its own range and
speed, and `leftOut` says so where the two speeds differ.

`omablend import model.fbx model.omablend --json` does the same for an FBX,
text or binary. It comes in Y up and in metres, whatever the file is in, with
its polygons, and each object parented to the nearest one above it in the
file; empty nodes aren't kept, and what they held stands where it was. Images
are taken out of the file, or found beside it, in `textures` or in the
`.fbm` folder there; one that can't be is named in `leftOut`. Bones,
skins, shapes and motion come as from a glTF. Of several animations, the one
that moves the most comes in, along with any that move only other things;
`leftOut` names the rest. Many tools leave each object
turned by -90 about X and its shape lying down: go by `describe`'s bounds, not
by an object's own axes.

`omablend import model.usdz model.omablend --json` does the same for a USD
(`.usd`, `.usda`, `.usdc`, `.usdz`), with its references, instances and chosen
variants worked in. Files it names are read only from its own folder and those
below; what couldn't be had is in `leftOut`. Moving, turning and sizing come in
as keys, and the file's frames and speed too when the scene has no keys. So do
bones, skins (the four bones that hold a point most), blend shapes and their
motion: a figure stands as it was bound, and a skeleton that nothing moves but
that stands otherwise at rest has one key. A mesh with its points at each frame
comes in bending, with a shape for each, as cloth has here, but for one whose
faces change or that is too large. Curves, plain solids (`Sphere`, `Cube`),
vertex colours and subdivision don't come in. `leftOut` says what didn't.
A mesh's normals choose its `shading`: `flat`, `smooth`, or `auto`, which is
sharp from 40 degrees. Where it is smooth in one place and sharp in another in a
way `auto` isn't, it is `smooth` with those edges marked `sharp` (see `omablend
guide modifiers`). So it is from every format. Normals that lean another way than
the shape does, as those bent to hide a seam, have the nearest to them, and
`leftOut` names the objects. A glTF is all triangles, and a flat end smoothed into
a round side comes in with a sharp rim, as is said there too. An FBX with smoothing groups or smooth edges and no
normals goes by those. An OBJ does too, by its `s` groups, when it has no normals: faces that share a group are
smooth across that edge, several numbers on one line are a set (a number is not a mask of bits), `s off` and `s 0`
are flat, and a file that never says `s` is `auto`. Normals still win where it has them. A USD mesh with no normals is `flat`, or `smooth` if it is
to be subdivided; one whose normals are broken is `auto`, and so is a mesh that says nothing of how it is shaded.

`omablend import model.obj model.omablend --json` reads a
Wavefront OBJ into a new scene. Each `o` (or `g`) group becomes an object
named after it, centred on its own middle, with its material when the `.mtl` is
beside it (colour, roughness, metal, glow, glass, coat, sheen, and the images
beside that file), a part for each further material its faces
use, and its texture coordinates as the `uv`
attribute. Lines and curves are left out; `leftOut` names what else is. It refuses a file with no faces, a face naming a missing
vertex, a vertex that isn't three numbers, or a file over 64 MB, and it won't
replace an existing scene unless given `--force`. A face that folds back on
itself (fewer than three distinct corners) can't be kept: the import goes
ahead without it, says how many on stderr, and reports `droppedFaces` in
`--json`.
