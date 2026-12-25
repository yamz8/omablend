# Mantel clock

Build a mantel clock standing on the floor ([[y = 0|z = 0]]), [[Y|Z]] up, its
front facing [[+Z|-Y]]. It shows the time 10:08:37, every hand standing exactly
where it stands on a real clock at that moment: hands move steadily, not in
jumps.

Every part named here is a separate closed solid. Parts may touch but not go
into each other, except where hands and pins meet on the dial's axis.

- The case is a plain box 1.2 wide, 1.4 high and 0.5 deep, centred on the
  origin seen from above. It stands on four balls 0.12 across, one under each
  corner, whose middles are 0.1 in from the case's sides, front and back; so
  the case's underside is 0.12 above the floor.
- The dial is a round disc 0.9 across and 0.02 thick lying against the case's
  front, its middle 0.9 above the floor.
- A round ring, the bezel, 1.0 across outside and 0.9 inside, runs round the
  dial. It lies against the case's front and is 0.08 deep.
- On the dial's front lie 12 hour marks, plain bars 0.01 thick, each pointing
  at the dial's middle. They are 0.08 long and 0.02 wide, those at 12, 3, 6 and
  9 are 0.04 wide, and their outer ends are 0.42 from the dial's middle.
- Three hands, plain bars each with one end's middle exactly on the dial's
  axis, lie flat, parallel to the dial and in front of the marks: the hour hand
  nearest the dial, then the minute hand, then the second hand, not touching
  each other. The hour hand is 0.26 long and 0.04 wide, the minute hand 0.38
  long and 0.025 wide, the second hand 0.4 long and 0.01 wide. Each is between
  0.004 and 0.01 thick.
- A round glass 0.9 across and 0.01 thick closes the bezel, its front level
  with the bezel's front, with all the hands behind it.

Looks, as plain colours without images (sRGB hex):

- case: wood brown `#6b4226`, not metal, roughness between 0.3 and 0.7;
- balls and bezel: brass, `#b08d57`, fully metallic, roughness at most 0.35;
- dial: `#f2efe6`, not metal, roughness at least 0.4;
- marks, hour hand and minute hand: `#141414`, not metal;
- second hand: `#c0201c`, not metal;
- glass: colourless (white) and fully transmitting light, roughness at most
  0.05.

There is nothing else. A floor, lights or a camera may be added but are not
judged.

Save the scene as `mantel-clock.omablend` in your working folder.
