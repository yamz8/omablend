# Open-air theatre

Build an open-air theatre of 14 curved rows round a stage, standing on the
floor ([[y = 0|z = 0]]), [[Y|Z]] up. The stage's middle is at the origin and the
audience sits on the [[+Z|-Y]] side. Angles are measured round the origin, seen
from above, from the centre line, which runs from the origin straight along
[[+Z|-Y]].

- The stage is a round disc 6.0 across and 0.4 high, standing on the floor.
- Row 1 is on the floor. The seats of row r are on a circle of radius
  4.0 + 0.9 x (r - 1) round the origin.
- Each row from 2 to 14 stands on a tier of its own: one solid ring segment
  from the floor up to 0.3 x (r - 1), reaching from 0.45 in front of the row's
  circle to 0.45 behind it, and from -75 to +75 degrees. Its curved sides may be
  made of straight pieces, each at most 2.5 degrees.
- Row r has places for 12 + 2 x (r - 1) seats, spread evenly by angle with the
  first at -70 degrees and the last at +70. But an aisle is left free up the
  middle: every place less than 5 degrees from the centre line stays empty, and
  the others do not move.
- A seat is a block 0.5 wide, 0.45 high and 0.5 deep, standing on its tier (or
  the floor) with its middle on the row's circle, turned to face the origin.
  On top of it, level with its rear face, stands its back, a board 0.5 wide,
  0.5 high and 0.08 thick. The seat and its back are two separate closed
  solids.
- The seats and backs of odd rows are red, `#8c1c1c`, and those of even rows
  blue, `#1c2f5c`, as plain colours (sRGB hex) without images.
- A camera, the one that renders, shows what someone sees who stands in the
  aisle at row 14: it is on the centre line on row 14's circle, 1.6 above that
  row's tier, and looks straight at the middle of the stage's top.

There is nothing else. A floor or lights may be added but are not judged.

Save the scene as `theatre.omablend` in your working folder.
