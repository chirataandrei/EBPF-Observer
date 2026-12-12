#!/usr/bin/env python3
"""Plot the observer's results/*.json files as PNG charts.

Usage: scripts/plot.py [results_dir] [-o plots_dir] [--keys K1,K2,...]
                       [--overhead OUT.json]

Reads every <workload>-<ipc>-<role>.json of results_dir (default results)
and writes to plots_dir (default plots):

  histogram-<workload>.png   syscall duration histogram, one line per IPC
  histogram-share.png        the same as shares, every workload side by side
  timeseries-<workload>.png  metrics over time (any numeric key of the
                             sample lines, see --keys), one line per IPC
  syscalls-<workload>.png    the most frequent syscalls of each IPC
  compare-ipc.png            per-second averages of each IPC, per workload
  overhead.png               slowdown per observer level, from the file
                             scripts/overhead.py writes (if it exists)

Only "sample" lines are used; unknown keys are ignored, and a key that a
file does not have is skipped, so old (schema 1) files still plot. A
<...>-both.json file is used only for the roles that have no file of
their own.

Needs matplotlib (sudo apt install python3-matplotlib).
"""
import argparse
import glob
import json
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.ticker import FuncFormatter  # noqa: E402

# One colour per IPC everywhere (identity); a single blue ramp for the
# ordered duration buckets (light = short, dark = long).
IPC_COLOR = {"shm": "#257de0", "unix": "#f47230", "net": "#00b894"}
IPC_ORDER = ["shm", "unix", "net"]
BUCKET_RAMP = ["#84b9f3", "#519ced", "#257de0", "#1757ac", "#0e3d7e"]
INK = "#191919"
INK2 = "#666666"
GRID = "#e7e7e7"
AXIS = "#c2c2c2"

BUCKETS = ["<10us", "<100us", "<1ms", "<10ms", ">=10ms"]
ROLES = ["consumer", "producer"]
DEFAULT_KEYS = ["syscall_count", "cpu_percent", "context_switches",
                "runnable_delay_ms", "off_cpu_blocked_ms"]
# Per-second averages shown by compare-ipc.png: (title, key).
COMPARE = [("syscalls / s", "syscall_count"),
           ("CPU %", "cpu_percent"),
           ("context switches / s", "context_switches"),
           ("blocked ms / s", "off_cpu_blocked_ms")]

plt.rcParams.update({
    "font.family": "sans-serif",
    "font.size": 9,
    "text.color": INK,
    "axes.edgecolor": AXIS,
    "axes.labelcolor": INK2,
    "axes.titlesize": 10,
    "axes.titlecolor": INK,
    "axes.titleweight": "bold",
    "axes.titlelocation": "left",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "axes.grid": True,
    "axes.axisbelow": True,
    "grid.color": GRID,
    "grid.linewidth": 0.8,
    "xtick.color": INK2,
    "ytick.color": INK2,
    "xtick.major.size": 0,
    "ytick.major.size": 0,
    "legend.frameon": False,
    "figure.facecolor": "white",
    "savefig.facecolor": "white",
    "savefig.dpi": 150,
    "lines.linewidth": 2,
    "lines.solid_capstyle": "round",
})


def compact(v, _pos=None):
    """1234567 -> 1.2M, 99.04 -> 99, 0.50 -> 0.5: about three digits."""
    a = abs(v)
    if a >= 1e6:
        s, unit = f"{v / 1e6:.1f}", "M"
    elif a >= 1e4:
        s, unit = f"{v / 1e3:.0f}", "K"
    elif a >= 1e3:
        s, unit = f"{v / 1e3:.1f}", "K"
    elif a >= 100:
        s, unit = f"{v:.0f}", ""
    elif a >= 1:
        s, unit = f"{v:.1f}", ""
    elif a >= 0.01 or v == 0:
        s, unit = f"{v:.2f}", ""
    else:
        return f"{v:.1g}"
    if "." in s:
        s = s.rstrip("0").rstrip(".")
    return (s if s not in ("", "-0") else "0") + unit


def load(path):
    rows = []
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                row = json.loads(line)
            except ValueError:
                continue
            if row.get("event", "sample") == "sample":
                rows.append(row)
    return rows


def role_of(comm, fallback):
    if "consum" in comm:
        return "consumer"
    if "produc" in comm:
        return "producer"
    return fallback


def observed(rows, path):
    """False for a run that recorded nothing (attached too late)."""
    if any(r.get("syscall_count") or r.get("cpu_percent") for r in rows):
        return True
    if path:
        print(f"skipped {path}: no activity recorded", file=sys.stderr)
    return False


def load_results(results):
    """{workload: {(ipc, role): [sample rows]}}"""
    data = {}
    both = []
    for path in sorted(glob.glob(os.path.join(results, "*.json"))):
        stem = os.path.basename(path)[:-len(".json")]
        parts = stem.rsplit("-", 2)
        if len(parts) != 3 or parts[1] not in IPC_COLOR:
            print(f"skipped {path}: not <workload>-<ipc>-<role>.json",
                  file=sys.stderr)
            continue
        workload, ipc, role = parts
        rows = load(path)
        if role == "both":
            both.append((workload, ipc, rows))
        elif role in ROLES and observed(rows, path):
            data.setdefault(workload, {})[(ipc, role)] = rows
    for workload, ipc, rows in both:
        by_pid = {}
        for r in rows:
            by_pid.setdefault(r["pid"], []).append(r)
        for group in by_pid.values():
            role = role_of(group[0].get("comm", ""), None)
            if role and observed(group, None):
                data.setdefault(workload, {}).setdefault((ipc, role), group)
    return data


def seconds(rows):
    """End of each sample, in seconds since the first one started."""
    t, out = 0.0, []
    for r in rows:
        t += r.get("interval_ms", 1000) / 1000
        out.append(t)
    return out


def hist_total(rows):
    h = [0] * len(BUCKETS)
    for r in rows:
        for i, v in enumerate(r["syscall_duration_histogram"]):
            h[i] += v
    return h


def ipcs_of(series):
    return [i for i in IPC_ORDER if any(k[0] == i for k in series)]


def legend(fig, labels_colors, **kw):
    handles = [plt.Line2D([], [], color=c, marker="o", markersize=6,
                          linewidth=2, label=name)
               for name, c in labels_colors]
    fig.legend(handles=handles, loc="upper right", ncol=len(handles),
               bbox_to_anchor=(0.99, 0.995), **kw)


def save(fig, out_dir, name, written):
    path = os.path.join(out_dir, name)
    fig.savefig(path)
    plt.close(fig)
    written.append(path)


def plot_histogram(workload, series, out_dir, written):
    """Calls per duration bucket: one panel per role, one line per IPC."""
    roles = [r for r in ROLES if any(k[1] == r for k in series)]
    fig, axes = plt.subplots(1, len(roles), figsize=(4.6 * len(roles), 3.6),
                             sharey=True, squeeze=False)
    top = max(max(hist_total(rows)) for rows in series.values())
    for ax, role in zip(axes[0], roles):
        for ipc in ipcs_of(series):
            rows = series.get((ipc, role))
            if not rows:
                continue
            ax.plot(range(len(BUCKETS)), hist_total(rows), marker="o",
                    markersize=7, markeredgecolor="white",
                    markeredgewidth=1.5, color=IPC_COLOR[ipc])
        ax.set_title(role)
        ax.set_xticks(range(len(BUCKETS)))
        ax.set_xticklabels(BUCKETS)
        ax.set_xlabel("syscall duration")
        # Counts span six orders of magnitude; 0 stays on the axis.
        ax.set_yscale("symlog", linthresh=1)
        ax.set_ylim(0, max(top, 1) * 3)
        ax.yaxis.set_major_formatter(FuncFormatter(compact))
        ax.grid(axis="x", visible=False)
    axes[0][0].set_ylabel("syscalls (log scale)")
    fig.suptitle(f"{workload}: syscall duration histogram", x=0.01,
                 ha="left", fontsize=11, fontweight="bold")
    legend(fig, [(i, IPC_COLOR[i]) for i in ipcs_of(series)])
    fig.tight_layout(rect=(0, 0, 1, 0.94))
    save(fig, out_dir, f"histogram-{workload}.png", written)


def plot_share(data, out_dir, written):
    """Share of each duration bucket, one bar per workload/ipc/role."""
    bars = []
    for workload in sorted(data):
        for role in ROLES:
            for ipc in IPC_ORDER:
                rows = data[workload].get((ipc, role))
                if not rows:
                    continue
                h = hist_total(rows)
                if sum(h):
                    bars.append((f"{workload}  {ipc}  {role}", h))
    if not bars:
        return
    fig, ax = plt.subplots(figsize=(8.5, max(2.0, 1.1 + 0.3 * len(bars))))
    ys = range(len(bars))
    left = [0.0] * len(bars)
    for b, name in enumerate(BUCKETS):
        share = [100 * h[b] / sum(h) for _, h in bars]
        ax.barh(ys, share, left=left, height=0.62, color=BUCKET_RAMP[b],
                edgecolor="white", linewidth=1.2, label=name)
        left = [x + s for x, s in zip(left, share)]
    ax.set_yticks(ys)
    ax.set_yticklabels([b[0] for b in bars])
    ax.invert_yaxis()
    ax.set_xlim(0, 100)
    ax.set_xlabel("% of completed syscalls")
    ax.grid(axis="y", visible=False)
    ax.legend(loc="lower right", bbox_to_anchor=(1, 1), ncol=len(BUCKETS),
              handlelength=1, columnspacing=1.2)
    fig.suptitle("Syscall duration: share of each bucket", x=0.01,
                 ha="left", fontsize=11, fontweight="bold")
    fig.tight_layout(rect=(0, 0, 1, 0.98))
    save(fig, out_dir, "histogram-share.png", written)


def plot_timeseries(workload, series, keys, out_dir, written):
    """One row per metric, one column per role, one line per IPC."""
    roles = [r for r in ROLES if any(k[1] == r for k in series)]
    keys = [k for k in keys
            if any(isinstance(rows[0].get(k), (int, float))
                   for rows in series.values())]
    if not keys:
        return
    fig, axes = plt.subplots(len(keys), len(roles), squeeze=False,
                             sharex="col",
                             figsize=(4.6 * len(roles), 1.2 + 1.7 * len(keys)))
    for c, role in enumerate(roles):
        for r, key in enumerate(keys):
            ax = axes[r][c]
            for ipc in ipcs_of(series):
                rows = series.get((ipc, role))
                if not rows or not isinstance(rows[0].get(key),
                                              (int, float)):
                    continue
                # Markers keep a run of one or two samples visible.
                ax.plot(seconds(rows), [row[key] for row in rows],
                        marker="o", markersize=4, color=IPC_COLOR[ipc])
            ax.set_ylim(bottom=0)
            ax.yaxis.set_major_formatter(FuncFormatter(compact))
            ax.set_title(key if c == 0 else "", fontsize=9)
            if r == 0:
                ax.annotate(role, xy=(1, 1.04), xycoords="axes fraction",
                            ha="right", va="bottom", color=INK2)
            if r == len(keys) - 1:
                ax.set_xlabel("seconds since the first sample")
    fig.suptitle(f"{workload}: metrics over time (per sample interval)",
                 x=0.01, ha="left", fontsize=11, fontweight="bold")
    legend(fig, [(i, IPC_COLOR[i]) for i in ipcs_of(series)])
    fig.tight_layout(rect=(0, 0, 1, 0.97))
    save(fig, out_dir, f"timeseries-{workload}.png", written)


def syscall_totals(rows):
    """{name: calls} over a run, from the per-syscall table (schema 2)."""
    total = {}
    for r in rows:
        for s in r.get("syscalls", []):
            total[s["name"]] = total.get(s["name"], 0) + s["count"]
    return total


def plot_syscalls(workload, series, out_dir, written, top=6):
    """Most frequent syscalls: a panel per IPC and role, ranked bars."""
    roles = [r for r in ROLES if any(k[1] == r for k in series)]
    ipcs = ipcs_of(series)
    totals = {k: syscall_totals(rows) for k, rows in series.items()}
    if not any(totals.values()):
        return
    fig, axes = plt.subplots(len(roles), len(ipcs), squeeze=False,
                             figsize=(3.4 * len(ipcs), 0.7 + 2.0 * len(roles)))
    for r, role in enumerate(roles):
        for c, ipc in enumerate(ipcs):
            ax = axes[r][c]
            t = totals.get((ipc, role), {})
            ranked = sorted(t.items(), key=lambda kv: -kv[1])[:top]
            names = [n for n, _ in ranked]
            vals = [v for _, v in ranked]
            ax.barh(range(len(vals)), vals, height=0.55,
                    color=IPC_COLOR[ipc])
            for y, v in enumerate(vals):
                ax.annotate(compact(v), xy=(v, y), xytext=(3, 0),
                            textcoords="offset points", va="center",
                            fontsize=8, color=INK2)
            ax.set_yticks(range(len(names)))
            ax.set_yticklabels(names)
            ax.set_ylim(top - 0.5, -0.5)
            ax.set_xlim(0, max(vals) * 1.25 if vals else 1)
            ax.xaxis.set_major_formatter(FuncFormatter(compact))
            ax.grid(axis="y", visible=False)
            ax.set_title(f"{ipc} {role}", fontsize=9)
            if not vals:
                ax.annotate("no syscalls recorded", xy=(0.5, 0.5),
                            xycoords="axes fraction", ha="center",
                            color=INK2)
    fig.suptitle(f"{workload}: most frequent syscalls (calls over the run)",
                 x=0.01, ha="left", fontsize=11, fontweight="bold")
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    save(fig, out_dir, f"syscalls-{workload}.png", written)


def per_second(rows, key):
    """Average of key per second of observed time, or None."""
    rows = [r for r in rows if isinstance(r.get(key), (int, float))]
    secs = sum(r.get("interval_ms", 1000) for r in rows) / 1000
    if not rows or not secs:
        return None
    if key == "cpu_percent":
        return sum(r[key] * r.get("interval_ms", 1000)
                   for r in rows) / secs / 1000
    return sum(r[key] for r in rows) / secs


def plot_compare(data, out_dir, written):
    """Grid: a row per metric, a column per workload; bars per IPC."""
    workloads = sorted(data)
    metrics = [(t, k) for t, k in COMPARE
               if any(per_second(rows, k) is not None
                      for w in workloads for rows in data[w].values())]
    if not workloads or not metrics:
        return
    fig, axes = plt.subplots(len(metrics), len(workloads), squeeze=False,
                             figsize=(1.2 + 3.3 * len(workloads),
                                      0.9 + 1.9 * len(metrics)))
    width = 0.24
    for r, (title, key) in enumerate(metrics):
        for c, workload in enumerate(workloads):
            ax = axes[r][c]
            series = data[workload]
            top = 0
            for i, ipc in enumerate(IPC_ORDER):
                for g, role in enumerate(ROLES):
                    rows = series.get((ipc, role))
                    v = per_second(rows, key) if rows else None
                    if v is None:
                        continue
                    x = g + (i - 1) * (width + 0.03)
                    ax.bar(x, v, width=width, color=IPC_COLOR[ipc])
                    ax.annotate(compact(v), xy=(x, v), xytext=(0, 2),
                                textcoords="offset points", ha="center",
                                fontsize=7, color=INK2)
                    top = max(top, v)
            ax.set_xticks(range(len(ROLES)))
            ax.set_xticklabels(ROLES)
            ax.set_xlim(-0.55, len(ROLES) - 0.45)
            ax.set_ylim(0, top * 1.18 if top else 1)
            ax.yaxis.set_major_formatter(FuncFormatter(compact))
            ax.grid(axis="x", visible=False)
            ax.set_title(title if c == 0 else "", fontsize=9)
            if r == 0:
                ax.annotate(workload, xy=(1, 1.06), xycoords="axes fraction",
                            ha="right", va="bottom", color=INK2)
    fig.suptitle("IPC comparison: averages per second of observed time",
                 x=0.01, ha="left", fontsize=11, fontweight="bold")
    handles = [plt.Rectangle((0, 0), 1, 1, color=IPC_COLOR[i], label=i)
               for i in IPC_ORDER]
    fig.legend(handles=handles, loc="upper right", ncol=len(handles),
               bbox_to_anchor=(0.99, 0.995))
    fig.tight_layout(rect=(0, 0, 1, 0.96))
    save(fig, out_dir, "compare-ipc.png", written)


def median(values):
    s = sorted(values)
    n = len(s)
    return (s[n // 2] + s[(n - 1) // 2]) / 2 if n else 0.0


def plot_overhead(path, out_dir, written):
    """Slowdown against the run without observer, per level."""
    with open(path) as f:
        result = json.load(f)
    workloads = [w for w in result["workloads"]
                 if any(lv["level"] == "none" for lv in w["levels"])]
    if not workloads:
        return
    fig, axes = plt.subplots(1, len(workloads), squeeze=False, sharey=True,
                             figsize=(1.4 + 3.2 * len(workloads), 3.4))
    for ax, w in zip(axes[0], workloads):
        base = median(next(lv for lv in w["levels"]
                           if lv["level"] == "none")["wall_s"])
        levels = [lv for lv in w["levels"] if lv["level"] != "none"]
        ys = range(len(levels))
        slow = [100 * (median(lv["wall_s"]) / base - 1) for lv in levels]
        lo = [100 * (min(lv["wall_s"]) / base - 1) for lv in levels]
        hi = [100 * (max(lv["wall_s"]) / base - 1) for lv in levels]
        ax.barh(ys, slow, height=0.5, color=IPC_COLOR["shm"])
        # Whisker: fastest to slowest run of the level.
        ax.hlines(ys, lo, hi, color=INK, linewidth=1)
        for y, (v, h) in enumerate(zip(slow, hi)):
            ax.annotate(f"{v:+.1f}%", xy=(max(v, h, 0), y), xytext=(4, 0),
                        textcoords="offset points", va="center", fontsize=8,
                        color=INK2)
        ax.axvline(0, color=AXIS, linewidth=1)
        ax.set_yticks(ys)
        ax.set_yticklabels([lv["level"] for lv in levels])
        ax.set_ylim(len(levels) - 0.5, -0.5)
        span = max(hi + [1]) - min(lo + [0])
        ax.set_xlim(min(lo + [0]) - 0.05 * span, max(hi + [1]) + 0.3 * span)
        ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _p: f"{v:.0f}%"))
        ax.grid(axis="y", visible=False)
        ax.set_title(f"{w['workload']} {w['ipc']}", fontsize=9)
        ax.set_xlabel(f"wall time vs no observer ({base:.2f} s)")
    fig.suptitle(f"Observer overhead: slowdown of the workload "
                 f"(median of {result['runs']} runs, whisker = min–max)",
                 x=0.01, ha="left", fontsize=11, fontweight="bold")
    fig.tight_layout(rect=(0, 0, 1, 0.93))
    save(fig, out_dir, "overhead.png", written)


def main():
    ap = argparse.ArgumentParser(description="Plot results/*.json.")
    ap.add_argument("results", nargs="?", default="results")
    ap.add_argument("-o", "--output", default="plots")
    ap.add_argument("--keys", default=",".join(DEFAULT_KEYS),
                    help="numeric sample keys for the time series")
    ap.add_argument("--overhead", metavar="OUT.json",
                    help="file written by scripts/overhead.py (default: "
                         "<results>/overhead/overhead.json)")
    args = ap.parse_args()

    data = load_results(args.results)
    overhead = args.overhead or os.path.join(args.results, "overhead",
                                             "overhead.json")
    if not data and not os.path.exists(overhead):
        sys.exit(f"nothing to plot in {args.results}")

    os.makedirs(args.output, exist_ok=True)
    written = []
    for workload, series in sorted(data.items()):
        plot_histogram(workload, series, args.output, written)
        plot_timeseries(workload, series, args.keys.split(","), args.output,
                        written)
        plot_syscalls(workload, series, args.output, written)
    if data:
        plot_share(data, args.output, written)
        plot_compare(data, args.output, written)
    if os.path.exists(overhead):
        plot_overhead(overhead, args.output, written)
    elif args.overhead:
        sys.exit(f"{overhead}: no such file")
    for path in written:
        print(path)


if __name__ == "__main__":
    main()
