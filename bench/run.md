# How a benchmark run goes

One **run** is one agent, given one task on one tool surface, from a fresh
start to the word DONE. A **comparison** is a set of runs over the same tasks
on two surfaces with the same model and settings, summarised together.

## Omablend against Blender

The comparison that answers "is an agent better off with Omablend than with
Blender?". Run once on 25 December 2026, one run a task: both arms average 99
(`results/2026-12-25-blender-1.jsonl`). Two arms: `tools` (below) and `blender`, whose agent
gets the same task in Blender's axes, Blender 5.3 behind a wrapper that only
runs it in the background, and no guide.

1. **Lay it out.** The same model and settings for both arms:

   ```sh
   export OMABLEND=~/.local/bin/omablend
   python3 bench/plan.py blender-1 --surfaces tools,blender --runs 5 --model <model id> \
       --tasks spiral-stair,bracket,mantel-clock,crank,stacker,library,theatre,alcove
   ```

   makes `/tmp/omablend-bench/blender-1/` with 80 folders and prompts, and
   `plan.md`, which lists them in the order to run and the command that records
   each. `/tmp` does not survive a reboot: give `--root` a lasting folder
   outside the repository for a comparison worth keeping.
2. **Run each prompt** in a fresh agent of that model with nothing else in its
   context: from a Claude Code session, one general-purpose subagent (Agent
   tool) per prompt, whose whole prompt is "Read `<...>.prompt.txt` and do what
   it says". No agent may be told of the comparison. Run at most two at a time,
   one of each arm, so that both wait equally for the machine; better one at a time, as
   either can see the other's commands in the list of running programs. Give `--root` a
   folder whose name says nothing of a benchmark.
   *Turn the installed `omablend` skill off first* (move
   `~/.claude/skills/omablend` aside, or run on an account without it): its
   description asks to be used for any 3D scene, which would lead a Blender
   agent astray and give an Omablend agent its guide twice.
3. **Record each** with the command in `plan.md`, putting the run's transcript
   in place of TRANSCRIPT. A subagent's is
   `~/.claude/projects/<project>/<session>/subagents/agent-<id>.jsonl`. This
   scores the scene and writes the wall time, tokens in (fresh, written to the
   cache, read from it) and out, tool calls, failed ones, and the program's own
   calls and failures.
4. **Discard and repeat** a run cut off by a limit or an error of the service;
   one whose `programCalls` is empty, or whose transcript shows the other
   arm's program, used the wrong one. Keep and count a run that was merely bad:
   one that saved nothing scores 0.
5. **Summarise** with `summarise.py`, and compare **within each task**: the
   difference of the two arms' means for each task, then the mean of those
   differences and their spread.

**How many runs.** 8 tasks × 2 arms × 5 runs = **80 runs**. If one run's score
varies by about 10 points around its task's mean (`score sd` in the summary
will say), 40 runs an arm show a difference of about 6 points in the mean
score and not a smaller one; 3 runs each (48 in all) about 8. Time and tokens
vary by a third or so from run to run, so 80 runs show a difference of about a
fifth in those. Decide the number before looking at any result, and report
all three (score, time, tokens), whichever way they point: an arm may win one
and lose another. To say something about agents and not about one model, do it
again with a second, weaker one.

**What it costs.** The four runs that proved the harness (alcove and crank,
once on each arm, Opus 5.6) took 45 to 141 seconds each and ended
with 73,000 to 109,000 tokens in the context; they are no evidence for either
arm. Eighty like them are 7 million such tokens and, two at a time, an hour or
two with the recording; the larger tasks will take more. Score a first round
before going on: a task on which both arms score 100 every time measures only
time and tokens with that model, and its remaining runs are better spent on the
tasks that vary, or on a weaker model.

**What it can't say.** That an arm is better at anything the eight tasks don't
ask for. README.md lists what could still favour one of them; name those beside
any result.

## The two surfaces

The rest of this file is about comparing two ways of using Omablend.

- **baseline**: the agent writes the `.omablend` JSON itself, and may only
  `check` and `render` it, looking at the PNGs. Its guide is the skill as it
  stood at commit `201576a`, before `edit`, `describe` and `look`. This is
  how an agent had to work then.
- **tools**: the agent builds with `edit` and sees with `describe` and `look`,
  and may also write JSON, `check` and `render`. Its guide is the newest
  `omablend skill`. `match` is allowed since 26 December 2026; runs before that
  had no such command. Writing JSON stays allowed so the run measures what the
  new commands add to an agent's choices, not whether it can be kept from a
  text editor; how many calls went to each command is worth noting.

Both use the same, newest `omablend` binary; only the commands allowed and the
guide differ. The scorer always reads the result through the newest
`describe`, whatever surface made it.

## The prompt

`bench/prompt.py <task> <surface> <workdir>` makes the run's working folder,
puts the guide in it as `omablend-guide.md`, and prints the prompt. The two
surfaces' prompts differ only in the folder's name and this paragraph:

> **baseline** — Write the .omablend file yourself, as the guide describes. To
> see whether it is right you may run `omablend check <scene> --json` and
> `omablend render <scene> <out.png> [--size WxH] [--frame n]`, and look at
> the PNGs you render. Use no other omablend command.
>
> **tools** — Build the scene with `omablend edit`, and see whether it is
> right with `omablend describe` and `omablend look`, as the guide describes;
> `omablend match` compares it with a picture.
> `omablend guide <topic>` prints more of the guide, and `omablend recipe`
> ready-made shapes. You may also write the .omablend file yourself, and run
> `omablend check <scene> --json` and `omablend render <scene> <out.png> [--size WxH]
> [--frame n]` and look at the PNGs you render. Use no other omablend
> command.

The whole template:

```
You are building a 3D scene with Omablend, a command-line 3D modelling tool.
The program is `<path to omablend>`. Always run it by that whole path, also where this
text or the guide says just `omablend`: any other on this computer is a
different version. Its guide is `omablend-guide.md` in your working folder;
read it first.

Work in the folder `<workdir>` and nowhere else: do not read or search other
folders, and do not look for example scenes. You have no window and no one to
ask; decide anything the task leaves open yourself.

## The task

<bench/tasks/<id>/task.md without its heading>

## The commands you may use

<the surface's paragraph>

Take as long as you need to get it right, but no longer: when the scene is
saved where the task says and you are satisfied with it, reply with the single
word DONE.
```

## Tiers and start scenes

Each task's checks.json says its `tier`: `easy` (the first ten, exact sizes
and places) or `hard` (find and repair, change without breaking, shapes
primitives don't give). A hard task may start from a scene: `prompt.py`
copies `bench/tasks/<id>/start.omablend` into the working folder under the
name the task states (`room.omablend`, `living.omablend`, `cafe.omablend`,
`yard.omablend`), the same file for both surfaces, and the agent saves over
it. `record.py` writes the tier into each line, and `summarise.py` gives a
table per tier and surface before the per-task one.

## Cost, and piloting first

A run costs about 80,000 to 95,000 tokens with Opus (most of it reading the
guide and the scene; a 120-object scene is about 25,000 tokens of JSON) and
30 to 90 seconds; the easy tasks cost a little less. Before a comparison:

1. **Pilot first.** Run each task you mean to use once, on the baseline
   surface, and score it. A task every pilot scores 100 on shows only time and
   tokens; decide before spending a comparison on it whether that is what you
   want to measure.
2. When a pilot loses points, open its scene (`score.py` names the check and
   the numbers, `omablend render` shows it) and decide whether the agent or
   the scorer was wrong before changing anything. Fix the scorer when it was;
   never tune a task towards one surface.
3. Then spend runs where the difference is: more runs of fewer tasks beat one
   run of many, because one run's score varies by tens of points.

Rendering needs a display to reach the GPU. The wrapper `prompt.py` writes
sets `DISPLAY=:0` when the agent's shell has none; when you run `omablend
render` or `look` yourself from a shell without one, prefix `DISPLAY=:0`.

## Running one

1. Build the binary to test (`bin/build`). The working folder must be
   outside the repository, so nothing near it leads to
   `bench/tasks/*/checks.json` or a reference, and new:
   `/tmp/omablend-bench/<label>/<surface>-<task>-<run>`.
2. `python3 bench/prompt.py <task> <surface> <workdir> > prompt.txt`. This
   makes the folder with the guide in it, and `<workdir>.bin/omablend`, the
   program the prompt names: a wrapper that runs only the surface's commands
   (`check render`, or those and `edit describe look`), refuses the rest
   saying which it allows, and logs every call to `<workdir>.bin/calls.log`.
3. Start a fresh agent session (same model, same settings, no memory or
   project instructions that mention Omablend; for Claude Code, run it in
   the working folder with `claude -p "$(cat prompt.txt)" --output-format
   stream-json --verbose` so the transcript can be counted), and note the
   clock when the prompt is sent and when DONE comes back.
4. Count from the transcript: tool calls (every tool use, of any tool), and
   output tokens if the harness reports them (`usage.output_tokens` summed
   over the stream-json messages). If the agent hasn't said DONE after 30
   minutes or 150 tool calls, stop it and record what it saved.
   Run through Claude Code's Agent tool instead, the completion notice gives
   `duration_ms` (the wall time), `tool_uses` (the tool calls) and the
   agent's total tokens, input and output together: record the first two as
   `--seconds` and `--tool-calls`, leave `--output-tokens` out, and put the
   total in `--note`, so it is never mistaken for output tokens. The
   wrapper's `calls.log` counts the omablend calls either way. A run cut off
   by a usage limit or an error is not a run: discard it and start again in a
   new folder.
5. Record it:
   ```sh
   python3 bench/record.py --label first --surface baseline --task table --run 1 \
       --scene /tmp/omablend-bench/first/baseline-table-1/table.omablend \
       --seconds 412 --tool-calls 23 --output-tokens 18400 --model <model id>
   ```
   (or `--transcript <file>` for the last line's figures and more)
   which scores the scene, checks it loads, counts the wrapper's log, and
   appends one line to
   `bench/results/<date>-<label>.jsonl`:
   ```json
   {"date": "2026-12-15", "label": "first", "surface": "baseline", "task": "table", "run": 1,
    "model": "...", "score": 88.2, "loads": true, "seconds": 412, "toolCalls": 23,
    "outputTokens": 18400, "inputTokens": 210, "cacheWrite": 61000, "cacheRead": 840000,
    "toolFailures": 1, "programCalls": {"check": 6, "render": 3}, "programFailures": 0,
    "failed": ["clutter"], "error": null, "scene": "...",
    "commit": "abc1234", "note": null}
   ```
   A run that saved nothing, or saved a file that doesn't load, scores 0. A
   run whose `programCalls` (`omablendCalls` in older results) has a `refused ...` tried to leave its surface;
   note it, and if the refusal changed what the agent did, run it again. A run
   with no calls logged, or fewer than its transcript shows, used some other
   `omablend` (an installed one, on the `PATH`), which is an older version and
   isn't kept to the surface: discard it and run it again.
6. Keep the working folder (the scene, the renders and the transcript) beside
   the results until the comparison is written up.

## Summarising

```sh
python3 bench/summarise.py bench/results/2026-12-15-first.jsonl
```

prints, per surface, the runs, the mean score, the median wall time, the
median tool calls, the median output tokens (where known) and how many
saved files loaded; then the same per task and surface. Read the per-task
table before believing the per-surface one: with few runs, one bad run moves
a mean a long way.

## How many runs

**The next comparison** (recommended): the four hard tasks that start from a
scene or ask for a shape the most (`room-repair`, `move-table`, `mug`,
`archway`) × 2 surfaces × 3 runs = 24 runs, alternating surfaces; about 2.2
million tokens and, run four at a time, about 15 minutes of wall time. Every
baseline pilot of these scored 100, so expect the difference to show in time,
tool calls and tokens; add `gear` and `chairs-taller` (12 more runs) if the
first 24 are close. To find score differences, the same tasks with a weaker
model are the cheaper experiment.

### The first comparison

Keep the first comparison small: **4 tasks × 2 surfaces × 2 runs = 16 agent
runs**, with the tasks `table` (easy), `dining-set` (many parts and
facings), `product-shot` (aiming a camera) and `bouncing-ball` (keys and
timing). Alternate the surfaces (baseline, tools, baseline, ...) so a change
in the model service over the session falls on both.

Sixteen runs show a large difference (say 30 points of score, or half the
time) and not a small one: an agent's score on one task varies by tens of
points from run to run. If the first comparison is close or mixed, add runs
(4 per task and surface, 32 in all) before adding tasks; then all ten tasks ×
2 surfaces × 3 runs (60) for a result worth quoting.
