# How a benchmark run goes

One **run** is one agent, given one task on one tool surface, from a fresh
start to the word DONE. A **comparison** is a set of runs over the same tasks
on two surfaces with the same model and settings, summarised together.

## The two surfaces

- **baseline**: the agent writes the `.omablend` JSON itself, and may only
  `check` and `render` it, looking at the PNGs. Its guide is the skill as it
  stood at commit `201576a`, before `edit`, `describe` and `look`. This is
  how an agent had to work then.
- **tools**: the agent builds with `edit` and sees with `describe` and `look`,
  and may also write JSON, `check` and `render`. Its guide is the newest
  `omablend skill`. Writing JSON stays allowed so the run measures what the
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
> right with `omablend describe` and `omablend look`, as the guide describes.
> You may also write the .omablend file yourself, and run `omablend check
> <scene> --json` and `omablend render <scene> <out.png> [--size WxH]
> [--frame n]` and look at the PNGs you render. Use no other omablend
> command.

The whole template:

```
You are building a 3D scene with Omablend, a command-line 3D modelling tool.
The program is `<path to omablend>`. Its guide is `omablend-guide.md` in your
working folder; read it first.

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
5. Record it:
   ```sh
   python3 bench/record.py --label first --surface baseline --task table --run 1 \
       --scene /tmp/omablend-bench/first/baseline-table-1/table.omablend \
       --seconds 412 --tool-calls 23 --output-tokens 18400 --model <model id>
   ```
   which scores the scene, checks it loads, counts the wrapper's log, and
   appends one line to
   `bench/results/<date>-<label>.jsonl`:
   ```json
   {"date": "2026-12-15", "label": "first", "surface": "baseline", "task": "table", "run": 1,
    "model": "...", "score": 88.2, "loads": true, "seconds": 412, "toolCalls": 23,
    "outputTokens": 18400, "omablendCalls": {"check": 6, "render": 3},
    "failed": ["clutter"], "error": null, "scene": "...",
    "commit": "abc1234", "note": null}
   ```
   A run that saved nothing, or saved a file that doesn't load, scores 0. A
   run whose `omablendCalls` has a `refused ...` tried to leave its surface;
   note it, and if the refusal changed what the agent did, run it again.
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
