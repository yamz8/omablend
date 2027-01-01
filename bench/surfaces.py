"""What Blender sees of a finished scene that the neutral form hasn't, the same way for both programs: the colours of
its surfaces (arms/surface_views.py) and its hair (arms/strands.py). A scene of Omablend's goes through the file it
exports for other programs. Needs Blender for either."""

import json
import os
import subprocess
import tempfile

import neutral

BENCH = os.path.dirname(os.path.abspath(__file__))


def views(work, asked):
    """A list of rows from the top for each view asked for, each a list of (r, g, b) in sRGB, or None where nothing is."""
    made = []
    for v in through_blender(work, "surface_views.py", "glb", json.dumps({"views": asked}))["views"]:
        n, c = v["pixels"], v["colors"]
        made.append([[None if c[3 * (y * n + x)] < 0 else tuple(c[3 * (y * n + x):3 * (y * n + x) + 3]) for x in range(n)] for y in range(n)])
    return made


def hair(work, frame=None):
    """How many strands there are, and some of them as their points from the root on, in the world."""
    got = through_blender(work, "strands.py", "usdc", None, str(work.scene.first if frame is None else frame))
    return got["count"], got["strands"]


def through_blender(work, script, kind, asked, *more):
    d = work._describer
    path, blender = os.path.abspath(d.scene), d.blender or neutral.DEFAULT_BLENDER
    with tempfile.TemporaryDirectory() as tmp:
        ask, out, scene = (os.path.join(tmp, n) for n in ("ask.json", "out.json", "scene." + kind))
        if asked is not None:
            with open(ask, "w") as f:
                f.write(asked)
            more = (ask,) + more
        args, after = [blender, "--background", "--factory-startup", "-y"], [out, *more]
        if path.endswith(".blend"):
            args.append(path)
        else:
            run([d.omablend or neutral.DEFAULT_OMABLEND, "export", path, scene], scene)
            after.append(scene)
        run(args + ["--python-exit-code", "3", "--python", os.path.join(BENCH, "arms", script), "--"] + after, out)
        with open(out) as f:
            return json.load(f)


def run(args, wanted):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=600)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise neutral.Unreadable("could not run %s: %s" % (args[0], e))
    if not os.path.exists(wanted):
        raise neutral.Unreadable("%s made nothing of the scene: %s" % (args[0], (result.stderr.strip() or result.stdout.strip())[-400:]))
