#!/usr/bin/env python3
"""Set up an empty working folder for one benchmark run and print the prompt for it.

    prompt.py <task-id> <baseline|tools> <workdir> [--omablend path]

The folder (which must not exist yet, and should be outside the repository so
the agent can't read the checks or the reference) gets omablend-guide.md: for
"baseline" the skill as it stood at commit 201576a, before edit, describe and
look (kept as bench/baseline-guide.md, as a shallow clone has no history); for "tools" the newest `omablend skill`. Beside it, <workdir>.bin/omablend
is the program the agent is given: a wrapper that runs only the surface's
commands and logs every call to <workdir>.bin/calls.log, which record.py
counts. A task that starts from a given scene (a "start" in its checks.json)
has bench/tasks/<id>/start.omablend copied into the folder under the name its
task.md states, the same file for both surfaces. The prompt is the same for
both surfaces but for the one paragraph that lists the commands the agent may
use. See bench/run.md.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

BENCH = os.path.dirname(os.path.abspath(__file__))

TEMPLATE = """You are building a 3D scene with Omablend, a command-line 3D modelling tool.
The program is `{omablend}`. Always run it by that whole path, also where this
text or the guide says just `omablend`: any other on this computer is a
different version. Its guide is `omablend-guide.md` in your working folder;
read it first.

Work in the folder `{workdir}` and nowhere else: do not read or search other
folders, and do not look for example scenes. You have no window and no one to
ask; decide anything the task leaves open yourself.

## The task

{task}

## The commands you may use

{surface}

Take as long as you need to get it right, but no longer: when the scene is
saved where the task says and you are satisfied with it, reply with the single
word DONE.
"""

COMMANDS = {"baseline": ["check", "render"], "tools": ["check", "render", "edit", "describe", "look"]}

WRAPPER = """#!/bin/bash
# The omablend of one benchmark run: only {commands}, each call logged.
log="$(dirname "$0")/calls.log"
# Rendering needs a display to reach the GPU, and an agent's shell often has
# none set; without this a run would measure that rather than the surface.
export DISPLAY="${{DISPLAY:-:0}}"
for allowed in {commands}; do
  if [ "${{1:-}}" = "$allowed" ]; then
    echo "$1" >> "$log"
    exec {omablend} "$@"
  fi
done
echo "refused ${{1:-}}" >> "$log"
echo "omablend: this run may use only these commands: {commands}" >&2
exit 1
"""

SURFACES = {
    "baseline": """Write the .omablend file yourself, as the guide describes. To see whether it is
right you may run `omablend check <scene> --json` and `omablend render <scene>
<out.png> [--size WxH] [--frame n]`, and look at the PNGs you render. Use no
other omablend command.""",
    "tools": """Build the scene with `omablend edit`, and see whether it is right with
`omablend describe` and `omablend look`, as the guide describes. You may also
write the .omablend file yourself, and run `omablend check <scene> --json` and
`omablend render <scene> <out.png> [--size WxH] [--frame n]` and look at the
PNGs you render. Use no other omablend command.""",
}


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("task")
    p.add_argument("surface", choices=sorted(SURFACES))
    p.add_argument("workdir")
    p.add_argument("--omablend", default=os.path.normpath(os.path.join(BENCH, "..", "build", "omablend")))
    args = p.parse_args()
    task_md = os.path.join(BENCH, "tasks", args.task, "task.md")
    if not os.path.exists(task_md):
        print("no task %r" % args.task, file=sys.stderr)
        return 1
    workdir = os.path.abspath(args.workdir)
    if os.path.exists(workdir):
        print("%s already exists; every run starts in a new, empty folder" % workdir, file=sys.stderr)
        return 1
    if args.surface == "baseline":
        with open(os.path.join(BENCH, "baseline-guide.md")) as f:
            guide = f.read()
    else:
        guide = subprocess.run([args.omablend, "skill"], capture_output=True, text=True, check=True).stdout
    os.makedirs(workdir)
    with open(os.path.join(workdir, "omablend-guide.md"), "w") as f:
        f.write(guide)
    with open(os.path.join(BENCH, "tasks", args.task, "checks.json")) as f:
        start = json.load(f).get("start")
    if start:
        shutil.copyfile(os.path.join(BENCH, "tasks", args.task, start["file"]), os.path.join(workdir, start["as"]))
    bindir = workdir + ".bin"
    os.makedirs(bindir, exist_ok=True)
    wrapper = os.path.join(bindir, "omablend")
    with open(wrapper, "w") as f:
        f.write(WRAPPER.format(commands=" ".join(COMMANDS[args.surface]), omablend=os.path.abspath(args.omablend)))
    os.chmod(wrapper, 0o755)
    with open(task_md) as f:
        task = f.read()
    # The task's first line is a heading for people browsing bench/tasks; the prompt has its own.
    task = "\n".join(task.splitlines()[1:]).strip("\n")
    print(TEMPLATE.format(omablend=wrapper, workdir=workdir, task=task,
                          surface=SURFACES[args.surface]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
