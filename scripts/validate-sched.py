#!/usr/bin/env python3
"""Check the observer's scheduler metrics against the kernel's own accounting.

Each test program from testloads/ runs under the observer in spawn mode
(observer -- PROGRAM), so the observer sees its whole life. On exit the
program prints what the kernel recorded for its threads (/proc/thread-self
schedstat and sched, read by the test program, never by the observer).
This script sums the observer's samples, compares the two and also checks
the expected shape of each test (cpu_percent, runnable delay, ...).
For sleeper, the test program also measures how late it wakes up. This
bounds the time between wakeup and scheduling that schedstat can miss.

Usage: scripts/validate-sched.py [SECONDS [SLEEP_MS]]   (run as root, after bazel build)
The default period is 10 ms. With software CPU emulation a longer period
keeps the cost of each wakeup small relative to the work and sleep times.
Prints a Markdown table; exits with 1 if any check fails.
"""

import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OBSERVER = os.path.join(ROOT, "bazel-bin/observer/observer")
TESTS = os.path.join(ROOT, "bazel-bin/testloads")

# observer total key, selfstat key, absolute tolerance, relative tolerance
COMPARE = [
    ("cpu_time_ms", "cpu_ms", 5.0, 0.02),
    ("voluntary_context_switches", "voluntary", 3, 0.02),
    ("involuntary_context_switches", "involuntary", 3, 0.02),
    ("cpu_migrations", "migrations", 3, 0.05),
    ("runnable_delay_ms", "run_delay_ms", 2.0, 0.05),
]

# The kernel adds nothing to run_delay for a wakeup that makes the CPU
# reschedule at once (an idle CPU, or a preempted task): the clock update
# in schedule() is skipped right after the one made by the wakeup. The
# observer times the real gap from sched_wakeup to the switch in. For
# programs without a measured sleep time, allow a small gap per wakeup.
WAKE_GAP_MS = 0.1


def run(cmd):
    with tempfile.NamedTemporaryFile(suffix=".json") as out:
        proc = subprocess.run(
            [OBSERVER, "-q", "-o", out.name, "--"] + cmd,
            stderr=subprocess.PIPE, text=True, check=False)
        lines = [json.loads(l) for l in open(out.name) if l.strip()]
    self = None
    for l in proc.stderr.splitlines():
        if l.startswith('{"selfstat"'):
            self = json.loads(l)
    samples = [l for l in lines if l.get("event") == "sample"]
    if proc.returncode or not self or not samples:
        sys.exit(f"{' '.join(cmd)}: observer exit {proc.returncode}, "
                 f"{len(samples)} samples, selfstat {self}\n{proc.stderr}")
    total = {k: sum(s[k] for s in samples) for k, _, _, _ in COMPARE}
    # cumulative already
    total["cpu_time_ms"] = samples[-1]["cpu_time_ms"]
    # Whole intervals only: the first starts at exec, the last ends early.
    middle = samples[1:-1] or samples
    return total, self, middle


def per_second(samples, key):
    elapsed_ms = sum(s["interval_ms"] for s in samples)
    if key == "cpu_percent":
        return sum(s[key] * s["interval_ms"] for s in samples) / elapsed_ms
    return sum(s[key] for s in samples) * 1000 / elapsed_ms


def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    period = int(sys.argv[2]) if len(sys.argv) > 2 else 10
    if not 1 <= period < 1000:
        sys.exit("SLEEP_MS must be between 1 and 999")
    wakeups = 1000 / period
    work_us = period * 200   # work for one fifth of the sleep time
    last_cpu = str(max(os.sched_getaffinity(0)))
    spin = os.path.join(TESTS, "spin")
    sleeper = os.path.join(TESTS, "sleeper")
    # name, command, threads, expected shape: key -> (low, high) per second
    tests = [
        ("spin 1 thread", [spin, "1", str(seconds)], 2,
         {"cpu_percent": (97, 101)}),
        ("spin 2 threads", [spin, "2", str(seconds)], 3,
         {"cpu_percent": (195, 201)}),
        ("spin 2 threads on 1 CPU",
         ["taskset", "-c", last_cpu, spin, "2", str(seconds)], 3,
         {"cpu_percent": (95, 101), "runnable_delay_ms": (900, 1010),
          "involuntary_context_switches": (50, 100000)}),
        (f"sleeper {period} ms", [sleeper, str(period), str(seconds)], 1,
         {"cpu_percent": (0, 1),
          "voluntary_context_switches": (0.8 * wakeups, wakeups + 1)}),
        (f"sleeper {period} ms + {work_us / 1000:g} ms work",
         [sleeper, str(period), str(seconds), str(work_us)],
         1, {"cpu_percent": (14, 18)}),
    ]

    failed = 0
    print("| test | metric | observer | kernel | ok |")
    print("|---|---|---:|---:|:-:|")
    for name, cmd, nthreads, shape in tests:
        total, self, middle = run(cmd)
        for okey, skey, abs_tol, rel_tol in COMPARE:
            o, k = total[okey], self[skey]
            tol = abs_tol + rel_tol * abs(k)
            ref = f"{k:.3f}"
            if okey == "runnable_delay_ms":
                if cmd[0] == sleeper:
                    gap = self["sleep_overrun_ms"]
                else:
                    gap = WAKE_GAP_MS * self["voluntary"]
                ok = -tol <= o - k <= tol + gap
                ref += f" (+0..{gap:.1f} wakeup gap)"
            else:
                ok = abs(o - k) <= tol
            failed += not ok
            print(f"| {name} | {okey} | {o:.3f} | {ref} | "
                  f"{'yes' if ok else 'NO'} |")
        for key, (lo, hi) in shape.items():
            v = per_second(middle, key)
            ok = lo <= v <= hi
            failed += not ok
            unit = "" if key == "cpu_percent" else " per second"
            print(f"| {name} | {key}{unit} | {v:.1f} | "
                  f"{lo:g}..{hi:g} | {'yes' if ok else 'NO'} |")
        # On or off the CPU, nothing else: per thread, the two add up to
        # the interval.
        v = sum(s["cpu_percent"] * s["interval_ms"] / 100 +
                s["off_cpu_time_ms"] for s in middle)
        v /= sum(s["interval_ms"] for s in middle)
        ok = abs(v - nthreads) <= 0.02 * nthreads
        failed += not ok
        print(f"| {name} | (cpu + off-cpu) / interval | {v:.3f} | "
              f"{nthreads} threads | {'yes' if ok else 'NO'} |")
    if failed:
        print(f"\n{failed} check(s) failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
