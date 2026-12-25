# Stacker

Animate a gripper that picks up three boxes one after the other and piles them
up, with [[Y|Z]] up. The animation runs from frame 1 to at most frame 240 at 24
frames a second. How it moves is up to you, within these rules.

- Three cubes stand on the floor ([[y = 0|z = 0]]) at frame 1, square to the
  axes, all with their middles at [[z = 0|y = 0]]: one of 0.6 at x = -2.4, one
  of 0.45 at x = -1.4 and one of 0.3 at x = -0.6.
- The gripper is two jaws, each a plain box 0.06 along X, 0.5 high and 0.3
  deep, that stay upright and level with each other, with their middles at
  [[z = 0|y = 0]], one to the left and one to the right of what they hold. At
  frame 1 and at the last frame they are open, with their middles 2.5 above the
  floor. Nothing that carries the jaws need be modelled.
- At the last frame the cubes stand in one pile with all their middles at
  x = 1.5, the largest on the floor, the 0.45 cube on it, the smallest on top.

At every frame, not only at some:

- A cube moves only while the jaws hold it: both jaws touch its sides, left and
  right, from before it leaves its place until it has come to rest, and it
  moves exactly along with them.
- A cube that isn't held stands still, on the floor or on the cube under it.
- Nothing goes into anything else, nor into the floor: not a jaw into a cube,
  nor a cube into another. Touching is fine.
- Nothing moves faster than 0.25 from one frame to the next, and nothing turns.

The jaws and the cubes are each one separate closed solid and keep their size.
There is nothing else. A floor, lights or a camera may be added but are not
judged.

Save the scene as `stacker.omablend` in your working folder.
