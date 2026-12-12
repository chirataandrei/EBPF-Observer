#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include "observer.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;
const volatile __u64 pidns_dev;
const volatile __u64 pidns_ino;

/* Syscall entry time per thread */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64);   /* pid_tgid */
	__type(value, __u64); /* entry time, ns */
} syscall_start SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct proc_stats);
} stats SEC(".maps");

/* target_tgid is a PID in the observer's PID namespace */
static __always_inline bool is_target(void)
{
	struct bpf_pidns_info ns;

	if (bpf_get_ns_current_pid_tgid(pidns_dev, pidns_ino, &ns, sizeof(ns)))
		return false;
	return ns.tgid == target_tgid;
}

static __always_inline struct proc_stats *this_cpu_stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&stats, &zero);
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

SEC("tracepoint/raw_syscalls/sys_enter")
int on_sys_enter(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u64 ts;
	struct proc_stats *s;

	if (!is_target())
		return 0;

	ts = bpf_ktime_get_ns();
	if (bpf_map_update_elem(&syscall_start, &pid_tgid, &ts, BPF_ANY)) {
		s = this_cpu_stats();
		if (s)
			s->start_failures++;
	}
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int on_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct proc_stats *s;
	__u64 *start;
	__u64 now;

	if (!is_target())
		return 0;

	now = bpf_ktime_get_ns();
	s = this_cpu_stats();
	if (!s)
		return 0;

	start = bpf_map_lookup_elem(&syscall_start, &pid_tgid);
	if (!start) {
		s->unmatched_exits++;
		return 0;
	}

	s->syscall_hist[duration_bucket(now - *start)]++;
	bpf_map_delete_elem(&syscall_start, &pid_tgid);

	if (ctx->ret < 0)
		s->syscall_errors++;
	return 0;
}

/* Fires once per exiting thread, in the context of that thread. */
SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();

	if (is_target())
		bpf_map_delete_elem(&syscall_start, &pid_tgid);
	return 0;
}
