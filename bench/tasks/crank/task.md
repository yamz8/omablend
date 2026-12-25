# Crank and piston

Animate a crank driving a piston, which pushes a block along, with [[Y|Z]] up.
Seen from the front, looking along [[-Z|+Y]], X runs to the right. The
animation runs from frame 1 to frame 97 at 24 frames a second.

- A pin, a round bar 0.12 across and 0.3 long lying along [[Z|Y]], goes round
  the crank's axis, which runs along [[Z|Y]] through <<0, 1, 0>>. The pin's
  middle keeps 0.4 from that axis. At frame 1 it is straight to the left of the
  axis, at <<-0.4, 1, 0>>; it goes round clockwise as seen from the front, at a
  perfectly even speed, one turn every 48 frames, so frame 97 looks like
  frame 1.
- A connecting rod, a box 1.5 long, 0.1 wide and 0.06 thick (along [[Z|Y]]),
  is rigid. The middle of one of its ends is always exactly at the pin's
  middle, the middle of its other end always exactly at the piston's middle.
- The piston is a box 0.5 along X, 0.4 high and 0.4 deep, that never turns. Its
  middle slides along the line [[y = 1, z = 0|y = 0, z = 1]], to the right of
  the crank, and is where the rod puts it.
- A block 0.4 along X, 0.4 high and 0.4 deep stands in the piston's way, its
  middle also at height 1 and at [[z = 0|y = 0]], on a rail that need not be
  modelled. Its left side is at x = 1.7 until the piston's right side reaches
  it. From then on the piston pushes it along, the two sides touching, and when
  the piston draws back the block stays where it was pushed to, for the rest of
  the animation.

It has to be right at every frame, not only at some. The pin, the rod, the
piston and the block are each one separate closed solid and keep their size and
shape. (The pin and the rod's ends go into the parts they join.) There is
nothing else. A floor, lights or a camera may be added but are not judged.

Save the scene as `crank.omablend` in your working folder.
