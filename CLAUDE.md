# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Rules

- Never mention Claude, Anthropic, or AI in commit messages, PR descriptions, or code comments.
- Do not add `Co-Authored-By` trailers or "Generated with Claude Code" lines to commits or PRs.
- Commits must appear authored solely by the repository owner.

## Project

University assignment: build an eBPF observer (C + libbpf) that attaches to a PID and prints one JSON line per second describing that process from the kernel's point of view. Then use it to compare producer/consumer workloads over three IPC mechanisms and write `REPORT.md`. See `README.md` (tasks, grading) and `observer/README.md` (definitions and suggested tracepoints for bonus metrics).

Assignment restrictions:
- The observer must be C + eBPF + `libbpf`.
- Do not read `/proc` for metrics that eBPF can collect.
- **Do not modify the workloads** (`market-data/`, `cpu-intensive/`, `io-intensive/`). Adding new test workloads is allowed.
- `results/*.json` files from `run.sh` are deliverables and get committed.

## Commands

Linux only. Needs root to load BPF, a kernel with BTF (`/sys/kernel/btf/vmlinux`), and `clang`, `llvm`, `libbpf-dev` and `bpftool`. Bazel is pinned in `.bazelversion` (use Bazelisk).

```console
bazel build //...                       # everything
bazel build //observer                  # just the observer
sudo ./bazel-bin/observer/observer <PID>
./run.sh <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer]
```

`run.sh` builds, starts the producer and then the consumer from the variant directory, attaches the observer to the chosen role and writes `results/<workload>-<ipc>-<role>.json`.

When running by hand, the **producer must start first**, and the binaries must run with the variant directory as cwd (input files like `updates.txt` are opened by relative path):

```console
cd market-data/shm && ../../bazel-bin/market-data/md-shm-producer & ../../bazel-bin/market-data/md-shm-consumer &
```

Binary names: `md-*`, `cpuint-*` and `io-*` combined with `{shm,unix,net}-{producer,consumer}`. `io-intensive` also has `net-iovec-{producer,consumer}`, which `run.sh` does not cover.

There are no tests and no automatic checker. To check your work, build, run against a workload and look at the JSON. Format C code with the per-directory `.clang-format` (Linux kernel style: tabs, 8 wide, 80 columns).

## Architecture

The observer (`observer/`) and the `example/` syscall counter share the same build pipeline, defined as genrules in their `BUILD.bazel`:

1. `vmlinux_h`: `bpftool btf dump` of the **running** kernel. It is tagged no-cache/no-sandbox, so it depends on the host.
2. `*.bpf.c` → `clang -target bpf` → `*.bpf.o`
3. `bpftool gen skeleton` → `*.skel.h`, which `main.c` includes (`observer_bpf__open/load/attach/destroy`).
4. `main.c` is linked with `-lbpf`.

The path is extended with `/usr/sbin`, and the `BPFTOOL` env var can override the bpftool binary.

How the observer is split:
- `observer.h`: types shared by kernel and user side (`struct syscall_stats`, `SYSCALL_HIST_BUCKETS`). The kernel side gets `__u64` from `vmlinux.h` and the user side from `<linux/types.h>`.
- `observer.bpf.c`: tracepoint programs on `raw_syscalls/sys_enter`, `raw_syscalls/sys_exit` and `sched/sched_process_exit`. They filter by `const volatile target_tgid`, which user space sets through `skel->rodata` before load.
  - `syscall_start`: HASH map from `pid_tgid` to the entry timestamp.
  - `stats`: single-key `PERCPU_ARRAY` of `struct syscall_stats`, holding cumulative counters.
- `main.c`: every second it sums the per-CPU `stats` values, subtracts the previous sample and prints the delta as JSON. The kernel counters are cumulative, so interval values come from user-space deltas.

The core task is the `TODO 1–6` markers in `observer.bpf.c` and `main.c`. When adding a metric, extend the struct in `observer.h`, the BPF programs, `stats_add`/`stats_sub` and `print_sample` together. Output keys should follow the names in `observer/README.md`.

Workloads: each `<workload>/<variant>/` has `producer.c`, `consumer.c` and `include/utils.h`. Shared helpers are in `<workload>/shared-libs/helper.h`. The `shm` variants use a circular buffer in POSIX shared memory with synchronization primitives.
