# Staircase

Make a straight staircase of ten steps on the floor (y = 0), with Y up.

- Every step is 1.0 wide along X (from x = -0.5 to x = 0.5), rises 0.18 above
  the one before it, and is 0.28 deep along Z.
- The first step's front edge is at z = 0 and the stairs climb towards -Z, so
  step n's tread (its flat top) is at height 0.18 × n and runs from
  z = -0.28 × (n - 1) to z = -0.28 × n. The tenth step's tread is at 1.8 and
  ends at z = -2.8.
- The staircase is solid: there is no gap anywhere between a tread and the
  floor.

Nothing else stands on or beside the stairs. A floor, lights or a camera may
be added but are not judged.

Save the scene as `staircase.omablend` in your working folder.
