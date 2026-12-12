#!/usr/bin/env python3
"""Check the observer's memory and I/O metrics against known answers.

The test programs from testloads/ run under the observer in spawn mode
(observer -- PROGRAM), so the observer sees their whole life:

  pf-touch  touches a known number of anonymous, file and shared memory
            pages and prints what the kernel counted (getrusage for page
            faults, /proc/self/status for resident memory, both read by
            the test program, never by the observer)
  io-lab    reads and writes known amounts through a file, a pipe and a
            socket pair and prints its own totals
  dd        writes 1000 blocks of 4 KiB

Usage: scripts/validate-mem-io.py [DIR]   (run as root, after bazel build)
Prints a Markdown table; exits with 1 if any check fails.

The tests write their files in a temporary directory under DIR (default
/var/tmp). It must be on a local disk for the block I/O checks to pass: a
directory shared with a VM host (virtiofs, 9p) or a tmpfs never reaches
the block layer.
"""
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OBSERVER = os.path.join(ROOT, "bazel-bin/observer/observer")
TESTS = os.path.join(ROOT, "bazel-bin/testloads")

failed = 0


def run(cmd, tag, cwd, interval="200"):
    """Samples, block_device lines and the line the program printed."""
    out = os.path.join(cwd, "observer.json")
    proc = subprocess.run(
        [OBSERVER, "-q", "-i", interval, "--per-fd", "16", "-o", out, "--"]
        + cmd, cwd=cwd,
        stderr=subprocess.PIPE, text=True, check=False)
    lines = [json.loads(x) for x in open(out) if x.strip()]
    own = None
    for line in proc.stderr.splitlines():
        if tag and line.startswith('{"' + tag + '"'):
            own = json.loads(line)
    samples = [x for x in lines if x.get("event") == "sample"]
    if proc.returncode or not samples or (tag and not own):
        sys.exit(f"{' '.join(cmd)}: observer exit {proc.returncode}, "
                 f"{len(samples)} samples, own line {own}\n{proc.stderr}")
    devices = [x for x in lines if x.get("event") == "block_device"]
    return samples, devices, own


def total(samples, key):
    return sum(s[key] for s in samples)


def check(test, metric, observed, expected, abs_tol=0, rel_tol=0.0,
          at_least=False):
    """One table row; expected is a number, or a text with at_least."""
    global failed
    if at_least:
        ok = observed >= expected
        want = f">= {expected}"
    else:
        ok = abs(observed - expected) <= abs_tol + rel_tol * abs(expected)
        want = str(expected)
    failed += not ok
    print(f"| {test} | {metric} | {observed} | {want} "
          f"| {'yes' if ok else 'NO'} |")


def main():
    print("| test | metric | observer | expected | ok |")
    print("|---|---|---:|---:|:-:|")
    base = sys.argv[1] if len(sys.argv) > 1 else "/var/tmp"
    with tempfile.TemporaryDirectory(prefix="validate-", dir=base) as tmp:
        # Page faults and resident memory. The program holds its memory
        # for 1.5 s after touching it: several samples see the final RSS.
        name = "pf-touch 25600 anon, 2000 file, 5000 shmem pages"
        samples, _, own = run(
            [os.path.join(TESTS, "pf-touch"), "25600", "1500", "2000",
             "5000"], "pftouch", tmp)
        check(name, "minor_page_faults", total(samples, "minor_page_faults"),
              own["minor"], abs_tol=50, rel_tol=0.01)
        check(name, "major_page_faults", total(samples, "major_page_faults"),
              own["major"], abs_tol=5, rel_tol=0.02)
        check(name, "page_faults = minor + major",
              total(samples, "page_faults"),
              total(samples, "minor_page_faults")
              + total(samples, "major_page_faults"))
        check(name, "sum of page_fault_duration_histogram_us",
              sum(sum(s["page_fault_duration_histogram_us"])
                  for s in samples), total(samples, "page_faults"))
        # The middle of the hold: memory is touched, nothing is freed.
        hold = samples[len(samples) - 4]
        for key, kb in (("rss_anon_bytes", own["rss_anon_kb"]),
                        ("rss_file_bytes", own["rss_file_kb"]),
                        ("rss_shmem_bytes", own["rss_shmem_kb"])):
            check(name, key + " while holding", hold[key], kb * 1024,
                  abs_tol=512 * 1024, rel_tol=0.02)
        check(name, "rss_bytes = anon + file + shmem", hold["rss_bytes"],
              hold["rss_anon_bytes"] + hold["rss_file_bytes"]
              + hold["rss_shmem_bytes"])
        first = samples[0]["rss_anon_bytes"]
        check(name, "rss_anon_bytes growth (first sample to hold)",
              hold["rss_anon_bytes"] - first if len(samples) > 5
              else hold["rss_anon_bytes"],
              0, at_least=True)

        # I/O bytes and operations. Writes are exact: the program is
        # static, so no loader runs. A few reads happen before its main:
        # the observer's child waits on a pipe before exec, and under
        # emulation the translator reads the binary.
        name = "io-lab 1000 x 4096 file, 500 x 64 pipe + socket"
        samples, devices, own = run(
            [os.path.join(TESTS, "io-lab"), "1000", "4096", "500"], "iolab",
            tmp)
        for okey, skey, tol in (("read_bytes", "read_bytes", 4096),
                                ("write_bytes", "write_bytes", 0),
                                ("read_operations", "read_ops", 8),
                                ("write_operations", "write_ops", 0),
                                ("io_errors", "io_errors", 0)):
            check(name, okey, total(samples, okey), own[skey], abs_tol=tol)
        check(name, "sum of io_duration_histogram_us",
              sum(sum(s["io_duration_histogram_us"]) for s in samples),
              total(samples, "read_operations")
              + total(samples, "write_operations"))
        # 100 fsyncs: at least one request each reaches the device.
        check(name, "block_io_requests (100 fsyncs)",
              total(samples, "block_io_requests"), own["fsyncs"],
              at_least=True)
        check(name, "sum of block_io_latency_histogram_us",
              sum(sum(s["block_io_latency_histogram_us"]) for s in samples),
              total(samples, "block_io_requests"))
        check(name, "block_device requests >= the process's",
              sum(d["requests"] for d in devices),
              total(samples, "block_io_requests"), at_least=True)

        # Per descriptor: the file, both ends of the pipe, both sockets.
        rows = {}
        for s in samples:
            for r in s["io"]:
                agg = rows.setdefault((r["type"], r.get("name", "")),
                                      {"read_bytes": 0, "write_bytes": 0})
                agg["read_bytes"] += r["read_bytes"]
                agg["write_bytes"] += r["write_bytes"]
        # The program's report goes to stderr, which is a pipe here too.
        report = own["write_bytes"] - 4096000 - 2 * 32000
        for kind, fname, key, want in (
                ("file", "io-lab.tmp", "write_bytes", 4096000),
                ("file", "io-lab.tmp", "read_bytes", 4096000),
                ("pipe", "", "write_bytes", 32000 + report),
                ("pipe", "", "read_bytes", 32000),
                ("socket", "UNIX-STREAM", "write_bytes", 32000),
                ("socket", "UNIX-STREAM", "read_bytes", 32000)):
            got = rows.get((kind, fname), {}).get(key, 0)
            check(name, f"io[] {kind} {fname} {key}".replace("  ", " "),
                  got, want)

        # status=none: without it dd reports on stderr, and how much it
        # writes there depends on its version and on the locale.
        name = "dd bs=4k count=1000 to /dev/null"
        samples, _, _ = run(["dd", "if=/dev/zero", "of=/dev/null", "bs=4k",
                             "count=1000", "status=none"], None, tmp)
        check(name, "write_bytes", total(samples, "write_bytes"), 4096000)
        check(name, "write_operations", total(samples, "write_operations"),
              1000, abs_tol=5)
        # Nothing dd writes reaches a disk. Loading the program may read
        # a few pages of it when they are not in the page cache.
        check(name, "block_io_requests", total(samples, "block_io_requests"),
              0, abs_tol=16)

    if failed:
        print(f"\n{failed} check(s) failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
