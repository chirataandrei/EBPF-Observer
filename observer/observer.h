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

#endif /* OBSERVER_H */
