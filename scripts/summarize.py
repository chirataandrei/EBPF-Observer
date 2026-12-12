#!/usr/bin/env python3
"""Summarize results/*.json (one JSON object per line) as Markdown tables.

Usage: scripts/summarize.py [results_dir]

Only "sample" lines are used (schema 2 also has "meta" and event lines;
schema 1 files have no "event" key and contain only samples). A file that
holds several processes gets one row per process.

Seconds with no syscalls (before the workload starts, after it ends) are
dropped, so the averages describe the time the process was working.
"""
import glob
import json
import os
import sys

BUCKETS = ["<10us", "<100us", "<1ms", "<10ms", ">=10ms"]


def load(path):
    rows = []
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            row = json.loads(line)
            if row.get("event", "sample") == "sample":
                rows.append(row)
    return rows


def by_process(rows):
    """Group samples by pid, keeping first-seen order."""
    groups = {}
    for r in rows:
        groups.setdefault(r["pid"], []).append(r)
    return groups


def summarize(rows):
    active = [r for r in rows if r["syscall_count"] > 0]
    total = sum(r["syscall_count"] for r in active)
    hist = [0] * len(BUCKETS)
    for r in active:
        for i, v in enumerate(r["syscall_duration_histogram"]):
            hist[i] += v
    return {
        "samples": len(rows),
        "active": len(active),
        "total": total,
        "per_sec": total / len(active) if active else 0,
        "errors": sum(r["syscall_errors"] for r in active),
        "unmatched": sum(r["unmatched_exits"] for r in active),
        "start_fail": sum(r["start_failures"] for r in active),
        "hist": hist,
    }


def split_name(path):
    # <workload>-<ipc>-<role>.json, the workload name may contain '-'
    stem = os.path.basename(path)[: -len(".json")]
    workload, ipc, role = stem.rsplit("-", 2)
    return workload, ipc, role


def main():
    results = sys.argv[1] if len(sys.argv) > 1 else "results"
    files = sorted(glob.glob(os.path.join(results, "*.json")))
    if not files:
        sys.exit(f"no .json files in {results}")

    data = []
    for path in files:
        workload, ipc, role = split_name(path)
        groups = by_process(load(path))
        for pid, rows in groups.items():
            label = role
            if len(groups) > 1:
                label = f"{role}:{rows[0].get('comm', pid)}"
            data.append((workload, ipc, label, summarize(rows)))

    print("| workload | ipc | role | active s | total calls | calls/s "
          "| errors | unmatched | start fail |")
    print("|---|---|---|--:|--:|--:|--:|--:|--:|")
    for w, ipc, role, s in data:
        print(f"| {w} | {ipc} | {role} | {s['active']} | {s['total']} "
              f"| {s['per_sec']:.0f} | {s['errors']} | {s['unmatched']} "
              f"| {s['start_fail']} |")

    print()
    print("Syscall duration distribution (% of completed syscalls)")
    print()
    print("| workload | ipc | role | " + " | ".join(BUCKETS) + " |")
    print("|---|---|---|" + "--:|" * len(BUCKETS))
    for w, ipc, role, s in data:
        n = sum(s["hist"])
        pct = [f"{100 * v / n:.2f}" if n else "-" for v in s["hist"]]
        print(f"| {w} | {ipc} | {role} | " + " | ".join(pct) + " |")


if __name__ == "__main__":
    main()
