# Exporting: OBJ, glTF, USD and STL

`omablend export scene.omablend <out> --json` writes the
format named by the output's extension, and `--collection Name` for what is
in one collection alone:
- `.obj` writes each object as its own group, its transform applied and its
  faces as the polygons they are, and `scene.mtl` beside it with the
  colours, the roughness and metallic as `Pr` and `Pm`, a glow as `Ke`,
  and glass, coat and sheen as Blender reads them (`Ni`, `Tf`, `Pc`, `Ps`).
  Its pictures go beside it, metallic as `map_Pm` and what is clear as `map_d`; it has none for occlusion.
  Its colours are as shown (sRGB), as three.js takes them; Blender takes them
  as linear and shows them paler: send Blender a `.glb` instead. An object of several materials is one group with a `usemtl` before
  each run of faces, a part's material named after the part ("Legs", or
  "Legs_2" where that is taken). Normals follow each object's shading and its edges marked sharp, and `s` groups say that
  same split, written when the set changes: `s off` where every internal edge is sharp, one group where none is, and a
  face in several groups where a sharp edge sits inside a smooth run. `--json` reports the
  vertices, faces, and triangles.
- `.glb` writes binary glTF 2.0 in one file: a node per object under its
  parent's, with its position, rotation and scale (one with children has its
  scale in its mesh, as a parent's scale doesn't stretch its children here,
  and so has one of uneven scale with a normal map from a file, which programs
  otherwise read differently; and one whose size is animated or that is hidden for a while passes its
  children on to the parent above, told in `leftOut`), triangles with normals as
  each object's shading has them, and a material per distinct colour and
  material, named after what wears it ("Wheel" for Wheel 1 and Wheel 2, and a
  part's after the part), with its metallic, roughness and emissive factors (a glow over
  1 uses `KHR_materials_emissive_strength`). Glass, a clear coat and a sheen
  use their glTF extensions; glTF has none for subsurface yet, so it is
  kept in the material's `extras`, which only Omablend reads. A texture's
  images are embedded, with the coordinates they are drawn by; roughness,
  metallic and occlusion joined in one, as glTF has them, and an `opacity`
  picture as the alpha of the colours (`MASK` for `cut`, `BLEND` for `soft`). Y up, metres,
  as the scene is. An object of several materials is one mesh with a
  primitive for each, so it is one object in the next program too.
  Cameras go along, with perspective or without, and lights but area lights as `KHR_lights_punctual`
  (`lights` and `cameras` in `--json` count them). Their strength suits viewers where a
  brightness of 1 is white, as three.js; lamps fade by the square of the
  distance there, so they are as bright as here some 3.2 units away.
  Blender's import shows them dark unless its Lighting Mode is `Unitless`.
  An animated scene's file also carries one animation, "Animation": each
  object that moves over the scene's range (by its own tracks or carried
  by a moving parent, a light or camera parent included) gets a
  translation, rotation and scale key per frame, in seconds from 0 at the
  scene's fps, measured from its parent, and none if it is only carried;
  the nodes themselves hold the rest pose. glTF can't animate
  visibility, so an object with keys or a formula on `visible` has a scale of 0 while it
  is hidden, in steps. Colour, material, light and camera settings and cuts
  between cameras can't be animated in it.
  `leftOut` (and stderr) has a sentence for each kind of thing left out or
  changed, as for USD below: read it. `--json` reports `animation`
  (`animatedObjects`, `frames`, `fps`).
  `.obj` and `.stl` hold the scene at rest, with no lights or cameras;
  their `leftOut` says so too.
- `.usda` writes USD as text, Y up, metres: each object an `Xform` under its
  parent's, with its mesh (modifiers applied, polygons kept, normals as
  drawn) in a child prim of the same name. A prim's name is the object's in
  plain letters and its id, `/Scene/Oak_table_k3f9x2ab`, so its path stays
  the same from one export to the next unless it is renamed or parented
  anew; `displayName` and `userProperties:omablend:name` and `:id` hold the
  name and id as they are. A mesh several objects share is written once and
  referred to. Attributes on points, faces and corners are primvars (`uv`
  is `st`). An object of several materials is one mesh with a `GeomSubset`
  bound to each (`Part_0` is the object's own, `Part_1` its first part), and
  `st` has every face as its own material's texture lies. A material is a `UsdPreviewSurface` with its colour, metallic,
  roughness, glow, ior and clear coat; `transmission` becomes a lower
  opacity. A hidden object is there, invisible, and doesn't hide its
  children. An object with children has its scale on its mesh, not on its
  `Xform`, as a parent's scale doesn't stretch its children here.
  A texture's images go in `textures` beside the file, builtins as PNGs, and
  a different file there of the same name is never written over; move the
  two together. Its size and rotation are in `st`, so other programs lay it
  as the window does.
  Lights and cameras go along (`lights` and `cameras` in `--json` count
  them): a sun as bright as here, and a lamp as bright as here some 3.2 units
  from it. An area light is a `RectLight` or `DiskLight`, the same at any
  distance. USD's lamps fade by the square of the distance, faster than ours:
  1.75 times as bright at 2 units, 5.5 times at 1, down to half as bright
  far off, so in a scene of small things turn them down there.
  `userProperties:omablend:strength` holds the strength as it was.
  Every key goes along too, a sample per frame where something changes: place,
  turn, scale, visibility, colour, material, light and camera settings. Keys
  on colour and material are the object's own, not its parts'.
  A character goes along as a rig (UsdSkel): its bones as a `Skeleton`, the
  meshes that follow them with their weights, their shapes as `BlendShape`s,
  and one animation with a sample per frame, reaches, pins and formulas worked
  in. Bones that others only reach for stay behind. Modifiers before the skin
  are applied, and the mesh is bound as they leave it.
  A skin of the method `linear` bends there as here. One of `volume` is said to
  be `dualQuaternion`, which OpenUSD bends the same to a hair. Blender's import
  passes over that: tick Preserve Volume in the mesh's Armature modifier there,
  and it is the same too. A program that only knows the linear way is off, by as
  much as `leftOut` says, some 16 mm on a kicking figure. Set the skin's `method`
  to `linear` first, and look, if it is to be the same everywhere.
  Hair, fur and grass are `BasisCurves` with their colours, for each frame where
  they bend (see `omablend guide hair`).
  Cloth has its points and normals written out for each frame instead, and so
  has a mesh that bones and shapes can't tell: one with modifiers after its
  skin that come out visibly different, or that make other faces with a shape
  than without. `leftOut` says which and why. That is text, 50 to 80 bytes for
  each point and frame: a flag of 4,000 points that moves for 240 frames is some
  50 MB, where a character's bones take one or two. Lower its `detail` or
  shorten the scene's range before such an export. Blender goes on reading
  those points from the file, so leave it where it was imported from. A mesh
  whose faces aren't the same at every frame, as with a cut that moves through
  it, keeps those it has at rest, and `leftOut` names it.
  Letters that come one by one, and any recipe that only moves, turns and sizes
  whole pieces, are objects of their own in USD and `.glb` ("Title 1", "Title 2"),
  under the one they are of and with their own keys. Equal letters share a mesh.
  More than 8,000 pieces in a scene stay at rest, and `leftOut` says so.
  What varies over them by formulas is as it is once they are whole, also while
  they still move.
  Blender's import reads those of objects and cameras but not of lights,
  materials or visibility, keeps its own frame rate, and makes a USD sun
  four times too bright: divide its strength by 4 there. The environment
  isn't in the file, so a scene lit by it alone is dark there.
- `.usdc` is that same USD as a crate, the binary form: smaller than the text,
  and read without parsing it. Images still go in `textures` beside it, and
  `--json` reports it as the others do.
- `.usdz` is the same USD with its images in one file, to send to someone.
  Of either, `leftOut` in `--json` (and stderr) has a sentence for each kind
  of thing left out or changed, and for sheen and subsurface, which are kept
  as custom properties that other programs don't draw: read it before saying
  the scene is all there.
- `.stl` writes binary STL for printing: the whole scene as one solid,
  transforms baked in, turned Z up. One scene unit is one STL unit, which
  slicers read as a millimetre: give `--scale 1000` for a scene in metres.
  The result's `size` is how large it comes out.

What a material varies by formulas (`vary`) is worked out into pictures for the
file, in all but `.stl`. `leftOut` names what there was no room for, which
`omablend bake` can do at a size you choose.

An image that can't be read is left out of an export: stderr says which, and
`--json` lists them as `missingImages`.
