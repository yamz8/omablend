# Things that fall: simulate and drape

`simulate` lets objects fall, hit each other and come to rest as solid things,
and writes what they did as ordinary keys, so renders, exports and motion blur
need nothing more. A wall of blocks and a ball thrown at it:

```json
[{"op": "simulate", "objects": [{"collection": "Wall"}, "Ball"],
  "made": {"Ball": "metal", "all": "wood"}, "speed": {"Ball": [9, 2, 0]}}]
```

- Put things where they start, in scene units as metres: at ten times the size
  they fall as slowly as something huge does. Leave them clear of each other
  or just touching; what is in something else is pushed out, and named.
- What isn't in `objects` stands still, or goes where its own keys take it and
  pushes what it hits. Without a floor, things fall for ever (`fellOff`).
- Children go with their parent as one body. A chair of several parts must be
  parented, or it falls to pieces.
- **Read the lines it prints:** how many are at rest at the end, what still
  moves (a later `to`, or a longer scene), what fell off, what never moved.
- What moves hits things as if its hollows were filled (`hollowsFilled`); what
  stands still has its true shape, so balls stay in a bowl. A cup that must
  catch something while it moves is best made of several closed parts.
- Do it again after changing anything: keys from `from` on are replaced. The
  same scene gives the same result each time.

`drape` lets a mesh, most often a plane, fall as cloth until it lies still, and
keeps that shape as its mesh. It is no animation:

```json
[{"op": "add", "kind": "plane", "name": "Tablecloth", "position": [0, 0.78, 0], "scale": [2.1, 1, 1.5]},
 {"op": "drape", "object": "Tablecloth"}]
```

- Start it just above what it is to lie on and clear of everything; it is cut
  finer by itself (`detail`). It takes some 10 seconds, more with a high detail.
- `pins` keep points where they are: `[[-0.5, 2, 0], [0.5, 2, 0]]` hangs a
  curtain or a flag by its corners.
- `throughOthers` or `throughItself` in the result mean it isn't clean: look
  closely there, and try a higher `detail` or `thickness`.
- Drape after `simulate`, with `frame` the last one, to lay cloth on what fell.
