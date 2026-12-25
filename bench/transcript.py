#!/usr/bin/env python3
"""Count what one agent run cost, from its transcript: wall time, tokens in and out, tool calls and failures.

    transcript.py <transcript.jsonl>

Reads either what `claude -p --output-format stream-json --verbose` prints or the file Claude Code keeps for a
subagent (~/.claude/projects/<project>/<session>/subagents/agent-<id>.jsonl): one JSON object a line. A reply is
written on several lines that all carry its usage, so each message counts once, with the last usage it gave.

    inputTokens    fresh input, not from the cache
    cacheWrite     input written to the cache; cacheRead: input read from it
    outputTokens   what the model wrote, its thinking included
    toolCalls      every tool use; toolFailures: those whose result was an error (a command that exits non-zero is one)
                   (the call by which a subagent hands back its answer is the harness's, and is left out)
    seconds        from the prompt to the last line
    models         every model that answered
"""

import datetime
import json
import sys


def when(text):
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def count(path):
    usage, tools, failed, models, times, duration = {}, set(), set(), set(), [], None
    with open(path) as f:
        for n, line in enumerate(f):
            try:
                row = json.loads(line)
            except ValueError:
                continue
            if not isinstance(row, dict):
                continue
            # Lines before the prompt can carry the time of something older that the agent was handed.
            if row.get("timestamp") and (times or row.get("type") in ("user", "assistant")):
                times.append(when(row["timestamp"]))
            if row.get("type") == "result" and row.get("duration_ms"):
                duration = row["duration_ms"] / 1000
            message = row.get("message")
            if not isinstance(message, dict):
                continue
            content = message.get("content") if isinstance(message.get("content"), list) else []
            if row.get("type") == "assistant":
                key = message.get("id") or "line%d" % n
                if message.get("usage"):
                    usage[key] = message["usage"]
                if message.get("model") and not message["model"].startswith("<"):
                    models.add(message["model"])
                tools.update(b["id"] for b in content if b.get("type") == "tool_use" and b.get("name") != "SubagentHandback")
            else:
                failed.update(b.get("tool_use_id") for b in content if b.get("type") == "tool_result" and b.get("is_error"))

    def total(key):
        return sum(u.get(key) or 0 for u in usage.values())
    seconds = duration if duration is not None else (max(times) - min(times)).total_seconds() if times else None
    return {"seconds": None if seconds is None else round(seconds, 1), "inputTokens": total("input_tokens"),
            "cacheWrite": total("cache_creation_input_tokens"), "cacheRead": total("cache_read_input_tokens"),
            "outputTokens": total("output_tokens"), "toolCalls": len(tools), "toolFailures": len(failed & tools),
            "models": sorted(models)}


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    print(json.dumps(count(sys.argv[1]), indent=1))
