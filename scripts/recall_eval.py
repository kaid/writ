#!/usr/bin/env python3
"""Evaluate Writ cross-session recall against a local JSON question set.

Usage:
  scripts/recall_eval.py --binary ./writ --eval ~/.writ/recall-eval.json --k 5

Private evaluation files belong outside the repository (they contain session ids/topics).
Format:
  {"k": 5, "queries": [{"q": "...", "expect_sessions": ["sess-..."], "expect_seq": 3 (optional)}]}
"""
import argparse
import json
import os
import statistics
import subprocess
import time

p = argparse.ArgumentParser()
p.add_argument("--binary", default="./writ")
p.add_argument("--eval", default=os.path.expanduser("~/.writ/recall-eval.json"))
p.add_argument("--k", type=int, default=0)
p.add_argument("--scope", choices=["all", "project", "current"], default="all")
p.add_argument("--cwd", default="", help="Project cwd when --scope=project (default PWD).")
p.add_argument("--json-out", default="")
args = p.parse_args()

data = json.load(open(os.path.expanduser(args.eval)))
k = args.k or int(data.get("k", 5))
queries = data["queries"]
ranks = []
exact_hits = 0
exact_total = 0
misses = []
times = []

for item in queries:
    q = item["q"]
    expected = set(item.get("expect_sessions", []))
    cmd = [args.binary, "recall", "--limit", str(k)]
    if args.scope == "project":
        cmd.append("--project")
        if args.cwd:
            cmd += ["--cwd", args.cwd]
    elif args.scope == "current":
        # `writ recall --session` is explicit; current scope needs a session id in eval item.
        if item.get("session_id"):
            cmd += ["--session", item["session_id"]]
    cmd.append(q)
    t0 = time.perf_counter()
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    times.append((time.perf_counter() - t0) * 1000)
    if proc.returncode != 0:
        misses.append({"q": q, "error": proc.stderr.strip()[:200]})
        ranks.append(0)
        continue
    result = json.loads(proc.stdout)
    hits = result.get("hits", [])[:k]
    seen = []
    first_rank = 0
    for h in hits:
        sid = h.get("session_id", "")
        if sid not in seen:
            seen.append(sid)
        if first_rank == 0 and sid in expected:
            first_rank = len(seen)
    ranks.append(first_rank)
    if "expect_seq" in item:
        exact_total += 1
        if any(h.get("seq") == item["expect_seq"] and h.get("session_id") in expected for h in hits):
            exact_hits += 1
    if first_rank == 0:
        misses.append({"q": q, "expected": sorted(expected), "got": seen[:4], "top": [h.get("snippet", "")[:100] for h in hits[:2]]})

n = len(queries)
hits_at_k = sum(1 for r in ranks if r > 0)
mrr = sum((1.0 / r if r else 0.0) for r in ranks) / n if n else 0.0
sorted_times = sorted(times)
p50 = statistics.median(sorted_times) if sorted_times else 0
p95 = sorted_times[min(len(sorted_times) - 1, int(len(sorted_times) * 0.95))] if sorted_times else 0
report = {
    "queries": n,
    "k": k,
    "scope": args.scope,
    "session_recall_at_k": round(hits_at_k / n, 4) if n else 0,
    "mrr": round(mrr, 4),
    "exact_seq_recall": round(exact_hits / exact_total, 4) if exact_total else None,
    "process_ms": {"mean": round(statistics.mean(times), 1) if times else 0, "p50": round(p50, 1), "p95": round(p95, 1)},
    "misses": misses,
}
text = json.dumps(report, ensure_ascii=False, indent=2)
print(text)
if args.json_out:
    open(args.json_out, "w").write(text + "\n")
