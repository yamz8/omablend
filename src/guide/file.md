# The scene file

Omablend is a small keyboard-driven 3D modeler. A scene is one `.omablend`
file: JSON listing objects, each with a name, the primitive it started as
(`kind`: cube, sphere, cylinder, cone, torus, plane, or `mesh` for one imported
from another tool), a position, a rotation (`[x, y, z]`, in
degrees), a scale, a colour, and its own polygon mesh. The three turns of a
rotation are made about the scene's own axes, which don't turn along: first
about Z (its roll), then about X (its tilt), then about Y (its heading). So a
tilted camera swings round with Y alone and its horizon stays level. The scene
is Y up, and a primitive at scale 1 is one unit across. To build or change a
scene, use `omablend edit` (`omablend guide operations`) rather
than writing this JSON by hand.

```json
{
  "format": "omablend",
  "version": 3,
  "objects": [
    {"id": "k7m2xq9d", "name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
     "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4"},
    {"id": "r3vt8hje", "name": "Wedge", "kind": "mesh", "position": [2, 0, 0],
     "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#b8bcc4",
     "mesh": "c4hrtw8s"}
  ],
  "meshes": {
    "c4hrtw8s": {"vertices": [[-0.5, -0.5, -0.5], [0.5, -0.5, -0.5], ...],
                 "faces": [[4, 5, 7, 6], [1, 0, 2, 3], ...]}
  }
}
```

An object's `id` is its own for good, whatever it is renamed to and wherever
it moves in the list. Anywhere an operation or an option names an object,
`"#k7m2xq9d"` is that one. Leave `id` out when writing a file by hand: it is
given one. Objects that name the same `mesh`, or the same `material` (a set of
colour and surface fields under `materials` at the root, in place of the
object's own), share it, and a change to it is a change to all of them.
`"mesh": {"copyOf": "c4hrtw8s"}` is a mesh of its own that is still like that
one. A mesh may also be written in the object itself, as
`"mesh": {"vertices": ..., "faces": ...}`.

Files from before version 3 open as they did. The first save over one keeps
it beside the new file as `<name>.version-2.omablend`, as an older Omablend
can't open the new one (`keptOld` in the result of `edit`).

The mesh is in the object's own space, before its transform. Each face lists
three or more vertex numbers, counting from 0, counter-clockwise as seen from
outside; quads and larger polygons are kept as they are. An object without a
`mesh` has its kind's primitive, and one is only written once its shape was
changed; a `mesh` object has no primitive and must carry its
mesh. A face that names a vertex that doesn't exist, or one vertex twice,
makes the file fail to open.

So does any value of the wrong type or out of the range given below: `check`
names the object, counted from 1, and the field.

A field Omablend doesn't know (`"metalic"`) doesn't stop a scene opening and
is kept in the file, but does nothing: `check`, `describe` and `edit` warn
about it and name the field it was probably meant to be.

An object may also have `"visible": false`: it is hidden in the window's
viewport, but is still part of the scene and of every export. Leave it out
for a visible object.

An object may be parented to another with `"parent": 0`, the parent's place
in `objects` counting from 0 (names needn't be unique); it may come before
its parent in the list. Its `position`, `rotation` and `scale` are still its
own place in the scene, not relative to the parent. Moving, turning or scaling
the parent, in the window or with `set`, writes its children's new places too:
scaling it makes them as much larger and spreads them about its position. To
change a parent and leave them as they are, give `set` `"alone": true`. Written
straight into the file a parent's new place carries nothing. A parent that isn't in the list, an
object its own parent, or parents that loop back make the file fail to
check. Leave it out for an object with no parent.

A scene may keep its objects in collections, named groups that can hold
others: `"collections": [{"id": "h7", "name": "House"}, {"id": "k2", "name":
"Kitchen", "parent": "h7"}]` beside `objects`, and `"collection": "k2"` on an
object, which is in one at most. A collection with `"visible": false` hides
everything in it, whatever each object says of itself. An id used twice, a
parent or a collection that isn't there, or collections that loop back make
the file fail to check. Prefer the operation `collection`, which sees to the
ids.

A scene may keep `rules` beside `objects`, each a promise checked after every
change: `{"id": "w4", "rule": "restsOn", "object": "k7", "with": "t8", "must":
true}`. Make them with the operation `rule`, not by hand.

An object's material is more optional fields, each left out for its
default:

- `"metallic"`: 0 (default) to 1, from plastic to metal.
- `"roughness"`: 0 to 1, from mirror to matte; 0.6 by default.
- `"emission"`: 0 (default) up to 1000, how strongly the object glows in its
  own colour; 1 is its colour at full strength.
- `"transmission"`: 0 (default) to 1, how much light goes through: 1 is clear
  glass, tinted by the object's colour (white for clear). Give it a low
  roughness, and render it with `--traced`, which bends light properly: the
  quick render bends it only a little, shows at most five panes behind one another,
  and gives it a grey shadow, or none where most of the light comes through.
  Glass copies that one object gives off as particles aren't seen through each other there.
- `"ior"`: how strongly glass bends light, 1 to 3: water 1.33, glass 1.5
  (default), diamond 2.4.
- `"shading"`: `"auto"` (default; faces meeting at under 40° are smoothed),
  `"flat"` (every face faceted) or `"smooth"` (smoothed across every edge). Edges
  marked in the flag attribute `sharp` stay sharp in both of the others.
- `"clearcoat"`: 0 (default) to 1, a layer of clear varnish on top with a
  glint of its own, and `"clearcoatRoughness"` 0 (default) to 1. Car paint is
  `"metallic": 0.6, "roughness": 0.4, "clearcoat": 1`.
- `"sheen"`: 0 (default) to 1, the soft light on the edges of cloth, with
  `"sheenRoughness"` (0.2 satin, 0.5 velvet and the default, 1 felt) and
  `"sheenColor"` (`"#ffffff"`). Give cloth a `roughness` near 1.
- `"subsurface"`: 0 (default) to 1, how much of the matte colour is light that
  goes in, wanders and comes out elsewhere, as in skin, wax, marble and milk.
  `"subsurfaceRadius"` is how far it goes between turns in scene units (0.1),
  so scale it with the object: about a tenth of its width for wax, a
  hundredth for a head. `"subsurfaceColor"` (`"#ffffff"`) is how far each
  colour goes of that: `"#ff5938"` for skin, where red goes farthest. The mesh
  must be closed; an open one, as a plane, has no inside and looks plain.

**Sheen and subsurface show only with `render --traced`** and in the window's
traced view: its material preview, `look` and the plain render draw the surface without them (`render --json` says so
in `warnings`). The clear coat shows in all but `look`'s plain views. Clear
glass (`transmission` 1) shows none of the three. None can be keyed.

Only objects with a mesh have a material: on a light or a camera these fields
make the file fail to check.

## Checking a file

`omablend check scene.omablend --json` validates the file and lists, after
`ok` and `warnings` (a field that does nothing, a mesh that is inside out), a line each,
its objects, each with its transform and colour; a mesh with its vertex and
face counts and its `metallic`, `roughness`, `emission` and `shading`; a
light with `light` (`strength`, `shadows`, and a spot's `angle`); a camera
with `camera` (`fov`, a `height` if it has no perspective, and `active` for the one that renders); an object
with modifiers with `modifiers` (each with `enabled` spelled out) and
`evaluated` (`vertices` and `faces` with the modifiers applied, and `cut`
when a limit stopped the copies or the levels), its own `vertices` and `faces` being
the mesh's before them; a child
with `parent`, its parent's place in the list; one in a collection with
`collection`, its id in `collections`; an animated object with
`tracks` (each `channel`, its number of `keys`, and the `first` and
`last` keyed frames); and the scene's `render` settings and `animation`
(`first`, `last`, `fps`, how many objects are animated as
`animatedObjects`, and all their `keys`). Objects are listed at rest. A
problem names the object by its number, counting from 1.
