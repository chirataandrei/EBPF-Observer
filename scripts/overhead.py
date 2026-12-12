#!/usr/bin/env python3
"""Measure what the observer costs the workload it observes.

Usage: scripts/overhead.py [-n RUNS] [-o OUT.json] [--levels L1,L2,...]
                           [WORKLOAD:IPC ...]
  default workloads: market-data-long:unix market-data-long:shm
                     io-intensive:unix

Every workload does a fixed amount of work (a fixed number of messages),
so its cost is the time it needs. Each one is run RUNS times at every
level, the levels interleaved so that a drift of the machine hits them
all alike:

  none         no observer
  idle         observer running with its defaults, attached to another
               (sleeping) process: what a bystander pays
  syscall      only the syscall counters of TODO 1-6
               (--no-sched --per-syscall 0 --top 0)
  sched        plus the scheduler programs (--per-syscall 0 --top 0)
  per-syscall  plus the per-syscall table (--top 0)
  default      plus slow syscall events: the observer's defaults
  stress       an event with a user stack for every syscall of at least
               1 us (--slow-us 1 --stacks): the ring buffer at its worst

The observer starts the producer and the consumer itself (spawn mode with
--tree), so they are observed from their first instruction. Two figures
are taken from every run, by the shell that starts the workload:
  wall  seconds from the start of the consumer until it exits
  cpu   user + system CPU seconds of producer and consumer together

One more run per workload uses --self-stats: the kernel's own count of
runs and run time of every BPF program gives the cost per event in ns.
That run is not timed, because collecting those statistics costs too.

Prints Markdown tables and writes the raw figures to OUT.json (default
runs/overhead/overhead.json, so that the figures of the report in
results/overhead/ are not overwritten), which scripts/plot.py turns into a
chart.
"""
import argparse
import json
import os
import platform
import signal
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bazel-bin")
OBSERVER = os.path.join(BIN, "observer", "observer")

PREFIX = {"market-data": "md", "market-data-long": "mdl",
          "cpu-intensive": "cpuint", "io-intensive": "io"}
IPC_DIR = {"shm": "shm", "unix": "unix-sock", "net": "net-sock"}

# level -> observer options (None: no observer at all)
LEVELS = {
    "none": None,
    "idle": [],
    "syscall": ["--no-sched", "--per-syscall", "0", "--top", "0"],
    "sched": ["--per-syscall", "0", "--top", "0"],
    "per-syscall": ["--top", "0"],
    "default": [],
    "stress": ["--slow-us", "1", "--stacks"],
}
DEFAULT_WORKLOADS = ["market-data-long:unix", "market-data-long:shm",
                     "io-intensive:unix"]

# Runs the workload and leaves "t0 t1" and the output of the shell's
# `times` (second line: user and system time of the children) in $TIMES.
WRAPPER = r"""
export LC_ALL=C
cd "$DIR" || exit 1
"$PROD" >/dev/null &
sleep 0.5
t0=$EPOCHREALTIME
"$CONS" >/dev/null
t1=$EPOCHREALTIME
wait
{ echo "$t0 $t1"; times; } >"$TIMES"
"""

SUDO = [] if os.geteuid() == 0 else ["sudo"]
RUN_TIMEOUT = 300


def parse_times(path):
    """(wall seconds of the consumer, CPU seconds of the children)."""
    with open(path) as f:
        lines = f.read().split("\n")
    t0, t1 = (float(x) for x in lines[0].split())

    def secs(field):          # 0m1.234s
        minutes, rest = field.split("m")
        return int(minutes) * 60 + float(rest.rstrip("s"))

    user, system = (secs(x) for x in lines[2].split())
    return t1 - t0, user + system


def read_lines(path):
    rows = []
    try:
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line:
                    rows.append(json.loads(line))
    except FileNotFoundError:
        pass
    return rows


def wait_for_meta(path, proc):
    """The observer writes its meta line once it is attached."""
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            sys.exit("observer exited early (need root to load BPF?)")
        if os.path.exists(path) and os.path.getsize(path) > 0:
            return
        time.sleep(0.05)
    sys.exit("observer did not attach within 20 s")


def stop(proc):
    if proc.poll() is None:
        proc.send_signal(signal.SIGINT)
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def run_once(workload, ipc, opts, tmp, idle=False):
    """One run. Returns wall, cpu and what the observer reported."""
    env = dict(os.environ)
    name = f"{PREFIX[workload]}-{ipc}"
    env["DIR"] = os.path.join(ROOT, workload, IPC_DIR[ipc])
    env["PROD"] = os.path.join(BIN, workload, name + "-producer")
    env["CONS"] = os.path.join(BIN, workload, name + "-consumer")
    env["TIMES"] = times = os.path.join(tmp, "times")
    out = os.path.join(tmp, "out.json")
    for path in (times, out):
        if os.path.exists(path):
            os.unlink(path)

    shell = ["bash", "-c", WRAPPER]
    bystander = observer = None
    try:
        if opts is None:
            subprocess.run(shell, env=env, check=True, timeout=RUN_TIMEOUT)
        elif idle:
            bystander = subprocess.Popen(["sleep", "3600"])
            observer = subprocess.Popen(
                SUDO + [OBSERVER, "-q", "-o", out] + opts
                + [str(bystander.pid)])
            wait_for_meta(out, observer)
            subprocess.run(shell, env=env, check=True, timeout=RUN_TIMEOUT)
        else:
            subprocess.run(
                SUDO + [OBSERVER, "-q", "-t", "-o", out] + opts + ["--"]
                + shell, env=env, check=True, timeout=RUN_TIMEOUT)
    finally:
        if observer:
            stop(observer)
        if bystander:
            bystander.kill()
            bystander.wait()

    wall, cpu = parse_times(times)
    res = {"wall_s": wall, "cpu_s": cpu}
    if opts is not None and not idle:
        rows = read_lines(out)
        samples = [r for r in rows if r.get("event") == "sample"]
        res["syscalls"] = sum(r["syscall_count"] for r in samples)
        res["dropped"] = sum(r["dropped_events"] for r in samples)
        res["switches"] = sum(r.get("context_switches", 0) for r in samples)
        res["rows"] = rows
    return res


def self_stats(workload, ipc, tmp):
    """Per-program run counts and times over one run with --self-stats."""
    res = run_once(workload, ipc, ["--self-stats"], tmp)
    progs = {}
    bpf_ms = obs_ms = 0.0
    for r in res["rows"]:
        if r.get("event") != "observer_stats":
            continue
        bpf_ms += r["bpf_time_ms"]
        obs_ms += r["observer_cpu_ms"]
        for p in r["programs"]:
            agg = progs.setdefault(p["name"], {"run_cnt": 0, "run_ms": 0.0})
            agg["run_cnt"] += p["run_cnt"]
            agg["run_ms"] += p["run_time_ms"]
    return {
        "wall_s": res["wall_s"],
        "cpu_s": res["cpu_s"],
        "syscalls": res["syscalls"],
        "bpf_time_ms": bpf_ms,
        "observer_cpu_ms": obs_ms,
        "programs": [
            {"name": n, "run_cnt": a["run_cnt"], "run_time_ms": a["run_ms"],
             "avg_ns": 1e6 * a["run_ms"] / a["run_cnt"] if a["run_cnt"]
             else 0.0}
            for n, a in progs.items()],
    }


def measure(workload, ipc, levels, runs, tmp):
    data = {lv: {"wall_s": [], "cpu_s": [], "syscalls": [], "dropped": [],
                 "switches": []} for lv in levels}
    for i in range(runs):
        for lv in levels:
            print(f"  run {i + 1}/{runs} {lv}", file=sys.stderr, flush=True)
            res = run_once(workload, ipc, LEVELS[lv], tmp, idle=lv == "idle")
            for key in data[lv]:
                if key in res:
                    data[lv][key].append(res[key])
            # let sockets and shared memory of this run go away
            time.sleep(0.3)
    print("  self-stats run", file=sys.stderr, flush=True)
    return {
        "workload": workload,
        "ipc": ipc,
        "levels": [dict(level=lv, options=" ".join(LEVELS[lv] or []),
                        **data[lv]) for lv in levels],
        "self_stats": self_stats(workload, ipc, tmp),
    }


def med(values):
    return statistics.median(values) if values else 0.0


def dev(values):
    return statistics.stdev(values) if len(values) > 1 else 0.0


def report(result):
    """Markdown tables for a result (as loaded from OUT.json)."""
    for w in result["workloads"]:
        levels = {lv["level"]: lv for lv in w["levels"]}
        base = levels.get("none")
        print(f"### {w['workload']} {w['ipc']} "
              f"({result['runs']} runs per level)")
        print()
        print("| level | observer options | wall s (median ± stdev) "
              "| slowdown | cpu s (median ± stdev) | cpu added "
              "| syscalls observed | added ns/syscall | lost events |")
        print("|---|---|--:|--:|--:|--:|--:|--:|--:|")
        for lv in w["levels"]:
            wall, cpu = med(lv["wall_s"]), med(lv["cpu_s"])
            slow = added = per = "–"
            calls = int(med(lv["syscalls"])) if lv["syscalls"] else 0
            if base and lv is not base:
                bw, bc = med(base["wall_s"]), med(base["cpu_s"])
                slow = f"{100 * (wall / bw - 1):+.1f}%"
                added = f"{100 * (cpu / bc - 1):+.1f}%"
                if calls:
                    per = f"{1e9 * (cpu - bc) / calls:.0f}"
            opts = f"`{lv['options']}`" if lv["options"] else ""
            if lv["level"] == "none":
                opts = "no observer"
            elif lv["level"] == "idle":
                opts = "attached to another process"
            print(f"| {lv['level']} | {opts} "
                  f"| {wall:.3f} ± {dev(lv['wall_s']):.3f} | {slow} "
                  f"| {cpu:.3f} ± {dev(lv['cpu_s']):.3f} | {added} "
                  f"| {calls if calls else '–'} | {per} "
                  f"| {int(med(lv['dropped'])) if lv['dropped'] else '–'} |")
        print()

        s = w["self_stats"]
        print(f"BPF programs during one `--self-stats` run "
              f"({s['wall_s']:.2f} s, {s['syscalls']} syscalls observed): "
              f"{s['bpf_time_ms']:.1f} ms in BPF programs system wide, "
              f"{s['observer_cpu_ms']:.1f} ms of CPU in the observer "
              f"process.")
        print()
        print("| program | runs | total ms | ns per run |")
        print("|---|--:|--:|--:|")
        for p in sorted(s["programs"], key=lambda p: -p["run_time_ms"]):
            print(f"| `{p['name']}` | {p['run_cnt']} "
                  f"| {p['run_time_ms']:.2f} | {p['avg_ns']:.0f} |")
        print()


def main():
    ap = argparse.ArgumentParser(
        description="Overhead of the observer on the workloads.")
    ap.add_argument("-n", "--runs", type=int, default=5)
    ap.add_argument("-o", "--output",
                    default=os.path.join(ROOT, "runs", "overhead",
                                         "overhead.json"))
    ap.add_argument("--levels", default=",".join(LEVELS),
                    help="comma separated subset of: " + ", ".join(LEVELS))
    ap.add_argument("--report", metavar="FILE",
                    help="only print the tables of an earlier OUT.json")
    ap.add_argument("workloads", nargs="*", default=DEFAULT_WORKLOADS,
                    metavar="WORKLOAD:IPC")
    args = ap.parse_args()

    if args.report:
        with open(args.report) as f:
            report(json.load(f))
        return

    levels = args.levels.split(",")
    for lv in levels:
        if lv not in LEVELS:
            ap.error(f"unknown level {lv}")
    pairs = []
    for spec in args.workloads:
        workload, _, ipc = spec.partition(":")
        if workload not in PREFIX or ipc not in IPC_DIR:
            ap.error(f"bad workload {spec} (want WORKLOAD:IPC)")
        pairs.append((workload, ipc))

    subprocess.run(["bazel", "build", "//..."], cwd=ROOT, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    updates = os.path.join(ROOT, "market-data-long", "updates.txt")
    if any(w == "market-data-long" for w, _ in pairs) and \
            not os.path.exists(updates):
        subprocess.run([os.path.join(ROOT, "market-data-long",
                                     "gen-updates.sh")], check=True)

    result = {
        "kernel": platform.release(),
        "machine": platform.machine(),
        "cpus": os.cpu_count(),
        "runs": args.runs,
        "workloads": [],
    }
    with tempfile.TemporaryDirectory(prefix="overhead-") as tmp:
        for workload, ipc in pairs:
            print(f"== {workload} {ipc}", file=sys.stderr, flush=True)
            w = measure(workload, ipc, levels, args.runs, tmp)
            result["workloads"].append(w)

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w") as f:
        json.dump(result, f, indent=1)
        f.write("\n")
    report(result)
    print(f"Raw figures: {args.output}", file=sys.stderr)


if __name__ == "__main__":
    main()
