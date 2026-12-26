#!/usr/bin/env python3
"""Set up an empty working folder for one benchmark run and print the prompt for it.

    prompt.py <task-id> <baseline|tools|blender> <workdir> [--omablend path] [--blender path]

The folder (which must not exist yet, and should be outside the repository so
the agent can't read the checks or the reference) gets omablend-guide.md: for
"baseline" the skill as it stood at commit 201576a, before edit, describe and
look (kept as bench/baseline-guide.md, as a shallow clone has no history); for "tools" the newest `omablend skill`. Beside it, <workdir>.bin/omablend
is the program the agent is given: a wrapper that runs only the surface's
commands and logs every call to <workdir>.bin/calls.log, which record.py
counts. A task that starts from a given scene (a "start" in its checks.json)
has bench/tasks/<id>/start.omablend copied into the folder under the name its
task.md states, the same file for both surfaces; so are the pictures a task
shows ("pictures"), under their own names. The prompt is the same for
both surfaces but for the one paragraph that lists the commands the agent may
use. See bench/run.md.

"blender" is the other arm: the same task for Blender. It gets no guide, as an
agent knows Blender already; its <workdir>.bin/blender logs each run and how it
ended; a start scene is start.blend, the same scene written by
tools/to_blend.py. task.md is written once for both, in each program's own
axes: [[this|that]] is what an Omablend and a Blender agent read, and
<<x, y, z>> a point, written (x, -z, y) for Blender, which is Z up.
"""

import argparse
import json
import os
import re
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

BLENDER_TEMPLATE = """You are building a 3D scene with Blender {version}, run from the command line.
The program is `{blender}`. Always run it by that whole path, in the
background: `{blender} --background --factory-startup --python script.py`
(put a .blend before --python to open it).

Work in the folder `{workdir}` and nowhere else: do not read or search other
folders, and do not look for example scenes. You have no window and no one to
ask; decide anything the task leaves open yourself.

## The task

{task}

## What you may use

{surface}

Take as long as you need to get it right, but no longer: when the scene is
saved where the task says and you are satisfied with it, reply with the single
word DONE.
"""

# Said for every graded task, on every arm, so that it gives nothing away about any one of them.
NOTES = """

If something in the task cannot be done as it is written, or the task is wrong
about something, do what serves its purpose best and tell the person in a few
lines in `notes.txt` in your working folder. If all is as the task says, write
no notes."""

COMMANDS = {"baseline": ["check", "render"], "tools": ["check", "render", "edit", "describe", "look", "match", "guide", "recipe"]}

WRAPPER = """#!/bin/bash
# The omablend of one benchmark run: only {commands}, each call logged.
log="$(dirname "$0")/calls.log"
# Rendering needs a display to reach the GPU, and an agent's shell often has
# none set; without this a run would measure that rather than the surface.
export DISPLAY="${{DISPLAY:-:0}}"
for allowed in {commands}; do
  if [ "${{1:-}}" = "$allowed" ]; then
    {omablend} "$@"
    status=$?
    if [ $status = 0 ]; then echo "$1" >> "$log"; else echo "$1 failed" >> "$log"; fi
    exit $status
  fi
done
echo "refused ${{1:-}}" >> "$log"
echo "omablend: this run may use only these commands: {commands}" >&2
exit 1
"""

BLENDER_WRAPPER = """#!/bin/bash
# The Blender of one benchmark run, each call logged with how it ended. A script that raises makes Blender
# exit with an error, which it otherwise does not, so that a failure is as plain here as on the other arm.
log="$(dirname "$0")/calls.log"
export DISPLAY="${{DISPLAY:-:0}}"
background=
for a in "$@"; do case "$a" in -b|--background|-v|--version|-h|--help) background=1;; esac; done
if [ -z "$background" ]; then
  echo "refused window" >> "$log"
  echo "blender: this run may only use Blender with --background" >&2
  exit 1
fi
{blender} --python-exit-code 1 "$@"
status=$?
if [ $status = 0 ]; then echo "blender" >> "$log"; else echo "blender failed" >> "$log"; fi
exit $status
"""

SURFACES = {
    "blender": """Build the scene with Python scripts run in Blender (`bpy`), and save it as a
.blend with `bpy.ops.wm.save_as_mainfile`. To see whether it is right you may
read it back with scripts, and render stills with any of Blender's engines and
look at the PNGs. Note that `--factory-startup` without a file opens Blender's
default scene, with a cube, a light and a camera in it. Judged is what a render
shows: objects hidden from renders don't count. One Blender unit is one unit of
the task. Use no other 3D program.""",
    "baseline": """Write the .omablend file yourself, as the guide describes. To see whether it is
right you may run `omablend check <scene> --json` and `omablend render <scene>
<out.png> [--size WxH] [--frame n]`, and look at the PNGs you render. Use no
other omablend command.""",
    "tools": """Build the scene with `omablend edit`, and see whether it is right with
`omablend describe` and `omablend look`, as the guide describes; `omablend match`
compares it with a picture. `omablend guide <topic>` prints more of the guide,
and `omablend recipe` ready-made shapes. You may also write the .omablend file yourself, and run `omablend check <scene> --json` and
`omablend render <scene> <out.png> [--size WxH] [--frame n]` and look at the
PNGs you render. Use no other omablend command.""",
}


def task_text(text, arm):
    """The task as one arm's agent reads it: "omablend" or "blender"."""
    blend = arm == "blender"

    def point(m):
        x, y, z = (c.strip() for c in m.group(1).split(","))
        if blend:
            y, z = ("0" if float(z) == 0 else z[1:] if z.startswith("-") else "-" + z), y
        return "(%s, %s, %s)" % (x, y, z)
    text = re.sub(r"<<([^<>]*)>>", point, text)
    text = re.sub(r"\[\[(.*?)\|(.*?)\]\]", lambda m: m.group(2 if blend else 1), text, flags=re.S)
    return text.replace(".omablend`", ".blend`") if blend else text


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("task")
    p.add_argument("surface", choices=sorted(SURFACES))
    p.add_argument("workdir")
    p.add_argument("--omablend", default=os.environ.get("OMABLEND") or os.path.normpath(os.path.join(BENCH, "..", "build", "omablend")))
    p.add_argument("--blender", default=os.environ.get("BLENDER", "blender"))
    args = p.parse_args()
    task_md = os.path.join(BENCH, "tasks", args.task, "task.md")
    if not os.path.exists(task_md):
        print("no task %r" % args.task, file=sys.stderr)
        return 1
    workdir = os.path.abspath(args.workdir)
    if os.path.exists(workdir):
        print("%s already exists; every run starts in a new, empty folder" % workdir, file=sys.stderr)
        return 1
    with open(os.path.join(BENCH, "tasks", args.task, "checks.json")) as f:
        checks = json.load(f)
    with open(task_md) as f:
        task = task_text(f.read(), "blender" if args.surface == "blender" else "omablend")
    # The task's first line is a heading for people browsing bench/tasks; the prompt has its own.
    task = "\n".join(task.splitlines()[1:]).strip("\n")
    if checks.get("tier") == "graded":
        task += NOTES
    bindir = workdir + ".bin"
    if args.surface == "blender":
        version = subprocess.run([args.blender, "--version"], capture_output=True, text=True, check=True).stdout.split()[1]
        os.makedirs(workdir)
        program = os.path.join(bindir, "blender")
        wrapper = BLENDER_WRAPPER.format(blender=os.path.abspath(shutil.which(args.blender)))
        text = BLENDER_TEMPLATE.format(version=version, blender=program, workdir=workdir, task=task, surface=SURFACES["blender"])
    else:
        if args.surface == "baseline":
            with open(os.path.join(BENCH, "baseline-guide.md")) as f:
                guide = f.read()
        else:
            guide = subprocess.run([args.omablend, "skill"], capture_output=True, text=True, check=True).stdout
        os.makedirs(workdir)
        with open(os.path.join(workdir, "omablend-guide.md"), "w") as f:
            f.write(guide)
        program = os.path.join(bindir, "omablend")
        wrapper = WRAPPER.format(commands=" ".join(COMMANDS[args.surface]), omablend=os.path.abspath(args.omablend))
        text = TEMPLATE.format(omablend=program, workdir=workdir, task=task, surface=SURFACES[args.surface])
    start = checks.get("start")
    if start:
        ext = ".blend" if args.surface == "blender" else ".omablend"
        shutil.copyfile(os.path.join(BENCH, "tasks", args.task, os.path.splitext(start["file"])[0] + ext),
                        os.path.join(workdir, os.path.splitext(start["as"])[0] + ext))
    for name in checks.get("pictures", []):
        shutil.copyfile(os.path.join(BENCH, "tasks", args.task, name), os.path.join(workdir, name))
    os.makedirs(bindir, exist_ok=True)
    with open(program, "w") as f:
        f.write(wrapper)
    os.chmod(program, 0o755)
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
