#!/usr/bin/env python3
"""Compare the observer with strace -c, perf trace -s and bpftrace.

Usage: scripts/compare-tools.py [-n RUNS] [--tools T1,T2,...] [--rows K]
                                WORKLOAD IPC
       scripts/compare-tools.py [options] -- COMMAND [ARG...]

The same program, doing the same fixed amount of work, is run under each
tool and on its own. With WORKLOAD IPC the producer is started normally
and the consumer is the program under the tool; with "--" any command is.

Two things are compared:
  - syscall counts per syscall name: they should agree, since all four
    tools count the same kernel events;
  - how long the program runs under each tool: this is what tells ptrace
    (strace stops the process twice per syscall) from in-kernel counting.

How each tool is used:
  observer  observer --per-syscall 512 --top 0 -- CMD      (sum of samples)
  strace    strace -f -c -o OUT CMD
  perf      perf trace -s -o OUT -- CMD
  bpftrace  count() per syscall number on raw_syscalls:sys_enter, filtered
            by the program's comm; numbers are translated with the name
            table the observer build generates (syscall_names.h)

A tool that is missing, fails or sees no syscalls at all (strace and perf
inside some containers) is reported as such and left out of the tables.

Run time of the program: wall time of its process for the bare run; the
time between its start and exit events for the observer and bpftrace;
for strace and perf the wall time of the whole command minus what the
tool needs to run `true`.
"""
import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bazel-bin")
OBSERVER = os.path.join(BIN, "observer", "observer")
NAMES_H = os.path.join(BIN, "observer", "syscall_names.h")

PREFIX = {"market-data": "md", "market-data-long": "mdl",
          "cpu-intensive": "cpuint", "io-intensive": "io"}
IPC_DIR = {"shm": "shm", "unix": "unix-sock", "net": "net-sock"}
TOOLS = ["observer", "strace", "perf", "bpftrace"]
SUDO = [] if os.geteuid() == 0 else ["sudo"]
TIMEOUT = 600

BPFTRACE_PROG = """
tracepoint:raw_syscalls:sys_enter /comm == "%(comm)s"/
{ @calls[args->id] = count(); }
tracepoint:raw_syscalls:sys_exit /comm == "%(comm)s" && args->ret < 0/
{ @errors[args->id] = count(); }
tracepoint:sched:sched_process_exec /comm == "%(comm)s"/
{ if (@start == 0) { @start = nsecs; } }
tracepoint:sched:sched_process_exit /comm == "%(comm)s"/
{ @end = nsecs; }
END { printf("elapsed_ns %%lld\\n", @end - @start);
      clear(@start); clear(@end); }
"""


class Unusable(Exception):
    """The tool cannot be used here; the message says why."""


def syscall_names():
    """Number -> name, as the running kernel numbers them."""
    names = {}
    with open(NAMES_H) as f:
        for m in re.finditer(r'\[(\d+)\] = "(\w+)"', f.read()):
            names[int(m.group(1))] = m.group(2)
    return names


def timed(argv, cwd, check=True):
    """Run argv; returns (wall seconds, CompletedProcess)."""
    t0 = time.monotonic()
    p = subprocess.run(argv, cwd=cwd, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE, text=True, errors="replace",
                       timeout=TIMEOUT)
    wall = time.monotonic() - t0
    if check and p.returncode:
        lines = [x.strip() for x in p.stderr.split("\n") if x.strip()]
        why = lines[0][:100] if lines else "no message"
        raise Unusable(f"exit status {p.returncode}: {why}")
    return wall, p


# Each run_* returns (calls per name, errors per name, run time in s or
# None when it has to be derived from the wall time of the whole command).

def run_observer(cmd, cwd, out):
    timed(SUDO + [OBSERVER, "-q", "--per-syscall", "512", "--top", "0",
                  "-o", out, "--"] + cmd, cwd)
    calls, errors = {}, {}
    start = end = None
    with open(out) as f:
        for line in f:
            row = json.loads(line)
            ev = row.get("event")
            if ev in ("process_start", "process_exec") and start is None:
                start = row["ktime_ns"]
            elif ev == "process_exit":
                end = row["ktime_ns"]
            elif ev == "sample":
                for s in row.get("syscalls", []):
                    calls[s["name"]] = calls.get(s["name"], 0) + s["count"]
                    errors[s["name"]] = (errors.get(s["name"], 0)
                                         + s["errors"])
    elapsed = (end - start) / 1e9 if start and end else None
    return calls, errors, elapsed


def parse_strace(text):
    """The table of strace -c: % time, seconds, usecs/call, calls,
    [errors], syscall."""
    calls, errors = {}, {}
    for line in text.split("\n"):
        f = line.split()
        if len(f) not in (5, 6) or not f[3].isdigit() or f[-1] == "total":
            continue
        calls[f[-1]] = calls.get(f[-1], 0) + int(f[3])
        if len(f) == 6:
            errors[f[-1]] = errors.get(f[-1], 0) + int(f[4])
    return calls, errors


def run_strace(cmd, cwd, out):
    wall, _ = timed(["strace", "-f", "-c", "-o", out] + cmd, cwd)
    with open(out) as f:
        calls, errors = parse_strace(f.read())
    return calls, errors, ("wall", wall)


def parse_perf(text):
    """Summary of perf trace -s: one table per thread, rows of
    syscall, calls, [errors], total, min, avg, max, stddev."""
    calls, errors = {}, {}
    for line in text.split("\n"):
        f = line.split()
        if len(f) < 6 or not f[1].isdigit() or not f[-1].endswith("%"):
            continue
        calls[f[0]] = calls.get(f[0], 0) + int(f[1])
        if f[2].isdigit():
            errors[f[0]] = errors.get(f[0], 0) + int(f[2])
    return calls, errors


def run_perf(cmd, cwd, out):
    wall, _ = timed(SUDO + ["perf", "trace", "-s", "-o", out, "--"] + cmd,
                    cwd)
    with open(out) as f:
        calls, errors = parse_perf(f.read())
    return calls, errors, ("wall", wall)


def parse_bpftrace(text, names):
    calls, errors = {}, {}
    elapsed = None
    for line in text.split("\n"):
        m = re.match(r"@(calls|errors)\[(\d+)\]: (\d+)", line)
        if m:
            nr = int(m.group(2))
            name = names.get(nr, f"syscall_{nr}")
            (calls if m.group(1) == "calls" else errors)[name] = \
                int(m.group(3))
        m = re.match(r"elapsed_ns (-?\d+)", line)
        if m and int(m.group(1)) > 0:
            elapsed = int(m.group(1)) / 1e9
    return calls, errors, elapsed


def run_bpftrace(cmd, cwd, out):
    # The kernel truncates comm to 15 characters.
    comm = os.path.basename(cmd[0])[:15]
    if any(" " in c for c in cmd):
        raise Unusable("bpftrace -c cannot pass arguments with spaces")
    timed(SUDO + ["bpftrace", "-o", out, "-e",
                  BPFTRACE_PROG % {"comm": comm}, "-c", " ".join(cmd)], cwd)
    with open(out) as f:
        return parse_bpftrace(f.read(), syscall_names())


RUNNERS = {"observer": run_observer, "strace": run_strace,
           "perf": run_perf, "bpftrace": run_bpftrace}
# What to run to learn how long a tool takes around the traced program.
STARTUP = {
    "strace": lambda out: ["strace", "-f", "-c", "-o", out],
    "perf": lambda out: SUDO + ["perf", "trace", "-s", "-o", out, "--"],
}


class Target:
    """What is measured: a command, and for a workload its producer."""

    def __init__(self, cmd, cwd=None, producer=None):
        # Resolve the program so every tool runs the same file.
        if os.sep in cmd[0]:
            path = os.path.abspath(cmd[0])
        else:
            path = shutil.which(cmd[0])
        if not path or not os.access(path, os.X_OK):
            sys.exit(f"{cmd[0]}: command not found")
        self.cmd = [path] + cmd[1:]
        self.cwd = cwd
        self.producer = producer

    def run(self, fn):
        """Run fn() while the producer (if any) is serving."""
        prod = None
        if self.producer:
            prod = subprocess.Popen([self.producer], cwd=self.cwd,
                                    stdout=subprocess.DEVNULL)
            time.sleep(0.5)
        try:
            return fn()
        finally:
            if prod:
                try:
                    prod.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    prod.kill()
                    prod.wait()
                # let sockets and shared memory of this run go away
                time.sleep(0.5)


def measure(target, tools, runs, tmp):
    """Returns {tool: {"calls", "errors", "times"} or {"unusable": why}}."""
    true = shutil.which("true")
    bare_true = min(timed([true], None)[0] for _ in range(3))

    res = {"bare": {"times": []}}
    for i in range(runs):
        print(f"  run {i + 1}/{runs} bare", file=sys.stderr, flush=True)
        wall, _ = target.run(lambda: timed(target.cmd, target.cwd,
                                           check=False))
        res["bare"]["times"].append(wall)

    for tool in tools:
        out = os.path.join(tmp, tool + ".out")
        entry = {"calls": {}, "errors": {}, "times": []}
        try:
            if tool != "observer" and not shutil.which(tool):
                raise Unusable("not installed")
            around = 0.0
            if tool in STARTUP:
                around = min(timed(STARTUP[tool](out) + [true], None)[0]
                             for _ in range(3)) - bare_true
            for i in range(runs):
                print(f"  run {i + 1}/{runs} {tool}", file=sys.stderr,
                      flush=True)
                if os.path.exists(out):
                    os.unlink(out)
                calls, errors, elapsed = target.run(
                    lambda: RUNNERS[tool](target.cmd, target.cwd, out))
                if not sum(calls.values()):
                    raise Unusable("ran, but saw no syscalls")
                if isinstance(elapsed, tuple):
                    elapsed = elapsed[1] - around
                entry["calls"], entry["errors"] = calls, errors
                if elapsed is not None:
                    entry["times"].append(elapsed)
        except (Unusable, OSError, subprocess.TimeoutExpired) as e:
            entry = {"unusable": str(e)}
        res[tool] = entry
    return res


def report(title, res, tools, rows):
    ok = [t for t in tools if "unusable" not in res[t]]
    print(f"### {title}")
    print()
    for t in tools:
        if t not in ok:
            print(f"- `{t}`: not usable here ({res[t]['unusable']})")
    if len(ok) < len(tools):
        print()
    if not ok:
        return

    ref = ok[0]
    names = sorted(set().union(*(res[t]["calls"] for t in ok)),
                   key=lambda n: (-max(res[t]["calls"].get(n, 0)
                                       for t in ok), n))
    print("Syscalls (calls per name)")
    print()
    print("| syscall | " + " | ".join(ok) + " |")
    print("|---|" + "--:|" * len(ok))
    for n in names[:rows]:
        print(f"| `{n}` | "
              + " | ".join(str(res[t]["calls"].get(n, 0)) for t in ok)
              + " |")
    if len(names) > rows:
        print(f"| *{len(names) - rows} more* | " + " | ".join(
            str(sum(res[t]["calls"].get(n, 0) for n in names[rows:]))
            for t in ok) + " |")
    totals = {t: sum(res[t]["calls"].values()) for t in ok}
    print("| **total** | " + " | ".join(f"**{totals[t]}**" for t in ok)
          + " |")
    print("| errors | " + " | ".join(
        str(sum(res[t]["errors"].values())) for t in ok) + " |")
    if len(ok) > 1:
        cells = ["–"]
        for t in ok[1:]:
            d = totals[t] - totals[ref]
            cells.append(f"{d:+d} ({100 * d / totals[ref]:+.3f}%)")
        print(f"| total vs {ref} | " + " | ".join(cells) + " |")
    print()

    base = statistics.median(res["bare"]["times"])
    print("Run time of the program")
    print()
    print("| run | median s | min–max s | vs bare |")
    print("|---|--:|--:|--:|")
    for t in ["bare"] + ok:
        times = res[t]["times"]
        if not times:
            print(f"| {t} | – | – | – |")
            continue
        m = statistics.median(times)
        ratio = "–" if t == "bare" else f"{m / base:.2f}x"
        print(f"| {t} | {m:.3f} | {min(times):.3f}–{max(times):.3f} "
              f"| {ratio} |")
    print()


def main():
    argv = sys.argv[1:]
    cmd = None
    if "--" in argv:
        i = argv.index("--")
        argv, cmd = argv[:i], argv[i + 1:]

    ap = argparse.ArgumentParser(
        description="Compare the observer with strace, perf trace and "
                    "bpftrace on the same program.",
        usage="%(prog)s [options] WORKLOAD IPC | [options] -- COMMAND...")
    ap.add_argument("-n", "--runs", type=int, default=3)
    ap.add_argument("--tools", default=",".join(TOOLS),
                    help="comma separated subset of: " + ", ".join(TOOLS))
    ap.add_argument("--rows", type=int, default=10,
                    help="syscalls listed in the table (default 10)")
    ap.add_argument("-o", "--output", metavar="OUT.json",
                    help="also write the raw figures as JSON")
    ap.add_argument("workload", nargs="*", metavar="WORKLOAD IPC")
    args = ap.parse_args(argv)

    tools = args.tools.split(",")
    for t in tools:
        if t not in TOOLS:
            ap.error(f"unknown tool {t}")

    subprocess.run(["bazel", "build", "//..."], cwd=ROOT, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    if cmd:
        if args.workload:
            ap.error("give either WORKLOAD IPC or -- COMMAND")
        target = Target(cmd)
        title = " ".join(cmd)
    else:
        if len(args.workload) != 2 or args.workload[0] not in PREFIX \
                or args.workload[1] not in IPC_DIR:
            ap.error("want WORKLOAD IPC or -- COMMAND")
        workload, ipc = args.workload
        if workload == "market-data-long" and not os.path.exists(
                os.path.join(ROOT, workload, "updates.txt")):
            subprocess.run([os.path.join(ROOT, workload, "gen-updates.sh")],
                           check=True)
        name = os.path.join(BIN, workload, f"{PREFIX[workload]}-{ipc}")
        target = Target([name + "-consumer"],
                        cwd=os.path.join(ROOT, workload, IPC_DIR[ipc]),
                        producer=name + "-producer")
        title = f"{workload} {ipc} consumer"

    with tempfile.TemporaryDirectory(prefix="compare-") as tmp:
        res = measure(target, tools, args.runs, tmp)
    report(title, res, tools, args.rows)
    if args.output:
        with open(args.output, "w") as f:
            json.dump({"title": title, "runs": args.runs, "tools": res}, f,
                      indent=1)
            f.write("\n")


if __name__ == "__main__":
    main()
