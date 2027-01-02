# Many small things: `particles`

`particles` has an object give off sparks, rain, snow, dust, embers, confetti,
leaves, smoke or a swarm. Only these settings are in the file: where each one is
at a frame is worked out from them, the same every time, whichever frame is
asked for first. Lengths are scene units, taken as metres, times are seconds,
and `from` and `to` are frames. Said again, it changes only what is given.

Sparks off a grinder, that bounce on the floor and fade:

```json
[{"op": "add", "kind": "sphere", "name": "Contact", "position": [0, 1, 0], "scale": 0.02},
 {"op": "particles", "object": "Contact", "emitFrom": "point", "showEmitter": false, "rate": 1500, "life": 0.9,
  "direction": [1, 0.35, 0], "cone": 14, "speed": 7, "speedSpread": 0.5, "drag": 0.6, "over": ["Floor"], "bounce": 0.35,
  "look": "streak", "size": 0.006, "streak": 0.02, "glow": 12, "colorOverLife": ["#fff1c9", "#ffb347", "#ff4a12"], "glowOverLife": [1, 0.8, 0]}]
```

Rain from a plane high above, already falling when the scene begins, with
splashes where it hits:

```json
[{"op": "particles", "object": "Cloud", "showEmitter": false, "rate": 2500, "from": -40, "direction": [0, -1, 0], "speed": 8,
  "speedSpread": 0.1, "life": 3, "over": ["Ground", "Car"], "onHit": "die", "look": "streak", "size": 0.004, "streak": 0.015,
  "color": "#dfe9f2", "transmission": 0.7,
  "splash": {"count": 4, "speed": 1.2, "cone": 50, "life": 0.35, "size": 0.006, "transmission": 0.7, "color": "#dfe9f2"}}]
```

| for | what does it |
| --- | --- |
| snow | a plane above; `gravity` 1, `drag` 8, `turbulence` 0.4, `turbulenceSize` 1.5, `look` "ball" (seen near, "flake"), `onHit` "stick" |
| leaves in wind | `copies` of a leaf, `drag` 3, `wind` [2, 0, 0.5], `turbulence` 1, `spin` 0.8 |
| confetti | `count` 600, `life` 4, `look` "square", `colors` [...], `speed` 6, `cone` 35, `drag` 2.5, `spin` 2 |
| embers | `gravity` -0.15, `turbulence` 0.6, `size` 0.012, `glow` 15, `glowOverLife` [1, 0.7, 0] |
| smoke | `look` "puff", `gravity` -0.1, `turbulence` 0.3, `sizeOverLife` [0.3, 1, 1.8], `opacityOverLife` [0, 1, 0.4, 0] |
| dust in light | `emitFrom` "volume" of a box, `gravity` 0, `speed` 0, `turbulence` 0.05, `from` long before the start |
| a swarm | `copies`, `ahead` true, `gravity` 0, `turbulence` 1.5, `drag` 2 |

**Where they leave.** Over the `surface`, in the `volume` or at the `point` that
is the object's own origin. Out of a surface they go along its normal, and else
every way; `direction` is in the object's own axes, and `cone` is how many degrees
off it they may go. `where` names a painted attribute that says how thickly, and
`part` a material. An emitter that is itself nothing to see gets `showEmitter`
false. When it moves or bends they leave from where it is, with `inherit` of its
speed.

**How many.** `rate` a second for as long as the scene goes, or a `count`: all at
frame `from`, or spread until `to`. About rate x life are alive at once, at most a
million of one set; more are left unborn, and the line it prints says so.

**How they go.** `drag` is how strongly the air takes them along, so they fall no
faster than 9.81 x `gravity` / `drag`: for snow at 1.2 a second, 8. With `wind` or
`turbulence` and no `drag` given it is 1.

**What they hit** is only what `over` names, moving and bending things too. They
`bounce`, `stick` and are carried along, or `die`. `splash` is born where one hits,
`burst` where one is gone, `trail` along its way; each is settings of its own, and
hits what the first ones do.

**The look.** `size` is from side to side. `copies` wear their object's materials;
hide that object, and turn it so that its +Z is ahead if they are to go `ahead`.
Lists over life, as `sizeOverLife`, are spread evenly from birth to end.

**Check it.** The operation prints how many are alive at the frame, how fast they
are, where, and how many hit; `describe` has the same as `now`, and `--frame 80`
asks about another. None alive, none hitting what they should, or all of them far
below the floor are seen there, before any picture is.

**Seeing it.** `look` and `render` draw all of them, up to four million in a scene,
and fewer copies of a thing with many triangles; the window draws 200,000 of each
set. Where there are more, some stand for all: denser smoke, larger drops, so that
about as much is covered. `render` and `look` say so with the numbers, and
`describe` has `drawnInRender` and `drawnInWindow`. `render --traced` draws all,
lights the scene by those that glow, lets light into smoke. With a `shutter` both
renders blur them along their way. In the plain one glowing ones light nothing, and
smoke casts no shadow.

What hits something is worked out from the start, so the first look at a late frame
of a hundred thousand takes some seconds, and of a million a minute or so; the ones
after it are quick. Traced smoke takes longer the more puffs lie over each other.
Exports leave particles out.
