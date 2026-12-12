# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Rules

- Never mention Claude, Anthropic, or AI in commit messages, PR descriptions, or code comments.
- Do not add `Co-Authored-By` trailers or "Generated with Claude Code" lines to commits or PRs.
- Commits must appear authored solely by the repository owner.

## Project

University assignment: build an eBPF observer (C + libbpf) that attaches to a PID and prints one JSON line per second describing that process from the kernel's point of view. Then use it to compare producer/consumer workloads over three IPC mechanisms and write `REPORT.md`. See `README.md` (tasks, grading) and `observer/README.md` (definitions and suggested tracepoints for bonus metrics).

`REPORT.md` (Romanian) is the final report: the analysis the assignment asks for and one section per bonus feature, with figures taken from `results/` (`results/disk/` holds the io-intensive consumers run by hand from a local disk, `results/overhead/` the overhead measurement). If results are regenerated, the figures in the report must be updated to match. `REPORT.pdf` is the same report built by `scripts/report-pdf.sh`; section 12 of the report describes how the work was done, including the use of an LLM, which the course asks to be stated in the report.

The phase documents (`PLAN.md`, `PROGRES.md`, `ARHITECTURA.md`, `TODO1-6.md`, `FAZA0.md`–`FAZA6.md`) live in `docs/`.

**Start here in a new session: `docs/PROGRES.md`** (Romanian) says which phases of `docs/PLAN.md` are done, the working conventions (one `docs/FAZAn.md` per phase, commit style), the quirks of this workspace (x86_64 userland on an arm64 kernel via Rosetta: kernel arch comes from `vmlinux.h`, strace/perf do not work, uprobes only work on natively built arm64 binaries) and what comes next.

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
sudo ./bazel-bin/observer/observer [-i MS] [-d SEC] [-o FILE] [-t] [-v|-q] [-l LOG] PID [PID...]
sudo ./bazel-bin/observer/observer [options] -- COMMAND [ARG...]   # observe from the first instruction
# syscall details: --per-syscall K, --top N, --slow-us US, --alert-us US, --stacks
# observer cost:   --self-stats (observer_stats lines), --no-sched (leave the scheduler programs out)
# memory and io:   always on; --per-fd K sets the size of the per-descriptor io[] table (0: off)
# application:     --app BINARY (repeatable): uprobes on its work_publish/work_start/work_finish markers
scripts/symbolize.py OUT.json [--search PATH]   # resolve --stacks frames (build ID + offset) with addr2line
./run.sh <market-data|market-data-long|cpu-intensive|io-intensive|scenarios> <shm|unix|net> [consumer|producer|both]
scripts/run-all.sh [workload...]        # every ipc x role through run.sh (default: all four workloads)
scripts/scenario.sh <baseline|cpu-load|slow-consumer|burst|multi-consumer|cpu-spike|disk-spike> [ipc] [role]   # a workload under a disturbance -> results/scenario-<name>-<ipc>-<role>.json
scripts/validate-app.py [BIN_DIR]       # application metrics against the scenarios workload with known answers (native binaries)
scripts/summarize.py [results_dir]      # Markdown tables from results/*.json
scripts/plot.py [results_dir] [-o plots]   # PNG charts in plots/ (needs python3-matplotlib)
scripts/overhead.py [-n RUNS] [WORKLOAD:IPC...]   # workload time with/without the observer -> results/overhead/overhead.json
scripts/compare-tools.py WORKLOAD IPC | -- CMD    # syscall counts and run time: observer vs strace -c, perf trace -s, bpftrace
scripts/validate-mem-io.py [DIR]        # page faults, RSS, io and block io against pf-touch, io-lab and dd (DIR on a real disk, default /var/tmp)
scripts/report-pdf.sh [OUT.pdf]         # REPORT.md -> REPORT.pdf (needs pandoc and weasyprint); rerun after any change to REPORT.md or plots/
scripts/validate.sh                     # end-to-end check on a new machine: build, format, the three validate-*.py, one observed run per workload (results/ untouched)
```

`run.sh` builds, starts the producer and then the consumer from the variant directory, attaches the observer to the chosen role (`both` = one file with both processes; extra observer options via `OBSERVER_ARGS`) and writes `results/<workload>-<ipc>-<role>.json`. An observed process is started stopped (`SIGSTOP` in a subshell before its `exec`) and continued once the observer has written its `meta` line, so even the 100-message `market-data` is observed from its first instruction; the time it waits stopped shows up as blocked off-CPU time in its first sample. Other environment hooks: `RUN_NAME` (output name), `RESULTS_DIR` (output directory), `CONSUMER_CGROUP` (cgroup v2 directory the consumer is moved into), `WORKLOAD_BIN` (directory of the workload binaries), and for the `scenarios` workload `SC_CONSUMERS` and `SC_APP=1` (adds `--app` for both binaries). The observer exits by itself once every observed process has exited.

When running by hand, the **producer must start first**, and the binaries must run with the variant directory as cwd (input files like `updates.txt` are opened by relative path):

```console
cd market-data/shm && ../../bazel-bin/market-data/md-shm-producer & ../../bazel-bin/market-data/md-shm-consumer &
```

Binary names: `md-*`, `cpuint-*` and `io-*` combined with `{shm,unix,net}-{producer,consumer}`; `sc-{shm,unix}-{producer,consumer}` for `scenarios/`, a configurable copy of market-data (pace, bursts, per-message delay, fsync-ed log, several consumers through `SC_*` environment variables, and the marker functions for `--app`; see `scenarios/shared-libs/scenario.h`). It is ours, so it may be changed. `io-intensive` also has `net-iovec-{producer,consumer}`, which `run.sh` does not cover.

There are no tests and no automatic checker. To check your work, build, run against a workload and look at the JSON. `testloads/` holds small programs with known behaviour for that (`threads`: K short-lived threads per second; `spin`: N busy threads; `sleeper`: periodic sleep; `pf-touch`: known numbers of anonymous, file and shared pages; `io-lab`: known bytes and operations on a file, a pipe and a socket pair). `spin` and `sleeper` print the kernel's own scheduler accounting on exit, and `scripts/validate-sched.py` compares the observer's scheduler metrics against it; `scripts/validate-mem-io.py` does the same for memory and I/O. Format C code with the per-directory `.clang-format` (Linux kernel style: tabs, 8 wide, 80 columns).

## Architecture

The observer (`observer/`) and the `example/` syscall counter share the same build pipeline, defined as genrules in their `BUILD.bazel`:

1. `vmlinux_h`: `bpftool btf dump` of the **running** kernel. It is tagged no-cache/no-sandbox, so it depends on the host.
2. `*.bpf.c` → `clang -target bpf` → `*.bpf.o`
3. `bpftool gen skeleton` → `*.skel.h`, which `main.c` includes (`observer_bpf__open/load/attach/destroy`).
4. `main.c` is linked with `-lbpf`.

The observer's BPF compile adds `-mcpu=v3` (atomic fetch-add), `-Wall -Wextra` (without unused parameters, which `BPF_PROG` always has; it must stay free of warnings) and `-D__TARGET_ARCH_<arch>` for the **kernel's** architecture, detected from `vmlinux.h` (not `uname -m`: user space may be emulated, e.g. x86_64 binaries on an arm64 kernel); any `observer/*.bpf.h` fragment is a dependency of the BPF object. The `syscall_names_h` genrule builds `syscall_names.h` (number → name) the same way, from the kernel architecture's `__NR_*` macros (`syscall_names.awk`).

The path is extended with `/usr/sbin`, and the `BPFTOOL` env var can override the bpftool binary.

How the observer is split (Phase 0 of `docs/PLAN.md`, explained in `docs/FAZA0.md`; scheduler metrics are Phase 1, in `docs/FAZA1.md`):
- `observer.h`: types shared by kernel and user side: `struct proc_stats` (cumulative per-process counters, **only `__u64` counters**, added/subtracted word by word), `struct target_info`, `struct thread_state`, `struct event` (ring buffer record), `struct task_rec` (task iterator record), `SYSCALL_HIST_BUCKETS`, `LAT_BUCKETS`, `MAX_TARGETS`. The kernel side gets `__u64` from `vmlinux.h` and the user side from `<linux/types.h>`.
- `observer.bpf.c`:
  - maps: `targets` (HASH, global tgid → slot, namespace PID, flags), `stats` (`PERCPU_ARRAY`, one `struct proc_stats` per slot; slots are never reused), `threads` (HASH, global tid → `struct thread_state`), `sc_stats` (`PERCPU_HASH`, `{slot, nr}` → `struct sc_stat`; per-interval max in two slots selected by `.bss sc_epoch`), `events` (`RINGBUF`).
  - `.rodata` `pidns_ino` (observer's PID namespace), `per_syscall`, `want_stacks`; `.bss` `next_slot` (shared slot allocator, atomic on both sides), `spawn_parent`/`spawn_flags` (spawn mode), `event_ns` (slow syscall event threshold, raised by user space when events are lost), `sc_epoch`.
  - `syscall.bpf.h`: `count_syscall()` and `slow_syscall()` (`EV_SLOW_SYSCALL`, with `blocked/runnable/switches` collected by the sched handlers into `thread_state.sc_*`, and with `--stacks` a `struct stack_event` from `bpf_get_stack(BPF_F_USER_STACK | BPF_F_USER_BUILD_ID)`).
  - programs: `raw_syscalls/sys_enter|sys_exit` tracepoints; `tp_btf/sched_process_fork|exit|exec` (thread/process lifecycle, `--tree` children); `iter/task` `dump_tasks`, run on demand to translate namespace PIDs into global tgids, find threads/descendants and give each existing thread its starting scheduler state and prior CPU time.
  - `sched.bpf.h` (included by `observer.bpf.c`): `tp_btf/sched_switch|sched_wakeup|sched_wakeup_new|sched_migrate_task`, keyed by the tid of the task the event is about (not current). They only look up `threads` (`oncpu_ns`, `offcpu_ns`, `runnable_ns` timestamps), never create entries. User space adds the time still in progress at each sample (`targets_add_inflight`), and `sample()` never lets a counter go backwards.
  - `mem.bpf.h`: `fentry/fexit` on `handle_mm_fault` (minor/major faults counted like the kernel's `mm_account_fault`, duration histogram; attached by hand in `main.c`, so the observer still runs where the function cannot be traced) and `tracepoint/kmem/rss_stat` → `rss` map (ARRAY by slot, a snapshot; the starting value is read from `mm->rss_stat[]` in the iterator, at fork and at exec).
  - `io.bpf.h`: `count_io()` at `sys_exit` (the syscall's class comes from the `io_class` map, which user space fills **by syscall name**; bytes, operations, errors, duration histogram), `count_fd()` (`fd_stats` `LRU_HASH`, key `{slot, fd, ino}`, type from the inode mode, name from the dentry; `--per-fd`), and `tp_btf/block_io_start|block_rq_issue|block_rq_complete` (owner taken at submit, latency issue → complete, per process and per device in `blk_devs`).
  - `app.bpf.h`: three `SEC("uprobe")` programs attached by `app.c` to the marker functions of the `--app` binaries (not loaded without `--app`): marker counts, message latency (`now - publish_ns` given to `work_start`), processing time (`work_start` → `work_finish` on one thread, `thread_state.work_start_ns`), and the highest published/started work ID per slot in the `app` map (ARRAY, a snapshot), from which user space derives `queue_depth`. `.rodata kernel_machine` is the kernel's ELF machine: `app.c` refuses a binary of another architecture, because a uprobe corrupts code that runs under emulation.
  - Filtering is a `targets` lookup on the global tgid. `ns_pid_of()` translates a `struct pid` into the observer's namespace (the observer may run in a container).
- user side: `main.c` (load/attach, sampling loop on `CLOCK_MONOTONIC` deadlines, `ring_buffer__poll` between samples), `cli.c` (options), `log.c` (levels, `--log-file`, libbpf messages), `output.c` (JSON Lines writer `jw_*`, `meta` and `sample` lines), `targets.c` (target list, task scan, spawn), `events.c` (ring buffer events → JSON, slowest-syscall list, `latency_alert`), `syscalls.c` (`sc_stats` → per-interval `syscalls[]` rows, names), `io.c` (fills `io_class`, `block_device` lines), `fds.c` (`fd_stats` → per-interval `io[]` rows), `app.c` (`--app`: ELF check, uprobe attach, `app` map → `queue_depth`), `selfstats.c` (`--self-stats`: `bpf_enable_stats(BPF_STATS_RUN_TIME)`, per-program `run_cnt`/`run_time_ns`, the observer's own CPU time from `getrusage`), `obs.h` (declarations). Phase 2 is explained in `docs/FAZA2.md`, Phase 3 (plots, comparison with other tools, overhead) in `docs/FAZA3.md`, Phase 4 (memory and I/O) in `docs/FAZA4.md`, Phase 5 (scenarios, the `scenarios/` workload, application metrics) in `docs/FAZA5.md`. Phase 6 (final results, `run.sh` starting the observed process stopped, the checks, what is left for the course VM) is in `docs/FAZA6.md`.

Output (schema 2, JSON Lines): a `meta` line first, then per interval one `"event":"sample"` line per process (the TODO 1–6 keys unchanged, plus `comm`, `interval_ms`, the scheduler keys `cpu_time_ms` (cumulative), `cpu_percent`, `*context_switches`, `cpu_migrations`, `runnable_delay_*`, `off_cpu_*`, the memory keys `page_faults`, `minor_page_faults`, `major_page_faults`, `page_fault_duration_histogram_us`, `rss_bytes`, `rss_anon_bytes`, `rss_file_bytes`, `rss_shmem_bytes`, the I/O keys `read_bytes`, `write_bytes`, `read_operations`, `write_operations`, `io_errors`, `io_duration_histogram_us`, `block_io_requests`, `block_io_latency_histogram_us`, `io[]` (per descriptor), `syscalls[]`, `slowest_syscalls[]` and `dropped_events`), and individual `thread_start`, `thread_exit`, `process_start`, `process_exec`, `process_exit`, `latency_alert` lines, and per interval one `block_device` line per disk that completed requests. With `--app` the sample lines also carry `messages_published`, `messages_started`, `messages_finished`, `message_latency_avg_us`, `message_latency_histogram_us`, `processing_time_avg_us`, `processing_time_histogram_us` and, once both ends have been seen, `queue_depth`. With `--self-stats` every interval also gets an `observer_stats` line; with `--no-sched` the scheduler keys (and `blocked_us`/`runnable_us`/`switches`) are absent.

When adding a metric: add `__u64` counters to `struct proc_stats` (snapshot values go in their own map), update them in BPF through the slot (`slot_stats()`), and print them in `print_sample()`; the user-side delta needs no change. Output keys should follow the names in `observer/README.md`. Large structs never go on the BPF stack (use a map value or `bpf_ringbuf_reserve`).

Workloads: each `<workload>/<variant>/` has `producer.c`, `consumer.c` and `include/utils.h`. Shared helpers are in `<workload>/shared-libs/helper.h`. The `shm` variants use a circular buffer in POSIX shared memory with synchronization primitives.
