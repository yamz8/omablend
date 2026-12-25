# Spiral stair

Build a spiral stair, standing on the floor ([[y = 0|z = 0]]) and winding round
the origin, [[Y|Z]] up. Every tread, baluster and other part named here is a
separate closed solid; parts may touch.

- A round column 0.3 across and 3.4 tall stands on the floor at the origin.
- There are 16 treads. Each is a flat board 1.0 long, 0.28 wide and 0.05
  thick, level, with its length pointing straight out from the column's axis:
  it starts at the column's surface, 0.15 from the axis, and ends 1.15 from
  it. The first tread points along +X and its top is 0.2 above the floor. Each
  tread after it is 0.2 higher and turned 22.5 degrees further, so that the
  stair climbs anticlockwise as seen from above.
- On each tread stands one round upright baluster 0.04 across. Its axis is on
  the tread's centre line, 0.06 in from the tread's outer end. Its foot is on
  the tread's top.
- One handrail, a single round tube 0.06 across, runs over the balusters. Its
  centre line starts right above the first baluster and ends right above the
  last, always 0.95 above the slope the treads climb: over each baluster it is
  0.95 above that tread's top, and in between it climbs and turns steadily,
  keeping the same distance from the axis. Every baluster ends at the
  handrail's centre line, so it reaches into the rail and does not come out
  above it.
- A landing, 1.2 square and 0.1 thick, continues the stair: it lies where a
  17th tread would come, its top one rise above the last tread. Its middle is
  on the line such a tread's centre line would have, its nearest edge touches
  the column's surface and its sides are square to that line.

There is nothing else. A floor, lights or a camera may be added but are not
judged.

Save the scene as `spiral-stair.omablend` in your working folder.
