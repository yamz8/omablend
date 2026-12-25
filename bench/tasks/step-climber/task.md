# Step climber

Animate a four-legged animal that walks up three steps, with [[Y|Z]] up. The
animation runs from frame 1 to at most frame 192 at 24 frames a second. What
animal it is, how it is made to move and how it walks are up to you, within
what follows.

**The steps.** The floor is at [[y = 0|z = 0]]. Three steps rise from it along
+X, solid down to the floor and 1.6 wide along [[Z|Y]], centred on
[[z = 0|y = 0]]. The first has its top at 0.12 and begins at x = 1.4, the second
has its top at 0.24 and begins at x = 1.9, the third has its top at 0.36, begins
at x = 2.4 and ends at x = 4.4. The steps don't move.

**The animal at frame 1.** It stands on the floor facing +X, its four legs
straight and upright. Their middle lines are at x = 0 for the hind legs and
x = 0.9 for the front legs, [[z|y]] = 0.2 and -0.2. Up to a height of 0.8 the
legs are all there is of it, each on its own: round or nearly so, 0.08 to 0.2
thick, with the ankle at height 0.1, the knee at 0.42 and the hip at 0.76. Below
the ankle is a foot with a flat sole on the floor, 0.1 to 0.24 long and 0.08 to
0.2 wide. Above 0.8 are a trunk over all four legs, and a head in front of the
front legs that is its highest point.

**The end.** At the last frame it stands with all four feet on the third step.

At every frame:

- The animal is one single closed skin, with no other parts. The skin only
  bends: it has the same points and faces at every frame, and what it encloses
  changes by no more than 12%. It has at most 5,000 points, as rendered: a skin
  with many more can't be read, and earns nothing.
- A foot either stands or is in the air. It stands whenever any of its sole is
  within 0.01 of the floor or the step under it; then all of its sole is, and it
  stays where it is, moving no more than 0.004 to the next frame at which it
  still stands.
- At least two feet stand.
- Nothing of the animal goes into the floor or a step by more than 0.01.
- The legs keep their length: from ankle to knee and from knee to hip, measured
  between the middles of the leg there, changes by no more than 4% from frame 1.
- No leg is pinched: at the ankle, the knee, the hip and between them, the skin
  round it encloses at least 65% of the cross-section it had there at frame 1.
- No leg goes into another.
- Nothing jumps: no point of the skin moves more than 0.12 from one frame to the
  next, and how far and which way it moves changes by no more than 0.06 from one
  frame to the next.

Each knee bends by at least 25° at some frame.

There is nothing else. A floor, lights or a camera may be added but are not
judged, and neither are colours.

Save the scene as `step-climber.omablend` in your working folder.
