#!/usr/bin/env python3
"""Check the observer's scheduler metrics against the kernel's own accounting.

Each test program from testloads/ runs under the observer in spawn mode
(observer -- PROGRAM), so the observer sees its whole life. On exit the
program prints what the kernel recorded for its threads (/proc/thread-self
schedstat and sched, read by the test program, never by the observer).
This script sums the observer's samples, compares the two and also checks
the expected shape of each test (cpu_percent, runnable delay, ...).
CPU time and runnable delay may differ from the kernel's by a small gap
per wakeup or preemption (see WAKE_GAP_MS).

Usage: scripts/validate-sched.py [SECONDS]   (run as root, after bazel build)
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

# A wakeup that makes the CPU reschedule at once (an idle CPU, or a task
# that gets preempted) updates the run queue clock, and schedule() then
# skips its own update. The kernel's accounting therefore switches tasks
# at the time of the wakeup, the observer at the real switch, a few
# microseconds to tens of microseconds later (more in a virtual machine):
# - a woken task: the kernel books that gap as CPU time, not as run_delay;
#   the observer may be below the kernel's CPU time and above its
#   run_delay by up to this much per voluntary switch;
# - a preempted task: the kernel stops its CPU time and starts its
#   run_delay early; the observer may be above the kernel's CPU time and
#   below its run_delay by up to this much per involuntary switch.
WAKE_GAP_MS = 0.1


def run(cmd, seconds):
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


def avg(samples, key):
    return sum(s[key] for s in samples) / len(samples)


def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    last_cpu = str(os.cpu_count() - 1)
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
        ("sleeper 10 ms", [sleeper, "10", str(seconds)], 1,
         {"cpu_percent": (0, 1), "voluntary_context_switches": (80, 101)}),
        ("sleeper 10 ms + 2 ms work", [sleeper, "10", str(seconds), "2000"],
         1, {"cpu_percent": (14, 18)}),
    ]

    failed = 0
    print("| test | metric | observer | kernel | ok |")
    print("|---|---|---:|---:|:-:|")
    for name, cmd, nthreads, shape in tests:
        total, self, middle = run(cmd, seconds)
        for okey, skey, abs_tol, rel_tol in COMPARE:
            o, k = total[okey], self[skey]
            tol = abs_tol + rel_tol * abs(k)
            ref = f"{k:.3f}"
            woken = WAKE_GAP_MS * self["voluntary"]
            preempted = WAKE_GAP_MS * self["involuntary"]
            if okey == "runnable_delay_ms":
                ok = -tol - preempted <= o - k <= tol + woken
                ref += f" (-{preempted:.1f}..+{woken:.1f} wakeup gap)"
            elif okey == "cpu_time_ms":
                ok = -tol - woken <= o - k <= tol + preempted
                ref += f" (-{woken:.1f}..+{preempted:.1f} wakeup gap)"
            else:
                ok = abs(o - k) <= tol
            failed += not ok
            print(f"| {name} | {okey} | {o:.3f} | {ref} | "
                  f"{'yes' if ok else 'NO'} |")
        for key, (lo, hi) in shape.items():
            v = avg(middle, key)
            ok = lo <= v <= hi
            failed += not ok
            print(f"| {name} | {key} per interval | {v:.1f} | "
                  f"{lo}..{hi} | {'yes' if ok else 'NO'} |")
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
