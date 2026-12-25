#!/usr/bin/env python3
"""Score one finished benchmark run and append it to bench/results/<date>-<label>.jsonl.

    record.py --label blender-1 --surface blender --task crank --run 1 \\
        --scene /tmp/omablend-bench/blender-1/blender-crank-1/crank.blend --transcript agent-abc.jsonl

The transcript gives the wall time, the tokens in and out, the tool calls and the failed ones (transcript.py);
without one, give what is known by hand:

    record.py --label first --surface baseline --task table --run 1 \\
        --scene /tmp/omablend-bench/baseline-table-1/table.omablend \\
        --seconds 412 --tool-calls 23 [--output-tokens 18400] [--model claude-...] \\
        [--omablend build/omablend] [--standin] [--note "..."]

The scene is scored with score.py through the neutral form, whichever program
made it; it loads when that can be read. One JSON line is written per run, so a results file can be summarised with
summarise.py. The line also counts the run's omablend calls by command, from
the log its wrapper kept beside the working folder (see prompt.py); a run with
any "refused ..." there strayed from its surface and should be redone. A run
that saved no file is recorded with score 0 and loads false.
"""

import argparse
import datetime
import json
import os
import subprocess
import sys

BENCH = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, BENCH)
import score  # noqa: E402
import transcript  # noqa: E402


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--label", required=True, help="names the results file, e.g. first-comparison")
    p.add_argument("--surface", required=True, choices=["baseline", "tools", "blender"])
    p.add_argument("--task", required=True)
    p.add_argument("--run", type=int, required=True, help="1, 2, ... for repeated runs of one task and surface")
    p.add_argument("--scene", required=True)
    p.add_argument("--transcript", help="the run's transcript, which gives everything below but the note")
    p.add_argument("--seconds", type=float, help="wall time from prompt sent to DONE")
    p.add_argument("--tool-calls", type=int)
    p.add_argument("--output-tokens", type=int)
    p.add_argument("--model")
    p.add_argument("--note")
    p.add_argument("--omablend", default=score.DEFAULT_OMABLEND)
    p.add_argument("--blender", default=None)
    p.add_argument("--out", help="the results file, instead of bench/results/<date>-<label>.jsonl")
    p.add_argument("--date", default=datetime.date.today().isoformat())
    args = p.parse_args()

    task = score.load_task(args.task)
    cost = transcript.count(args.transcript) if args.transcript else {}
    if not cost and (args.seconds is None or args.tool_calls is None):
        p.error("give --transcript, or --seconds and --tool-calls")
    exists = os.path.exists(args.scene)
    result = score.score(task, score.reader(task, args.scene, args.omablend, args.blender))
    loads = exists and not result.get("error")
    if not exists:
        result["error"] = "no file saved"
    # The calls the agent made through its run's wrapper (prompt.py), by command.
    commands, log = {}, os.path.dirname(os.path.abspath(args.scene)) + ".bin/calls.log"
    if os.path.exists(log):
        with open(log) as f:
            for word in f.read().split("\n"):
                if word:
                    commands[word] = commands.get(word, 0) + 1
    if exists and not commands:
        print("no calls were logged: did the agent run another program than the one it was given? "
              "If so, discard this run (see run.md)", file=sys.stderr)
    commit = subprocess.run(["git", "-C", BENCH, "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip()
    # The results are committed and public: the run's folder and file say which
    # scene it was, and the path to them is only this machine's.
    scene = os.path.join(*os.path.abspath(args.scene).split(os.sep)[-2:])
    line = {
        "date": args.date, "label": args.label, "surface": args.surface, "task": args.task,
        "tier": task.get("tier", "easy"), "run": args.run,
        "model": args.model or "+".join(cost.get("models", [])) or None, "score": result["score"], "loads": loads,
        "seconds": cost.get("seconds", args.seconds), "toolCalls": cost.get("toolCalls", args.tool_calls),
        "toolFailures": cost.get("toolFailures"), "inputTokens": cost.get("inputTokens"),
        "cacheWrite": cost.get("cacheWrite"), "cacheRead": cost.get("cacheRead"),
        "outputTokens": cost.get("outputTokens", args.output_tokens),
        # The program's own calls, by command, and those that ended in an error.
        "programCalls": commands, "programFailures": sum(n for c, n in commands.items() if c.endswith(" failed")),
        "failed": [c["id"] for c in result["checks"] if not c["passed"]],
        "credits": {c["id"]: c["credit"] for c in result["checks"] if "credit" in c and not c["passed"]}, "error": result.get("error"),
        "scene": scene, "commit": commit, "note": args.note,
    }
    os.makedirs(os.path.join(BENCH, "results"), exist_ok=True)
    path = args.out or os.path.join(BENCH, "results", "%s-%s.jsonl" % (args.date, args.label))
    with open(path, "a") as f:
        f.write(json.dumps(line) + "\n")
    print("%s %s run %d: score %g, %s -> %s" % (args.surface, args.task, args.run, line["score"],
                                                "loads" if loads else "does not load", path))


if __name__ == "__main__":
    main()
