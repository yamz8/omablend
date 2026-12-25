#!/usr/bin/env python3
"""Summarise benchmark results: a table per tool surface, then one per task.

    summarise.py bench/results/2026-12-15-first.jsonl [more.jsonl ...] [--json]

For each surface: the number of runs, the mean score, the median wall time and
tool calls (and output tokens where known), and how many saved files loaded.
Then the same per difficulty tier (easy or hard, from the task's checks.json
when a run's line doesn't say) and surface, and per task and surface, so a
mean can be traced to where it comes from.
"""

import argparse
import json
import os
import statistics
import sys

BENCH = os.path.dirname(os.path.abspath(__file__))


def tier_of(row):
    if row.get("tier"):
        return row["tier"]
    path = os.path.join(BENCH, "tasks", row["task"], "checks.json")
    if os.path.exists(path):
        with open(path) as f:
            return json.load(f).get("tier", "easy")
    return "easy"


def median(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def tokens_in(row):
    """Everything the model read, from the cache or not: what the run had to hold and look at."""
    parts = [row.get(k) for k in ("inputTokens", "cacheWrite", "cacheRead")]
    return None if None in parts else sum(parts)


def summary(rows):
    return {
        "runs": len(rows),
        "meanScore": round(statistics.mean(r["score"] for r in rows), 1),
        "medianSeconds": median([r["seconds"] for r in rows]),
        "medianToolCalls": median([r["toolCalls"] for r in rows]),
        "medianOutputTokens": median([r.get("outputTokens") for r in rows]),
        "medianInputTokens": median([tokens_in(r) for r in rows]),
        "medianFailures": median([r.get("toolFailures") for r in rows]),
        "scoreSpread": round(statistics.stdev(r["score"] for r in rows), 1) if len(rows) > 1 else None,
        "loaded": sum(1 for r in rows if r["loads"]),
    }


def show(v):
    if v is None:
        return "-"
    return ("%.1f" % v).rstrip("0").rstrip(".") if isinstance(v, float) else str(v)


def table(title, keyed):
    cols = ["runs", "meanScore", "medianSeconds", "medianToolCalls", "medianOutputTokens", "medianInputTokens", "medianFailures", "scoreSpread", "loaded"]
    heads = ["runs", "mean score", "median s", "median calls", "median out tokens", "median in tokens", "failures", "score sd", "loaded"]
    width = max([len(title)] + [len(k) for k in keyed]) + 2
    lines = [title.ljust(width) + "  ".join(h.rjust(len(h)) for h in heads)]
    for key, s in keyed.items():
        lines.append(key.ljust(width) + "  ".join(show(s[c]).rjust(len(h)) for c, h in zip(cols, heads)))
    return "\n".join(lines)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("files", nargs="+")
    p.add_argument("--json", action="store_true")
    args = p.parse_args()
    rows = []
    for path in args.files:
        with open(path) as f:
            rows += [json.loads(line) for line in f if line.strip()]
    if not rows:
        print("no runs in %s" % ", ".join(args.files), file=sys.stderr)
        return 1
    surfaces = sorted({r["surface"] for r in rows})
    by_surface = {s: summary([r for r in rows if r["surface"] == s]) for s in surfaces}
    for r in rows:
        r["tier"] = tier_of(r)
    by_tier = {}
    for t in ("easy", "hard", "graded"):
        for s in surfaces:
            chosen = [r for r in rows if r["tier"] == t and r["surface"] == s]
            if chosen:
                by_tier["%s / %s" % (t, s)] = summary(chosen)
    by_task = {}
    for t in sorted({r["task"] for r in rows}, key=lambda t: (next(r["tier"] for r in rows if r["task"] == t) != "easy", t)):
        for s in surfaces:
            chosen = [r for r in rows if r["task"] == t and r["surface"] == s]
            if chosen:
                by_task["%s / %s" % (t, s)] = dict(summary(chosen), tier=chosen[0]["tier"])
    if args.json:
        print(json.dumps({"surfaces": by_surface, "tiers": by_tier, "tasks": by_task}, indent=1))
    else:
        print(table("surface", by_surface))
        print()
        print(table("tier / surface", by_tier))
        print()
        print(table("task / surface", {"%s [%s]" % (k, v["tier"]): v for k, v in by_task.items()}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
