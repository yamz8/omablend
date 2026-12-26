# Rendering: pictures, sequences and videos

To render: `omablend render scene.omablend out.png --json` draws the active
camera's view at the scene's render size (or `--size 640x360`), with each
object's material (metal reflecting the studio image, emission glowing),
shadows, ambient occlusion and antialiasing and without hidden objects, and
writes the PNG atomically. It needs a GPU, which it reaches through an X
display (XWayland on a Wayland desktop), so `DISPLAY` must be set; where Qt
can only draw in software (no GPU or display, or `QT_QUICK_BACKEND=software`)
it fails saying so, and a scene with no camera fails too. Look at the PNG to
check the framing.

`--camera Name` renders from another camera than the active one, in every
frame, also where the scene cuts to others (`cutsPassedOver` counts them). `--region
0.5,0.25,0.2,0.2` renders that part of the picture alone (left, top, width and
height, from 0 to 1 from the top left) as large as the size allows, so a fifth
of it comes out five times as fine: use it to look closely at one thing without
moving the camera. The JSON's `detail` is how many times as fine. Both work with
`--traced`, for frames and video, and for `edit --picture`.

An animated scene renders the frame it opens on (its first). To render
another, or the animation:

- `omablend render scene.omablend out.png --frame 12` renders frame 12 to
  `out.png`.
- `omablend render scene.omablend shot.png --frames` renders every frame of
  the scene's range, a PNG each, named after the output with the frame
  number padded to four digits: `shot-0001.png`, `shot-0002.png`, and on
  (frame 0 is `shot-0000.png`). `--frames 10-20` renders that range instead,
  `--frames 1,40,90` those frames, and `--frames 1-216/24` every 24th from 1:
  check the timing of a film on a few frames before rendering all of it.
- `omablend render scene.omablend shot.mp4` (or any output with `--video`)
  renders the range (all of it, or `--frames A-B`) and encodes it with
  `ffmpeg` to an H.264 MP4 in yuv420p at the scene's fps, an odd size padded
  by a pixel; a transparent background is laid over the render's
  `background` colour. The frames go to a temporary folder and are removed,
  unless `--keep-frames`, which keeps them beside the video as
  `shot-0001.png` and on.

These print progress on stderr, a line per frame. `--json` gives `first`,
`last`, `frames` (how many), `rendered` (which, for a list or a step), `fps`, `width`, `height`, `camera`, `cameras` (in turn, when it cuts between them), `pattern`
(a sequence) or `mp4` (a video), and `written`, every file written. Before
drawing anything they refuse a range that is backwards or outside 0 to
100000, a scene with no camera, a video with no `ffmpeg` on `PATH`, and an
output folder that can't be written; then, as for one image, a machine with
no GPU. A run that fails leaves none of its files behind (a killed one
may leave its frames).

## Ray traced

For a final picture, add `--traced`: light bounces between surfaces, glowing
objects light what is near them, shadows soften with distance, metal reflects
the scene and glass (`transmission`) bends what is behind it. It needs no GPU
and no display, only processor time. Check composition with `look` or a plain
render first (indoors a plain render only evens out how much light comes in,
and says `Indoors:`), preview with `--traced --seconds 5 --size 640x360`, and finish
with `--traced --samples 256`. Add `--estimate` first for a long one: it writes
nothing and says about how long it would take, from a few samples of up to three
frames. While it renders, stderr says how much is left. Light adds up as it bounces, so a
closed or pale room comes out brighter than in the plain render: read the
exposure line again. Its JSON adds `"traced": {"samples", "seconds", "noise", "denoised"}`,
and `"shutter"` in that when the scene has motion blur; a plain render has
`"motionBlur": {"shutter", "moments", "pixels"}` for a frame that is blurred.

The quick render's metal mirrors only what is all around the scene, the
studio or its sky, and none of the objects near it. So beside a bright floor
or wall it is darker there than in the traced render; the metal is the same.
Where a normal map leans the surface some 70 degrees or more from the eye, or
away from it, as in a baked groove, the quick render mirrors the surroundings
over it: grey, and more so the smoother it is. The traced render has it dark, as
it should be, and the map isn't at fault.

**What is that in the picture?** Add `--passes` to a traced render and it
writes `out.exr` beside `out.png`; then ask by pixel, from the top left:

    omablend render scene.omablend out.png --traced --passes --samples 16 --json
    omablend pixel out.exr 320,180 410,95 --json

Each pixel has its `object` (`index`, `name`, `id`, or null), `material`,
`position` in the scene, `normal`, `depth` ahead of the camera, `albedo` and
`light`. The render's own `passes` lists every object in view with its `box`
(x, y, width, height) and `pixels`, which tells what is hidden, tiny or cut
off by the edge. Glass answers for itself, not for what is behind it. The
`.exr` holds R G B A and the layers `albedo`, `normal`, `position`, `depth`,
`objectId` (place in the list + 1, 0 for nothing) and `materialId`, for Blender
or a compositor. Sequences and videos get one per frame.
