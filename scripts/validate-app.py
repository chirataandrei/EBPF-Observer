#!/usr/bin/env python3
"""Check the observer's application metrics (--app) against known answers.

The scenarios workload runs under the observer from its first instruction
(observer --tree --app ... -- sh -c 'producer & consumer...'), with
parameters that make the answers known in advance:

  every message   published = started = finished = SC_MESSAGES
  SC_MARK_EVERY   one marker call in N
  SC_DELAY_US     processing time is the sleep; over shared memory the
                  backlog is the circular buffer (100 messages) and a
                  message waits about 100 consumer cycles
  SC_CONSUMERS    over Unix sockets every consumer gets its share

Usage: scripts/validate-app.py [BIN_DIR [DELAY_US]]   (run as root, after bazel build)
Prints a Markdown table; exits with 1 if any check fails.

BIN_DIR holds the sc-* binaries (default bazel-bin/scenarios). They must
be built for the kernel's architecture: uprobes cannot be put on binaries
that run under emulation, and the observer refuses to try.
"""
import json
import os
import statistics
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OBSERVER = os.path.join(ROOT, "bazel-bin/observer/observer")
# Capacity of the shm variant's circular buffer (scenarios/shm/utils.h).
BUFFER_LIMIT = 100

failed = 0


def run(bin_dir, ipc, env, consumers=1):
    """Sample lines of the producer and of each consumer."""
    producer = os.path.join(bin_dir, f"sc-{ipc}-producer")
    consumer = os.path.join(bin_dir, f"sc-{ipc}-consumer")
    script = (f"{producer} & sleep 0.3; " +
              "".join(f"{consumer} & " for _ in range(consumers)) + "wait")
    with tempfile.NamedTemporaryFile(suffix=".json") as out:
        proc = subprocess.run(
            [OBSERVER, "-q", "-i", "200", "--tree", "--app", producer,
             "--app", consumer, "-o", out.name, "--", "/bin/sh", "-c",
             script],
            env=dict(os.environ, SC_CONSUMERS=str(consumers), **env),
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
            check=False)
        lines = [json.loads(x) for x in open(out.name) if x.strip()]
    if proc.returncode:
        sys.exit(f"sc-{ipc} {env}: observer exit {proc.returncode}\n"
                 f"{proc.stderr}")
    by_pid = {}
    for row in lines:
        if row.get("event") == "sample":
            by_pid.setdefault(row["pid"], []).append(row)
    # A process is "sh" until it execs: its last name is the real one.
    prod = [s for s in by_pid.values() if "produc" in s[-1]["comm"]]
    cons = [s for s in by_pid.values() if "consum" in s[-1]["comm"]]
    if len(prod) != 1 or len(cons) != consumers:
        sys.exit(f"sc-{ipc} {env}: saw {len(prod)} producers and "
                 f"{len(cons)} consumers\n{proc.stderr}")
    return prod[0], cons


def total(samples, key):
    return sum(s.get(key, 0) for s in samples)


def weighted_avg(samples, avg_key, hist_key):
    """Average over a run from the per-interval averages."""
    n = [sum(s[hist_key]) for s in samples]
    if not sum(n):
        return 0.0
    return sum(s[avg_key] * k for s, k in zip(samples, n)) / sum(n)


def check(test, metric, observed, low, high=None):
    global failed
    high = low if high is None else high
    ok = low <= observed <= high
    failed += not ok
    expected = f"{low:g}" if low == high else f"{low:g}..{high:g}"
    shown = f"{observed:.1f}" if isinstance(observed, float) else observed
    print(f"| {test} | {metric} | {shown} | {expected} | "
          f"{'yes' if ok else 'NO'} |")


def counts(test, prod, cons, expected):
    check(test, "messages_published", total(prod, "messages_published"),
          expected)
    check(test, "messages_started",
          sum(total(c, "messages_started") for c in cons), expected)
    check(test, "messages_finished",
          sum(total(c, "messages_finished") for c in cons), expected)
    check(test, "latencies recorded",
          sum(sum(s["message_latency_histogram_us"])
              for c in cons for s in c), expected)


def main():
    bin_dir = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else
                              os.path.join(ROOT, "bazel-bin/scenarios"))
    delay_us = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
    if not 1000 <= delay_us <= 5000:
        sys.exit("DELAY_US must be between 1000 and 5000 for the 1–10 ms bucket")

    print("| test | metric | observer | expected | ok |")
    print("|---|---|---:|---:|:-:|")

    n = 200000
    for ipc in ("unix", "shm"):
        test = f"{ipc}, {n} messages"
        prod, cons = run(bin_dir, ipc, {"SC_MESSAGES": str(n)})
        counts(test, prod, cons, n)

    test = f"unix, {n} messages, SC_MARK_EVERY=10"
    prod, cons = run(bin_dir, "unix",
                     {"SC_MESSAGES": str(n), "SC_MARK_EVERY": "10"})
    counts(test, prod, cons, n // 10)

    n = 3000
    test = f"shm, {n} messages, SC_DELAY_US={delay_us}"
    prod, cons = run(bin_dir, "shm",
                     {"SC_MESSAGES": str(n), "SC_DELAY_US": str(delay_us)})
    counts(test, prod, cons, n)
    work = weighted_avg(cons[0], "processing_time_avg_us",
                        "processing_time_histogram_us")
    # The sleep, plus what it takes to fall asleep and wake up.
    check(test, "processing_time_avg_us", work, delay_us, 1.5 * delay_us)
    check(test, "processing times of 1 ms .. 10 ms",
          sum(s["processing_time_histogram_us"][4] for s in cons[0]),
          0.98 * n, n)
    # The producer is far faster: the buffer stays full until the end.
    depths = [s["queue_depth"] for s in cons[0][:-1] if "queue_depth" in s]
    if not depths:
        sys.exit(f"{test}: no queue depth samples")
    check(test, "queue_depth, median of the samples",
          statistics.median(depths), BUFFER_LIMIT - 5, BUFFER_LIMIT + 1)
    check(test, "queue_depth, largest", max(depths), BUFFER_LIMIT - 5,
          BUFFER_LIMIT + 1)
    # A cycle includes work, the next dequeue and probe overhead. Estimate
    # its duration from throughput, excluding the initial fill and drain.
    busy = [s for s in cons[0] if s["messages_started"]]
    ratios = [s["message_latency_avg_us"] * s["messages_started"]
              / (1000 * s["interval_ms"]) for s in busy[1:-1] if s["interval_ms"]]
    if not ratios:
        sys.exit(f"{test}: no complete consumer intervals")
    check(test, "message latency / consumer cycle, median of the samples",
          statistics.median(ratios), BUFFER_LIMIT - 2.0, BUFFER_LIMIT + 4.0)

    n = 300000
    test = f"unix, {n} messages, 3 consumers"
    prod, cons = run(bin_dir, "unix", {"SC_MESSAGES": str(n)}, consumers=3)
    counts(test, prod, cons, n)
    for i, c in enumerate(cons):
        check(test, f"messages_started, consumer {i + 1}",
              total(c, "messages_started"), n // 3)

    if failed:
        print(f"\n{failed} check(s) failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
