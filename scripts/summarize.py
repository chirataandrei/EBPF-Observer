#!/usr/bin/env python3
"""Summarize results/*.json (one JSON object per line) as Markdown tables.

Usage: scripts/summarize.py [results_dir]

Only "sample" lines are used (schema 2 also has "meta" and event lines;
schema 1 files have no "event" key and contain only samples). A file that
holds several processes gets one row per process.

Seconds with no syscalls (before the workload starts, after it ends) are
dropped, so the averages describe the time the process was working.

The scheduler table (files that have cpu_percent) uses every sample: a
CPU-bound process may make no syscalls at all. Rates are per second of
observed time; the last sample of a process that exited covers a partial
interval, which pulls the averages of short runs down a little.

The memory and I/O table (files that have read_bytes) shows totals over
the run; RSS is the largest value any sample saw.

The application table (files recorded with observer --app) shows the
marker calls over the run, the average message latency and processing
time, and the largest queue depth any sample saw.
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
    # Schema 1 has no interval_ms: its samples are one second apart.
    secs = sum(r.get("interval_ms", 1000) for r in active) / 1000
    return {
        "samples": len(rows),
        "active": secs,
        "total": total,
        "per_sec": total / secs if secs else 0,
        "errors": sum(r["syscall_errors"] for r in active),
        "unmatched": sum(r["unmatched_exits"] for r in active),
        "start_fail": sum(r["start_failures"] for r in active),
        "hist": hist,
    }


def sched_summary(rows):
    """Scheduler metrics per second of observed time, or None (schema 1)."""
    if not rows or "cpu_percent" not in rows[0]:
        return None
    secs = sum(r["interval_ms"] for r in rows) / 1000
    if not secs:
        return None

    def rate(key):
        return sum(r[key] for r in rows) / secs

    return {
        "cpu_time_ms": rows[-1]["cpu_time_ms"],
        "cpu_percent": sum(r["cpu_percent"] * r["interval_ms"]
                           for r in rows) / secs / 1000,
        "vol": rate("voluntary_context_switches"),
        "invol": rate("involuntary_context_switches"),
        "migr": rate("cpu_migrations"),
        "runnable": rate("runnable_delay_ms"),
        "blocked": rate("off_cpu_blocked_ms"),
    }


def mem_io_summary(rows):
    """Memory and I/O totals over the run, or None (older files)."""
    if not rows or "read_bytes" not in rows[0]:
        return None

    def total(key):
        return sum(r.get(key, 0) for r in rows)

    return {
        "minor": total("minor_page_faults"),
        "major": total("major_page_faults"),
        "rss": max(r["rss_bytes"] for r in rows),
        "shmem": max(r["rss_shmem_bytes"] for r in rows),
        "read_bytes": total("read_bytes"),
        "write_bytes": total("write_bytes"),
        "read_ops": total("read_operations"),
        "write_ops": total("write_operations"),
        "io_errors": total("io_errors"),
        "block": total("block_io_requests"),
    }


def app_summary(rows):
    """Application marker totals over the run, or None (no --app)."""
    if not rows or "messages_published" not in rows[0]:
        return None

    def total(key):
        return sum(r.get(key, 0) for r in rows)

    def average(avg_key, hist_key):
        # The per-interval averages, weighted by their number of values.
        n = [sum(r[hist_key]) for r in rows]
        if not sum(n):
            return None
        return sum(r[avg_key] * k for r, k in zip(rows, n)) / sum(n)

    return {
        "published": total("messages_published"),
        "started": total("messages_started"),
        "finished": total("messages_finished"),
        "latency": average("message_latency_avg_us",
                           "message_latency_histogram_us"),
        "work": average("processing_time_avg_us",
                        "processing_time_histogram_us"),
        "depth": max((r["queue_depth"] for r in rows if "queue_depth" in r),
                     default=None),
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
                # The last sample: run.sh starts an observed process
                # stopped, so its first one may still carry the shell's
                # name.
                label = f"{role}:{rows[-1].get('comm', pid)}"
            data.append((workload, ipc, label, summarize(rows),
                         sched_summary(rows), mem_io_summary(rows),
                         app_summary(rows)))

    print("| workload | ipc | role | active s | total calls | calls/s "
          "| errors | unmatched | start fail |")
    print("|---|---|---|--:|--:|--:|--:|--:|--:|")
    for w, ipc, role, s, _, _, _ in data:
        print(f"| {w} | {ipc} | {role} | {s['active']:.1f} | {s['total']} "
              f"| {s['per_sec']:.0f} | {s['errors']} | {s['unmatched']} "
              f"| {s['start_fail']} |")

    print()
    print("Syscall duration distribution (% of completed syscalls)")
    print()
    print("| workload | ipc | role | " + " | ".join(BUCKETS) + " |")
    print("|---|---|---|" + "--:|" * len(BUCKETS))
    for w, ipc, role, s, _, _, _ in data:
        n = sum(s["hist"])
        pct = [f"{100 * v / n:.2f}" if n else "-" for v in s["hist"]]
        print(f"| {w} | {ipc} | {role} | " + " | ".join(pct) + " |")

    sched = [(w, ipc, role, c) for w, ipc, role, _, c, _, _ in data if c]
    if sched:
        print_sched(sched)
    mem_io = [(w, ipc, role, m) for w, ipc, role, _, _, m, _ in data if m]
    if mem_io:
        print_mem_io(mem_io)
    app = [(w, ipc, role, a) for w, ipc, role, _, _, _, a in data if a]
    if app:
        print_app(app)


def print_sched(sched):
    print()
    print("Scheduler (per second of observed time)")
    print()
    print("| workload | ipc | role | cpu_time_ms | cpu % | voluntary/s "
          "| involuntary/s | migrations/s | runnable ms/s | blocked ms/s |")
    print("|---|---|---|--:|--:|--:|--:|--:|--:|--:|")
    for w, ipc, role, c in sched:
        print(f"| {w} | {ipc} | {role} | {c['cpu_time_ms']:.0f} "
              f"| {c['cpu_percent']:.1f} | {c['vol']:.0f} "
              f"| {c['invol']:.0f} | {c['migr']:.1f} "
              f"| {c['runnable']:.1f} | {c['blocked']:.0f} |")



def print_mem_io(mem_io):
    print()
    print("Memory and I/O (totals over the run; RSS: largest sample)")
    print()
    print("| workload | ipc | role | minor faults | major faults "
          "| rss KiB | shmem KiB | read bytes | read ops | write bytes "
          "| write ops | io errors | block requests |")
    print("|---|---|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|")
    for w, ipc, role, m in mem_io:
        print(f"| {w} | {ipc} | {role} | {m['minor']} | {m['major']} "
              f"| {m['rss'] // 1024} | {m['shmem'] // 1024} "
              f"| {m['read_bytes']} | {m['read_ops']} "
              f"| {m['write_bytes']} | {m['write_ops']} "
              f"| {m['io_errors']} | {m['block']} |")


def print_app(app):
    def num(v, fmt):
        return "-" if v is None else format(v, fmt)

    print()
    print("Application markers (totals over the run; averages per "
          "message; queue depth: largest sample)")
    print()
    print("| workload | ipc | role | published | started | finished "
          "| latency avg us | processing avg us | max queue depth |")
    print("|---|---|---|--:|--:|--:|--:|--:|--:|")
    for w, ipc, role, a in app:
        print(f"| {w} | {ipc} | {role} | {a['published']} "
              f"| {a['started']} | {a['finished']} "
              f"| {num(a['latency'], '.1f')} | {num(a['work'], '.1f')} "
              f"| {num(a['depth'], 'd')} |")


if __name__ == "__main__":
    main()
