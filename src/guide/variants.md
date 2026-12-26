# omablend variant

To try something without touching the scene, or several ideas at once, each by
an agent of its own, make variants: copies kept beside the scene and taken back
whole or in part.

```bash
omablend variant new room.omablend cosy --note "Warmer, closer together"
omablend edit room.variants/cosy.omablend --ops ops.json   # a scene like any other
omablend variant list room.omablend                        # each with what it changed
omablend variant look room.omablend compare.png            # all side by side
omablend variant diff room.omablend cosy                   # what taking it would change
omablend variant take room.omablend cosy --only Lamp --only Sofa
omablend variant drop room.omablend cosy                   # to the trash
```

- `look` takes `--size 512x512` and `--no-labels`, which leaves the outlines
  out too. What was added, moved or reshaped is outlined, things that belong
  together by one box; what only looks different is left for the picture to show.
- The scene may be worked on meanwhile. Taking keeps what each side alone
  changed since the variant was made, field by field: a chair the person moved
  and the variant coloured is both. New objects keep their ids.
- Where both changed one thing nothing is done, and `conflicts` lists each
  `{"id", "name", "field"}`. Ask the person whose to go by, then add
  `--prefer variant` or `--prefer scene`.
- Of a walk put on the `ground`, what it was before goes with its keys. Where the
  merged keys are some of one version and some of the other it is forgotten, and
  `ungrounded` lists whose: take that object whole from one of them instead.
- A take that would break a rule that must hold is refused, as an edit is.
- `--only` takes those objects, their collections and the rules about them, not
  the scene's settings. Name an object as the variant has it, or, for one the
  variant removed, as the scene had it.
- `variant update` brings the scene's later changes into the variant.
- With the scene open in a window, taking is one step there, shown like any edit.

The person can compare them live and choose with `V` in the window, also while
you are still working on them.

Offer variants when a request can be read several ways ("make it cosier"): make
two or three, show the picture, and take what the person chooses.
