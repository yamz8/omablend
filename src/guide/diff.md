# omablend diff

`omablend diff before.omablend after.omablend` says what is different between
two versions: added (`+`), removed (`-`) and changed (`~`) objects with each
value before and after, and first the contacts broken and overlaps made (`!`).
Of an animation it says, channel by channel, which keys moved and how far, and
the frames of those added, removed or changed: "position: 88-200 12 later (5
keys); changed 40".
Objects are matched by their ids, so a renamed one is the same. Copy the scene
before a large change to compare with after it. What moved the same way is
compared as one piece, so moving a large assembly costs little; when more
things still lie near each other than it measures (6,000 pairs), those that
matter most are compared and `notCompared` counts the rest. `omablend diff
scene.omablend` alone compares a scene open in the window, the person's
unsaved work included, with its saved file. `--json` gives the same with every
value. `--picture change.png` draws both side by side, as for `edit`, from the
sides in `--views front,camera` when given.
