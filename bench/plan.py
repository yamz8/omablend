#!/usr/bin/env python3
"""Lay out a comparison: every run's folder and prompt, in the order to run them.

    plan.py <label> --tasks crank,library --surfaces tools,blender --runs 3 [--root /tmp/omablend-bench]
            [--model <id>] [--seed 1]

Makes <root>/<label>/<surface>-<task>-<run>/ with its wrapper beside it (prompt.py), <...>.prompt.txt with the
prompt, and <root>/<label>/plan.md: the runs in order, each with the command that records it. The surfaces of one
task and round follow one another, in an order drawn anew each time, so that a change in the model's service
during the session falls on both. Starts no agent. See bench/run.md.
"""

import argparse
import json
import os
import random
import subprocess
import sys

BENCH = os.path.dirname(os.path.abspath(__file__))


def saved_as(task, surface):
    """The file the task tells the agent to save."""
    with open(os.path.join(BENCH, "tasks", task, "checks.json")) as f:
        start = json.load(f).get("start")
    name = start["as"] if start else task + ".omablend"
    return name.replace(".omablend", ".blend") if surface == "blender" else name


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("label")
    p.add_argument("--tasks", required=True)
    p.add_argument("--surfaces", default="tools,blender")
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--root", default="/tmp/omablend-bench")
    p.add_argument("--model", default="")
    p.add_argument("--seed", type=int, default=1)
    args = p.parse_args()
    folder, rng, lines = os.path.join(args.root, args.label), random.Random(args.seed), []
    os.makedirs(folder, exist_ok=True)
    for run in range(1, args.runs + 1):
        tasks = args.tasks.split(",")
        rng.shuffle(tasks)
        for task in tasks:
            surfaces = args.surfaces.split(",")
            rng.shuffle(surfaces)
            for surface in surfaces:
                name = "%s-%s-%d" % (surface, task, run)
                work = os.path.join(folder, name)
                made = subprocess.run([sys.executable, os.path.join(BENCH, "prompt.py"), task, surface, work], capture_output=True, text=True)
                if made.returncode != 0:
                    sys.exit(made.stderr)
                with open(work + ".prompt.txt", "w") as f:
                    f.write(made.stdout)
                lines.append("%d. `%s.prompt.txt`\n\n   ```sh\n   python3 bench/record.py --label %s --surface %s --task %s --run %d%s \\\n"
                             "       --scene %s --transcript TRANSCRIPT\n   ```" % (
                                 len(lines) + 1, work, args.label, surface, task, run, " --model " + args.model if args.model else "",
                                 os.path.join(work, saved_as(task, surface))))
    with open(os.path.join(folder, "plan.md"), "w") as f:
        f.write("# %s: %d runs, in this order\n\n%s\n" % (args.label, len(lines), "\n".join(lines)))
    print("%d runs laid out in %s" % (len(lines), os.path.join(folder, "plan.md")))


if __name__ == "__main__":
    main()
