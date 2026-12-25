# Turntable

Make a turntable animation: the camera goes once around an object, with [[Y up|Z up]].

- A floor: a flat surface at least 6 by 6, centred on the origin, its top at
  [[y = 0|z = 0]].
- The object: a square column 0.6 by 0.6 and 1.5 tall standing on the floor at
  the origin, with a ball 0.8 across resting on top of it, centred above it.
- At least one light.
- The animation runs from frame 0 to frame 96 at 24 frames a second.
- Over those frames the camera goes once around the object, about the vertical
  line through the origin, at a steady speed and at an unchanging distance and
  height, so that frame 96 looks the same as frame 0 and the animation loops.
- At every frame the whole object (column and ball) is inside the picture.
  Keep the render size at its default, 1920 × 1080.

Save the scene as `turntable.omablend` in your working folder.
