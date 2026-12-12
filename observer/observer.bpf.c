#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>
#include "observer.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

/* Deepest PID namespace nesting we look through (the kernel allows 32). */
#define MAX_PIDNS_LEVEL 8

char LICENSE[] SEC("license") = "Dual BSD/GPL";

/* Inode of the observer's PID namespace, set before load. */
const volatile __u64 pidns_ino;

/*
 * Next free stats slot. Shared with user space through the mmap-ed .bss:
 * both sides take slots with an atomic add, so they never collide.
 */
__u32 next_slot;

/*
 * Spawn mode: the observer's own global tgid while it forks the command
 * to run, and the flags to give that child. Set and cleared by user
 * space around fork().
 */
__u32 spawn_parent;
__u32 spawn_flags;

/* Keep the per-syscall table (--per-syscall); set before load. */
const volatile bool per_syscall;
/* The block_io_start program is loaded and gives requests their owner. */
const volatile bool rq_owner_at_start;
/* Keep I/O totals per descriptor (--per-fd); set before load. */
const volatile bool per_fd;
/* Record the user stack of slow syscalls (--stacks); set before load. */
const volatile bool want_stacks;
/*
 * Syscalls at least this long are sent to user space as events (0: none).
 * User space raises it if the ring buffer overflows.
 */
__u64 event_ns;
/* Sampling interval number, advanced by user space at every sample. */
__u64 sc_epoch;
/* Size of a page, to turn the kernel's page counts into bytes. */
const volatile __u64 page_size = 4096;
/*
 * ELF machine of the kernel this object was built for (0: not known).
 * User space compares it with a binary before putting uprobes on it.
 */
#if defined(__TARGET_ARCH_arm64)
const volatile __u32 kernel_machine = OBS_EM_AARCH64;
#elif defined(__TARGET_ARCH_x86)
const volatile __u32 kernel_machine = OBS_EM_X86_64;
#else
const volatile __u32 kernel_machine;
#endif

/* Observed processes: global tgid -> slot and namespace PID. */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, MAX_TARGETS);
	__type(key, __u32);
	__type(value, struct target_info);
} targets SEC(".maps");

/* Threads of the observed processes: global tid -> state. */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, MAX_THREADS);
	__type(key, __u32);
	__type(value, struct thread_state);
} threads SEC(".maps");

/* Cumulative counters, one slot per target. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, MAX_TARGETS);
	__type(key, __u32);
	__type(value, struct proc_stats);
} stats SEC(".maps");

/* Per-syscall counters: (slot, syscall number) -> struct sc_stat. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_HASH);
	__uint(max_entries, MAX_SC_ENTRIES);
	__type(key, struct sc_key);
	__type(value, struct sc_stat);
} sc_stats SEC(".maps");

/* Syscall number -> IO_*, filled by user space from the name table. */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, MAX_SYSCALL_NR);
	__type(key, __u32);
	__type(value, __u32);
} io_class SEC(".maps");

/* Resident memory per target slot (a snapshot, see struct rss_info). */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, MAX_TARGETS);
	__type(key, __u32);
	__type(value, struct rss_info);
} rss SEC(".maps");

/* Application progress per target slot (see struct app_info). */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, MAX_TARGETS);
	__type(key, __u32);
	__type(value, struct app_info);
} app SEC(".maps");

/* I/O per descriptor of the targets; old entries make room for new. */
struct {
	__uint(type, BPF_MAP_TYPE_LRU_HASH);
	__uint(max_entries, MAX_FD_ENTRIES);
	__type(key, struct fd_key);
	__type(value, struct fd_stat);
} fd_stats SEC(".maps");

/* Block requests between issue and completion: request -> issue time. */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, MAX_RQ_ENTRIES);
	__type(key, __u64);
	__type(value, struct rq_info);
} rq_start SEC(".maps");

/* Completed block requests per device, whoever issued them. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_HASH);
	__uint(max_entries, MAX_BLK_DEVS);
	__type(key, __u32);
	__type(value, struct blk_dev_stat);
} blk_devs SEC(".maps");

/* Individual events for user space (thread lifecycle, ...). */
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, RINGBUF_BYTES);
} events SEC(".maps");

static __always_inline struct target_info *lookup_target(__u32 tgid)
{
	return bpf_map_lookup_elem(&targets, &tgid);
}

static __always_inline struct proc_stats *slot_stats(__u32 slot)
{
	return bpf_map_lookup_elem(&stats, &slot);
}

/*
 * The number a struct pid has in the observer's PID namespace, or 0 if
 * the task is not visible there. pid->numbers[] holds one entry per
 * namespace level, from the init namespace (0) down to pid->level.
 */
static __always_inline __u32 ns_pid_of(struct pid *pid)
{
	unsigned long numbers = bpf_core_field_offset(struct pid, numbers);
	unsigned int level = BPF_CORE_READ(pid, level);
	struct upid up;
	unsigned int i;

	for (i = 0; i < MAX_PIDNS_LEVEL; i++) {
		if (i > level)
			break;
		if (bpf_probe_read_kernel(&up, sizeof(up),
					  (void *)pid + numbers +
						  i * sizeof(struct upid)))
			break;
		if (BPF_CORE_READ(up.ns, ns.inum) == pidns_ino)
			return up.nr;
	}
	return 0;
}

static __always_inline __u32 duration_bucket(__u64 ns)
{
	if (ns < 10 * NSEC_PER_USEC)
		return 0;
	if (ns < 100 * NSEC_PER_USEC)
		return 1;
	if (ns < NSEC_PER_MSEC)
		return 2;
	if (ns < 10 * NSEC_PER_MSEC)
		return 3;
	return 4;
}

/* Bucket for the *_histogram_us metrics (LAT_BUCKETS, powers of ten). */
static __always_inline __u32 lat_bucket(__u64 ns)
{
	__u64 bound = NSEC_PER_USEC;
	__u32 b;

	for (b = 0; b < LAT_BUCKETS - 1; b++) {
		if (ns < bound)
			return b;
		bound *= 10;
	}
	return LAT_BUCKETS - 1;
}

/*
 * State of the current thread, created on first sight. Called only for
 * threads of observed processes. The thread is running, so its current
 * slice is counted from now on.
 */
static __always_inline struct thread_state *
get_thread(__u32 tid, __u32 tgid, const struct target_info *t)
{
	struct thread_state *st, init = {};

	st = bpf_map_lookup_elem(&threads, &tid);
	if (st)
		return st;

	init.tgid = tgid;
	init.slot = t->slot;
	init.oncpu_ns = bpf_ktime_get_ns();
	bpf_map_update_elem(&threads, &tid, &init, BPF_NOEXIST);
	return bpf_map_lookup_elem(&threads, &tid);
}

#include "sched.bpf.h"
#include "mem.bpf.h"
#include "io.bpf.h"
#include "app.bpf.h"

/*
 * Reserve an event about task and fill in the common header. On a full
 * ring buffer the loss is counted in the process's stats, so it shows up
 * in the JSON instead of going unnoticed.
 */
static __always_inline struct event *
new_event_size(__u32 type, struct task_struct *task, __u32 slot, __u64 size)
{
	struct proc_stats *s;
	struct event *e;

	e = bpf_ringbuf_reserve(&events, size, 0);
	if (!e) {
		s = slot_stats(slot);
		if (s)
			s->dropped_events++;
		return NULL;
	}

	e->ts_ns = bpf_ktime_get_ns();
	e->type = type;
	e->cpu = bpf_get_smp_processor_id();
	e->tgid = BPF_CORE_READ(task, tgid);
	e->tid = BPF_CORE_READ(task, pid);
	e->ns_tid = ns_pid_of(BPF_CORE_READ(task, thread_pid));
	e->ns_tgid = ns_pid_of(BPF_CORE_READ(task, group_leader, thread_pid));
	BPF_CORE_READ_STR_INTO(&e->comm, task, comm);
	__builtin_memset(&e->slow, 0, sizeof(e->slow));
	return e;
}

static __always_inline struct event *
new_event(__u32 type, struct task_struct *task, __u32 slot)
{
	return new_event_size(type, task, slot, sizeof(struct event));
}

#include "syscall.bpf.h"

SEC("tracepoint/raw_syscalls/sys_enter")
int on_sys_enter(struct trace_event_raw_sys_enter *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct thread_state *st;
	struct target_info *t;
	struct proc_stats *s;

	/* Cheapest filter first: most syscalls belong to other processes. */
	t = lookup_target(pid_tgid >> 32);
	if (!t)
		return 0;

	st = get_thread((__u32)pid_tgid, pid_tgid >> 32, t);
	if (!st) {
		s = slot_stats(t->slot);
		if (s)
			s->start_failures++;
		return 0;
	}
	st->sc_nr = ctx->id;
	st->sc_fd = ctx->args[0];
	st->sc_blocked_ns = 0;
	st->sc_runnable_ns = 0;
	st->sc_switches = 0;
	st->sc_enter_ns = bpf_ktime_get_ns();
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int on_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u32 tid = (__u32)pid_tgid;
	struct thread_state *st;
	struct target_info *t;
	struct proc_stats *s;
	__u64 now, dur;

	t = lookup_target(pid_tgid >> 32);
	if (!t)
		return 0;

	now = bpf_ktime_get_ns();
	s = slot_stats(t->slot);
	if (!s)
		return 0;

	st = bpf_map_lookup_elem(&threads, &tid);
	if (!st || !st->sc_enter_ns) {
		/* Entered before we attached (or the entry was not stored). */
		s->unmatched_exits++;
		return 0;
	}

	dur = now - st->sc_enter_ns;
	s->syscall_hist[duration_bucket(dur)]++;
	if (ctx->ret < 0)
		s->syscall_errors++;
	count_io(s, t->slot, st, dur, ctx->ret);
	if (per_syscall)
		count_syscall(s, t->slot, st->sc_nr, dur, ctx->ret < 0);
	if (event_ns && dur >= event_ns)
		slow_syscall(ctx, st, t->slot, dur, ctx->ret);
	st->sc_enter_ns = 0;
	return 0;
}

/*
 * A child of a process followed with --tree becomes a target itself,
 * from its first instruction: register it before it ever runs.
 */
static __always_inline void add_child(struct task_struct *parent,
				      struct task_struct *child, __u32 flags,
				      __u32 parent_slot)
{
	struct target_info info = {};
	struct thread_state init = {};
	__u32 tgid = BPF_CORE_READ(child, tgid);
	struct proc_stats *s;
	struct event *e;

	info.slot = __sync_fetch_and_add(&next_slot, 1);
	if (info.slot >= MAX_TARGETS) {
		/* Out of slots: the loss shows in the parent's stats. */
		s = slot_stats(parent_slot);
		if (s)
			s->dropped_events++;
		return;
	}
	info.ns_tgid = ns_pid_of(BPF_CORE_READ(child, thread_pid));
	info.flags = flags;
	if (bpf_map_update_elem(&targets, &tgid, &info, BPF_NOEXIST))
		return;

	init.tgid = tgid;
	init.slot = info.slot;
	bpf_map_update_elem(&threads, &tgid, &init, BPF_NOEXIST);
	/* The memory it starts with: a copy of the parent's. */
	rss_read(info.slot, child);

	e = new_event(EV_PROCESS_START, child, info.slot);
	if (!e)
		return;
	e->fork.parent_ns_tgid =
		ns_pid_of(BPF_CORE_READ(parent, group_leader, thread_pid));
	e->fork.slot = info.slot;
	bpf_ringbuf_submit(e, 0);
}

/*
 * A new task. For a thread of an observed process (same tgid as the
 * parent) create its state and emit thread_start; for a new process,
 * follow it if the parent is observed with --tree.
 */
SEC("tp_btf/sched_process_fork")
int BPF_PROG(on_fork, struct task_struct *parent, struct task_struct *child)
{
	struct thread_state init = {};
	__u32 ptgid = BPF_CORE_READ(parent, tgid);
	__u32 tgid = BPF_CORE_READ(child, tgid);
	__u32 tid = BPF_CORE_READ(child, pid);
	struct target_info *t;
	struct event *e;

	t = lookup_target(ptgid);
	if (!t) {
		/* The command the observer was asked to run. */
		if (spawn_parent && ptgid == spawn_parent && tgid != ptgid)
			add_child(parent, child, spawn_flags, 0);
		return 0;
	}
	if (tgid != ptgid) {
		if (t->flags & TARGET_TREE)
			add_child(parent, child, t->flags, t->slot);
		return 0;
	}

	init.tgid = tgid;
	init.slot = t->slot;
	bpf_map_update_elem(&threads, &tid, &init, BPF_NOEXIST);

	e = new_event(EV_THREAD_START, child, t->slot);
	if (!e)
		return 0;
	e->start.parent_ns_tid = ns_pid_of(BPF_CORE_READ(parent, thread_pid));
	bpf_ringbuf_submit(e, 0);
	return 0;
}

/*
 * Fires once per exiting thread, in the context of that thread. The last
 * thread to exit also reports the end of the process: signal->live has
 * already been decremented when this tracepoint runs.
 */
SEC("tp_btf/sched_process_exit")
int BPF_PROG(on_task_exit, struct task_struct *task)
{
	__u32 tgid = BPF_CORE_READ(task, tgid);
	__u32 tid = BPF_CORE_READ(task, pid);
	struct thread_state *st;
	struct target_info *t;
	struct proc_stats *s;
	struct event *e;

	/* Its last slice: the switch after this finds no entry. */
	st = bpf_map_lookup_elem(&threads, &tid);
	if (st) {
		s = slot_stats(st->slot);
		if (s)
			end_oncpu(st, s, bpf_ktime_get_ns());
	}
	bpf_map_delete_elem(&threads, &tid);
	t = lookup_target(tgid);
	if (!t)
		return 0;

	e = new_event(EV_THREAD_EXIT, task, t->slot);
	if (e) {
		e->exit.lifetime_ns =
			e->ts_ns - BPF_CORE_READ(task, start_time);
		bpf_ringbuf_submit(e, 0);
	}

	if (BPF_CORE_READ(task, signal, live.counter) == 0) {
		e = new_event(EV_PROCESS_EXIT, task, t->slot);
		if (e)
			bpf_ringbuf_submit(e, 0);
	}
	return 0;
}

/* exec() replaces the program, and with it the name we print. */
SEC("tp_btf/sched_process_exec")
int BPF_PROG(on_exec, struct task_struct *task)
{
	struct target_info *t;
	struct event *e;

	t = lookup_target(BPF_CORE_READ(task, tgid));
	if (!t)
		return 0;
	/* A new address space replaced the old one. */
	rss_read(t->slot, task);
	e = new_event(EV_PROCESS_EXEC, task, t->slot);
	if (e)
		bpf_ringbuf_submit(e, 0);
	return 0;
}

/* task_struct before 5.14 named its state field differently. */
struct task_struct___pre514 {
	long state;
} __attribute__((preserve_access_index));

static __always_inline long task_state(struct task_struct *task)
{
	if (bpf_core_field_exists(task->__state))
		return BPF_CORE_READ(task, __state);
	return BPF_CORE_READ((struct task_struct___pre514 *)task, state);
}

/*
 * Task iterator, run on demand from user space: one struct task_rec per
 * task (thread) in the system. User space uses it to translate the PIDs
 * it was given (observer namespace) into global tgids, and to find the
 * threads and children of a target.
 */
SEC("iter/task")
int dump_tasks(struct bpf_iter__task *ctx)
{
	struct task_struct *task = ctx->task;
	struct task_rec rec = {};
	struct mm_struct *mm;

	if (!task)
		return 0;

	rec.tgid = BPF_CORE_READ(task, tgid);
	rec.tid = BPF_CORE_READ(task, pid);
	rec.ns_tid = ns_pid_of(BPF_CORE_READ(task, thread_pid));
	rec.ns_tgid = ns_pid_of(BPF_CORE_READ(task, group_leader, thread_pid));
	rec.ppid = BPF_CORE_READ(task, real_parent, tgid);
	rec.start_ns = BPF_CORE_READ(task, start_time);
	rec.cpu_ns = BPF_CORE_READ(task, se.sum_exec_runtime);
	rec.dead_cpu_ns = BPF_CORE_READ(task, signal, sum_sched_runtime);
	mm = BPF_CORE_READ(task, mm);
	if (mm) {
		rec.rss_pages[RSS_FILE] = MM_COUNTER(mm, RSS_FILE);
		rec.rss_pages[RSS_ANON] = MM_COUNTER(mm, RSS_ANON);
		rec.rss_pages[RSS_SWAP] = MM_COUNTER(mm, RSS_SWAP);
		rec.rss_pages[RSS_SHMEM] = MM_COUNTER(mm, RSS_SHMEM);
	}
	BPF_CORE_READ_STR_INTO(&rec.comm, task, comm);
	/* So the scheduler metrics know where each thread starts from. */
	if (bpf_core_field_exists(task->on_cpu) && BPF_CORE_READ(task, on_cpu))
		rec.flags = TASK_REC_ON_CPU;
	else if (task_state(task) == 0)
		rec.flags = TASK_REC_RUNNABLE;

	bpf_seq_write(ctx->meta->seq, &rec, sizeof(rec));
	return 0;
}
