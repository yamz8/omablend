#!/usr/bin/env python3
"""Rebuilds the describe-shaped fixtures in bench/tests/fixtures from bench/tests/scenes.

Each scene's name starts with the task it is for (see TASK_OF). A task with no
per-frame checks gets one file, fixtures/<scene>.json; one with per-frame checks
gets a directory, fixtures/<scene>/, holding default.json and frame-<n>.json for
every frame its checks read. They are made with the stand-in for describe
(bench/tools/standin_describe.py), so this needs build/omablend; the tests then
read only the JSON and need nothing built.

    python3 bench/tests/make_fixtures.py
"""

import json
import os
import shutil
import sys

TESTS = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(TESTS)
sys.path.insert(0, BENCH)
sys.path.insert(0, os.path.join(BENCH, "tools"))
import score  # noqa: E402
import standin_describe  # noqa: E402

TASK_OF = {"table": "table", "dining": "dining-set", "product": "product-shot", "bounce": "bouncing-ball",
           "turntable": "turntable", "snowman": "snowman", "house": "house", "staircase": "staircase"}


def frames_needed(task):
    frames = set()
    for c in task["checks"]:
        for f in score.frames_of(c.get("frames", c.get("frame"))):
            if f is not None:
                frames.add(f)
    return sorted(frames)


def main():
    out = os.path.join(TESTS, "fixtures")
    os.makedirs(out, exist_ok=True)
    omablend = os.environ.get("OMABLEND", standin_describe.DEFAULT_OMABLEND)
    for name in sorted(os.listdir(os.path.join(TESTS, "scenes"))):
        stem = name[:-len(".omablend")]
        task = score.load_task(TASK_OF[stem.split("-")[0]])
        scene = os.path.join(TESTS, "scenes", name)
        frames = frames_needed(task)

        def dump(path, frame):
            data = standin_describe.describe(scene, frame, omablend)
            data["file"] = "scenes/" + name  # keep the fixtures free of this machine's paths
            with open(path, "w") as f:
                json.dump(data, f, separators=(",", ":"))
                f.write("\n")

        if frames:
            folder = os.path.join(out, stem)
            shutil.rmtree(folder, ignore_errors=True)
            os.makedirs(folder)
            dump(os.path.join(folder, "default.json"), None)
            for f in frames:
                dump(os.path.join(folder, "frame-%d.json" % f), f)
        else:
            dump(os.path.join(out, stem + ".json"), None)
        print(stem)


if __name__ == "__main__":
    main()
