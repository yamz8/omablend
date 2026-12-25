# Archway

Make a wall with an arched doorway through it, standing on the floor
([[y = 0|z = 0]]), with [[Y up|Z up]].

- The wall is a solid block 4.0 long along X, 3.0 tall and 0.4 thick along [[Z|Y]],
  centred on the origin across the floor: x from -2 to 2, [[z|y]] from -0.2 to 0.2.
- The doorway goes right through the wall in its middle. It is 1.2 wide
  (x from -0.6 to 0.6), with straight upright sides from the floor up to
  height 1.6, and a round arch on top: a half circle of radius 0.6 centred at
  [[(x, y)|(x, z)]] = (0, 1.6), so the doorway's top is at 2.2. It is open down to the
  floor, with no step.
- Everything else in the block is solid wall. The arch's curve may be made of
  straight pieces or small steps, as long as it stays within 0.03 of the half
  circle.

The wall is judged by its shape alone. It may be one mesh or several pieces
that touch or overlap, as long as each piece is a closed solid (a surface with
no gaps in it, as every primitive is).

A floor, lights or a camera may be added but are not judged.

Save the scene as `archway.omablend` in your working folder.
