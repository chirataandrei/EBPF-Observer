#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include "observer.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

/* Deepest PID namespace nesting we look through (the kernel allows 32). */
#define MAX_PIDNS_LEVEL 8

char LICENSE[] SEC("license") = "Dual BSD/GPL";

/* Inode of the observer's PID namespace, set before load. */
const volatile __u64 pidns_ino;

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
	int i;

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
 * threads of observed processes.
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
	bpf_map_update_elem(&threads, &tid, &init, BPF_NOEXIST);
	return bpf_map_lookup_elem(&threads, &tid);
}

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
	__u64 now;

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

	s->syscall_hist[duration_bucket(now - st->sc_enter_ns)]++;
	st->sc_enter_ns = 0;

	if (ctx->ret < 0)
		s->syscall_errors++;
	return 0;
}

/* Fires once per exiting thread, in the context of that thread. */
SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	__u32 tid = (__u32)bpf_get_current_pid_tgid();

	bpf_map_delete_elem(&threads, &tid);
	return 0;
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

	if (!task)
		return 0;

	rec.tgid = BPF_CORE_READ(task, tgid);
	rec.tid = BPF_CORE_READ(task, pid);
	rec.ns_tid = ns_pid_of(BPF_CORE_READ(task, thread_pid));
	rec.ns_tgid = ns_pid_of(BPF_CORE_READ(task, group_leader, thread_pid));
	rec.ppid = BPF_CORE_READ(task, real_parent, tgid);
	rec.start_ns = BPF_CORE_READ(task, start_time);
	BPF_CORE_READ_STR_INTO(&rec.comm, task, comm);

	bpf_seq_write(ctx->meta->seq, &rec, sizeof(rec));
	return 0;
}
