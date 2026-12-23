#!/usr/bin/env python3
"""Score one finished benchmark run and append it to bench/results/<date>-<label>.jsonl.

    record.py --label first --surface baseline --task table --run 1 \\
        --scene /tmp/omablend-bench/baseline-table-1/table.omablend \\
        --seconds 412 --tool-calls 23 [--output-tokens 18400] [--model claude-...] \\
        [--omablend build/omablend] [--standin] [--note "..."]

The scene is scored with score.py (through the newest omablend, whatever the
surface the agent used), checked with `omablend check` to say whether it loads,
and one JSON line is written per run, so a results file can be summarised with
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


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--label", required=True, help="names the results file, e.g. first-comparison")
    p.add_argument("--surface", required=True, choices=["baseline", "tools"])
    p.add_argument("--task", required=True)
    p.add_argument("--run", type=int, required=True, help="1, 2, ... for repeated runs of one task and surface")
    p.add_argument("--scene", required=True)
    p.add_argument("--seconds", type=float, required=True, help="wall time from prompt sent to DONE")
    p.add_argument("--tool-calls", type=int, required=True)
    p.add_argument("--output-tokens", type=int)
    p.add_argument("--model")
    p.add_argument("--note")
    p.add_argument("--omablend", default=score.DEFAULT_OMABLEND)
    p.add_argument("--standin", action="store_true", help="score through the stand-in for describe")
    p.add_argument("--date", default=datetime.date.today().isoformat())
    args = p.parse_args()

    task = score.load_task(args.task)
    exists = os.path.exists(args.scene)
    loads = exists and subprocess.run([args.omablend, "check", args.scene], capture_output=True).returncode == 0
    if loads:
        result = score.score(task, score.Describer(os.path.abspath(args.scene), args.omablend, standin=args.standin))
    else:
        result = {"score": 0, "checks": [], "error": "no file saved" if not exists else "the file does not load"}
    # The calls the agent made through its run's wrapper (prompt.py), by command.
    commands, log = {}, os.path.dirname(os.path.abspath(args.scene)) + ".bin/calls.log"
    if os.path.exists(log):
        with open(log) as f:
            for word in f.read().split("\n"):
                if word:
                    commands[word] = commands.get(word, 0) + 1
    if exists and not commands:
        print("no omablend calls were logged: did the agent run another omablend than the one it was given? "
              "If so, discard this run (see run.md)", file=sys.stderr)
    commit = subprocess.run(["git", "-C", BENCH, "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip()
    # The results are committed and public: the run's folder and file say which
    # scene it was, and the path to them is only this machine's.
    scene = os.path.join(*os.path.abspath(args.scene).split(os.sep)[-2:])
    line = {
        "date": args.date, "label": args.label, "surface": args.surface, "task": args.task,
        "tier": task.get("tier", "easy"), "run": args.run,
        "model": args.model, "score": result["score"], "loads": loads, "seconds": args.seconds,
        "toolCalls": args.tool_calls, "outputTokens": args.output_tokens, "omablendCalls": commands,
        "failed": [c["id"] for c in result["checks"] if not c["passed"]], "error": result.get("error"),
        "scene": scene, "commit": commit, "note": args.note,
    }
    os.makedirs(os.path.join(BENCH, "results"), exist_ok=True)
    path = os.path.join(BENCH, "results", "%s-%s.jsonl" % (args.date, args.label))
    with open(path, "a") as f:
        f.write(json.dumps(line) + "\n")
    print("%s %s run %d: score %g, %s -> %s" % (args.surface, args.task, args.run, line["score"],
                                                "loads" if loads else "does not load", path))


if __name__ == "__main__":
    main()
