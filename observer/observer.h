/* Types shared by observer.bpf.c and main.c. */
#ifndef OBSERVER_H
#define OBSERVER_H

/* Processes observed at once (command line PIDs and their children). */
#define MAX_TARGETS 64

/* syscall_duration_histogram: <10us, <100us, <1ms, <10ms, >=10ms */
#define SYSCALL_HIST_BUCKETS 5

/*
 * Every other *_histogram_us: <1us, <10us, <100us, <1ms, <10ms, <100ms,
 * <1s, >=1s. One layout for all of them so they can be compared.
 */
#define LAT_BUCKETS 8

/*
 * Cumulative per-process counters. The kernel only ever adds to them;
 * user space turns them into per-interval values by subtracting the
 * previous sample. Every field is a __u64 counter, so user space can add
 * and subtract whole structs word by word: snapshot values (such as RSS)
 * do not belong here.
 */
struct proc_stats {
	/* Syscalls (TODO 1-4). */
	/* Completed syscalls, bucketed by duration. */
	__u64 syscall_hist[SYSCALL_HIST_BUCKETS];
	/* Negative return values. */
	__u64 syscall_errors;
	/* Exits without a recorded entry. */
	__u64 unmatched_exits;
	/* Entry timestamps that could not be stored. */
	__u64 start_failures;
};

#define PROC_STATS_WORDS (sizeof(struct proc_stats) / sizeof(__u64))

_Static_assert(sizeof(struct proc_stats) % sizeof(__u64) == 0,
	       "struct proc_stats must hold only __u64 counters");

#define OBS_COMM_LEN 16

/*
 * Value of the targets map, keyed by the global (init namespace) tgid.
 * slot indexes the per-CPU stats array; slots are never reused, so a new
 * target always starts from zeroed counters.
 */
struct target_info {
	__u32 slot;
	/* PID as seen in the observer's PID namespace (what JSON shows). */
	__u32 ns_tgid;
	__u32 flags;
	__u32 _pad;
};

/* One record per task, written by the iter/task program. */
struct task_rec {
	/* Global (init namespace) IDs, used as map keys. */
	__u32 tgid;
	__u32 tid;
	/* The same IDs in the observer's PID namespace; 0 if not visible. */
	__u32 ns_tgid;
	__u32 ns_tid;
	/* Global tgid of the parent process. */
	__u32 ppid;
	__u32 _pad;
	/* CLOCK_MONOTONIC, like bpf_ktime_get_ns(). */
	__u64 start_ns;
	char comm[OBS_COMM_LEN];
};

#endif /* OBSERVER_H */
