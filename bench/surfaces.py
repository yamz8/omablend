"""The colours of a finished scene's surfaces, seen straight on, the same way for both programs: arms/surface_views.py
says how. A scene of Omablend's goes through its own .glb, pictures and all. Needs Blender for either."""

import json
import os
import subprocess
import tempfile

import neutral

BENCH = os.path.dirname(os.path.abspath(__file__))


def views(work, asked):
    """A list of rows from the top for each view asked for, each a list of (r, g, b) in sRGB, or None where nothing is."""
    d = work._describer
    path, blender = os.path.abspath(d.scene), d.blender or neutral.DEFAULT_BLENDER
    with tempfile.TemporaryDirectory() as tmp:
        ask, out, scene = (os.path.join(tmp, n) for n in ("ask.json", "out.json", "scene.glb"))
        with open(ask, "w") as f:
            json.dump({"views": asked}, f)
        args = [blender, "--background", "--factory-startup", "-y"]
        after = [out, ask]
        if path.endswith(".blend"):
            args.append(path)
        else:
            run([d.omablend or neutral.DEFAULT_OMABLEND, "export", path, scene], scene)
            after.append(scene)
        run(args + ["--python-exit-code", "3", "--python", os.path.join(BENCH, "arms", "surface_views.py"), "--"] + after, out)
        with open(out) as f:
            got = json.load(f)["views"]
    made = []
    for v in got:
        n, c = v["pixels"], v["colors"]
        made.append([[None if c[3 * (y * n + x)] < 0 else tuple(c[3 * (y * n + x):3 * (y * n + x) + 3]) for x in range(n)] for y in range(n)])
    return made


def run(args, wanted):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=600)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise neutral.Unreadable("could not run %s: %s" % (args[0], e))
    if not os.path.exists(wanted):
        raise neutral.Unreadable("%s made nothing of the scene: %s" % (args[0], (result.stderr.strip() or result.stdout.strip())[-400:]))
