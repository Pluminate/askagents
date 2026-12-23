#!/usr/bin/env python3
"""Summarize harness run_metrics.jsonl (one JSON object per run).

Usage: summarize_run_metrics.py [path] [--session ID]
Default path (macOS): ~/Library/Application Support/Pluminate/Pluminate/ai/run_metrics.jsonl
Compare against a bare CLI run by reading the CLI's own usage output for the
same task; compare inputTokens / outputTokens / toolCalls.
"""
import argparse
import json
import os
import sys
from pathlib import Path

<<<<<<< Updated upstream

def default_metrics_path():
    if sys.platform == "darwin":
        base = Path.home() / "Library/Application Support"
    elif sys.platform.startswith("win"):
        base = Path(os.environ.get("APPDATA", Path.home()))
    else:
        base = Path.home() / ".local/share"
    return base / "Pluminate" / "Pluminate" / "ai" / "run_metrics.jsonl"


def main():
    parser = argparse.ArgumentParser(description="Summarize AI harness run metrics.")
    parser.add_argument("path", nargs="?", type=Path, default=default_metrics_path(),
                        help="path to run_metrics.jsonl (defaults to the app data directory)")
    parser.add_argument("--session", help="only include rows for this session id")
    args = parser.parse_args()

    rows = []
    try:
        with args.path.open("r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line:
                    rows.append(json.loads(line))
    except FileNotFoundError:
        print(f"No metrics file found at {args.path}", file=sys.stderr)
        return 1

    if args.session:
        rows = [r for r in rows if r.get("sessionId") == args.session]

    print(f"{'ts':19} {'phase':8} {'prov':8} {'fresh':5} {'estPrompt':>9} {'commit':>7} "
          f"{'pre':>5} {'in':>9} {'out':>7} {'tools':>5} {'sec':>6}")
    tot_in = tot_out = 0
    for r in rows:
        tot_in += max(r["inputTokens"], 0)
        tot_out += max(r["outputTokens"], 0)
        print(f"{r['ts']:19} {r['phase']:8} {r['provider'][:8]:8} {str(r['freshCliSession']):5} "
              f"{r['estPromptTokens']:9} {r['commitBlockChars']//4:7} {r['preambleChars']//4:5} "
              f"{int(r['inputTokens']):9} {int(r['outputTokens']):7} {r['toolCalls']:5} "
              f"{r['durationMs']/1000:6.1f}")
    print(f"TOTAL input={tot_in} output={tot_out} runs={len(rows)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
=======
args = [a for a in sys.argv[1:] if not a.startswith("--")]
path = args[0] if args else os.path.expanduser("~/Library/Application Support/Pluminate/ai/run_metrics.jsonl")
sid = sys.argv[sys.argv.index("--session") + 1] if "--session" in sys.argv else None
rows = [json.loads(l) for l in open(path) if l.strip()]
if sid:
    rows = [r for r in rows if r["sessionId"] == sid]
print(f"{'ts':19} {'phase':8} {'prov':8} {'fresh':5} {'estPrompt':>9} {'commit':>7} {'pre':>5} {'in':>9} {'cache':>9} {'ctx':>9} {'out':>7} {'tools':>5} {'sec':>6}")
tot_in = tot_cache = tot_ctx = tot_out = 0
for r in rows:
    inp = max(int(r.get("inputTokens", 0)), 0)
    cache = max(int(r.get("cacheReadTokens", 0)), 0)
    ctx = max(int(r.get("contextTokens", inp + cache)), 0)
    out = max(int(r.get("outputTokens", 0)), 0)
    tot_in += inp; tot_cache += cache; tot_ctx += ctx; tot_out += out
    print(f"{r['ts']:19} {r['phase']:8} {r['provider'][:8]:8} {str(r['freshCliSession']):5} {r['estPromptTokens']:9} "
          f"{r['commitBlockChars']//4:7} {r['preambleChars']//4:5} {inp:9} {cache:9} {ctx:9} {out:7} "
          f"{r['toolCalls']:5} {r['durationMs']/1000:6.1f}")
print(f"TOTAL input={tot_in} cache={tot_cache} ctx={tot_ctx} output={tot_out} runs={len(rows)}")
>>>>>>> Stashed changes
