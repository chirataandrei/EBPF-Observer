/* Types shared by observer.bpf.c and main.c. */
#ifndef OBSERVER_H
#define OBSERVER_H

/*
 * Processes observed during one run (command line PIDs and, with --tree,
 * every descendant). Stats slots are not reused, so this also bounds how
 * many processes a run can follow.
 */
#define MAX_TARGETS 256
/* Threads of all observed processes together. */
#define MAX_THREADS 16384

/* syscall_duration_histogram: <10us, <100us, <1ms, <10ms, >=10ms */
#define SYSCALL_HIST_BUCKETS 5

/*
 * Every other *_histogram_us: <1us, <10us, <100us, <1ms, <10ms, <100ms,
 * <1s, >=1s. One layout for all of them so they can be compared.
 */
#define LAT_BUCKETS 8

/*
 * Per-syscall statistics are kept for syscall numbers below this; larger
 * numbers (none on x86_64 or arm64 today) share the last entry.
 */
#define MAX_SYSCALL_NR 512
/* Entries of the per-syscall table: (process, syscall) pairs. */
#define MAX_SC_ENTRIES 8192

/* io_class map: what a syscall number means for the I/O counters. */
#define IO_NONE 0
#define IO_READ 1  /* returns the bytes it read (read, recvfrom, ...) */
#define IO_WRITE 2 /* returns the bytes it wrote (write, sendto, ...) */

/* Block requests in flight (all devices) and devices reported on. */
#define MAX_RQ_ENTRIES 8192
#define MAX_BLK_DEVS 64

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

	/* Scheduler (sched_switch, sched_wakeup*, sched_migrate_task). */
	/* Time on a CPU. */
	__u64 cpu_ns;
	/* Switched out to sleep or wait (the thread gave up the CPU). */
	__u64 voluntary_switches;
	/* Switched out while still runnable (preempted). */
	__u64 involuntary_switches;
	__u64 cpu_migrations;
	/* Runnable but waiting for a CPU, and how long each wait was. */
	__u64 runnable_delay_ns;
	__u64 runnable_hist[LAT_BUCKETS];
	/* Switched out until switched in again, and each period's length. */
	__u64 offcpu_ns;
	/* The part of offcpu_ns spent runnable; the rest was blocked. */
	__u64 offcpu_runnable_ns;
	__u64 offcpu_hist[LAT_BUCKETS];

	/* Memory (handle_mm_fault). */
	/* Page faults that needed no I/O / that had to read from storage. */
	__u64 minor_faults;
	__u64 major_faults;
	/* Time spent handling each fault. */
	__u64 fault_hist[LAT_BUCKETS];

	/* I/O through read and write like syscalls (io_class map). */
	__u64 read_bytes;
	__u64 write_bytes;
	/* Successful calls, and their durations. */
	__u64 read_ops;
	__u64 write_ops;
	__u64 io_hist[LAT_BUCKETS];
	/* Calls that returned an error. */
	__u64 io_errors;

	/* Block device requests issued in the context of the process. */
	__u64 block_requests;
	/* Issue to completion time of each. */
	__u64 block_hist[LAT_BUCKETS];

	/* Application markers (--app, uprobes on the application). */
	/* Calls of work_publish, work_start and work_finish. */
	__u64 app_published;
	__u64 app_started;
	__u64 app_finished;
	/* From the publish time given to work_start until that call. */
	__u64 app_latency_ns;
	__u64 app_latency_hist[LAT_BUCKETS];
	/* From work_start to work_finish on the same thread. */
	__u64 app_work_ns;
	__u64 app_work_hist[LAT_BUCKETS];

	/* Observer diagnostics. */
	/* Events lost because the ring buffer was full. */
	__u64 dropped_events;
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
/* target_info.flags */
#define TARGET_TREE 1 /* also observe the children it forks */

struct target_info {
	__u32 slot;
	/* PID as seen in the observer's PID namespace (what JSON shows). */
	__u32 ns_tgid;
	__u32 flags;
	__u32 _pad;
};

/*
 * Per-thread state, keyed by the global tid. Entries exist only for
 * threads of observed processes: created by user space for the threads
 * found at startup, by sys_enter for any thread it has not seen yet, and
 * removed when the thread exits.
 */
struct thread_state {
	__u32 tgid;
	/* Stats slot of the process, so hot paths need a single lookup. */
	__u32 slot;
	/* Entry time of the syscall in progress, 0 if none. */
	__u64 sc_enter_ns;
	/* Number and first argument of the syscall in progress. */
	__u32 sc_nr;
	__s32 sc_fd;
	/*
	 * What happened to the syscall in progress (reset at entry): time
	 * blocked and time runnable while it was off the CPU, and how many
	 * times it was switched out.
	 */
	__u64 sc_blocked_ns;
	__u64 sc_runnable_ns;
	__u64 sc_switches;
	/*
	 * Scheduler state, as timestamps; 0 means "not in that state" (or
	 * not known yet). Exactly one of oncpu_ns and offcpu_ns is set once
	 * the thread has been seen switching.
	 */
	/* Start of the current slice on a CPU. */
	__u64 oncpu_ns;
	/* Start of the current period off the CPU. */
	__u64 offcpu_ns;
	/* Became runnable (woken up or preempted) and waits for a CPU. */
	__u64 runnable_ns;
	/* Entry time of the page fault being handled, 0 if none. */
	__u64 pf_enter_ns;
	/* Time of the last work_start without a work_finish, 0 if none. */
	__u64 work_start_ns;
};

/*
 * Resident memory of a process (rss map, indexed by slot): a snapshot,
 * not a counter, so it is kept apart from struct proc_stats. Indexed
 * like the kernel's mm counters.
 */
#define RSS_FILE 0  /* MM_FILEPAGES: pages of mapped files */
#define RSS_ANON 1  /* MM_ANONPAGES: heap, stack, private mappings */
#define RSS_SWAP 2  /* MM_SWAPENTS: swapped out, not resident */
#define RSS_SHMEM 3 /* MM_SHMEMPAGES: shared memory, tmpfs */
#define RSS_KINDS 4

struct rss_info {
	__u64 bytes[RSS_KINDS];
};

/*
 * Where a process is in the application's stream of work (app map,
 * indexed by slot): the highest work ID it passed to work_publish and to
 * work_start. A snapshot like RSS; the difference between what has been
 * published and what a consumer has started is that consumer's backlog.
 */
struct app_info {
	__u64 published_id;
	__u64 started_id;
};

/* ELF machine numbers of the kernel architectures we know (--app). */
#define OBS_EM_X86_64 62
#define OBS_EM_AARCH64 183

/*
 * Per-descriptor I/O (fd_stats map, --per-fd). The inode is part of the
 * key, so a descriptor number that is closed and reused for another file
 * starts a new entry instead of continuing the old one.
 */
#define MAX_FD_ENTRIES 4096
#define OBS_FD_NAME_LEN 32

struct fd_key {
	__u32 slot;
	__s32 fd;
	__u64 ino;
};

/* Cumulative; updated with atomic adds (threads share descriptors). */
struct fd_stat {
	__u64 read_bytes;
	__u64 write_bytes;
	__u64 read_ops;
	__u64 write_ops;
	/* Inode mode: the file type bits tell file, socket or pipe. */
	__u32 mode;
	__u32 _pad;
	/* Last path component of a file; the protocol for a socket. */
	char name[OBS_FD_NAME_LEN];
};

/* Value of the rq_start map, keyed by the address of the request. */
struct rq_info {
	__u64 issue_ns;
	/* Stats slot of the issuing process + 1, 0 if it is not observed. */
	__u32 slot1;
	__u32 _pad;
};

/* Per-CPU value of the blk_devs map, keyed by device (major << 20 | minor). */
struct blk_dev_stat {
	__u64 requests;
	__u64 bytes;
	__u64 hist[LAT_BUCKETS];
};

/*
 * Per-syscall table (sc_stats map): key and per-CPU value. count, errors
 * and total_ns are cumulative. The maximum is per sampling interval: the
 * interval number (sc_epoch) selects one of two slots, so user space can
 * read the finished interval's maximum while the next one is recorded.
 */
struct sc_key {
	__u32 slot;
	__u32 nr;
};

struct sc_stat {
	__u64 count;
	__u64 errors;
	__u64 total_ns;
	__u64 max_ns[2];
	__u64 max_epoch[2];
};

/* Ring buffer size; a power of two multiple of the page size. */
#define RINGBUF_BYTES (1 << 20)

enum event_type {
	EV_THREAD_START = 1,
	EV_THREAD_EXIT,
	EV_PROCESS_START,
	EV_PROCESS_EXIT,
	EV_PROCESS_EXEC,
	EV_SLOW_SYSCALL,
};

/* One record in the events ring buffer. */
struct event {
	/* bpf_ktime_get_ns(), CLOCK_MONOTONIC. */
	__u64 ts_ns;
	__u32 type;
	__u32 cpu;
	/* Global IDs of the task the event is about. */
	__u32 tgid;
	__u32 tid;
	/* The same in the observer's PID namespace. */
	__u32 ns_tgid;
	__u32 ns_tid;
	char comm[OBS_COMM_LEN];
	union {
		/* EV_THREAD_START */
		struct {
			__u32 parent_ns_tid;
			__u32 _pad;
		} start;
		/* EV_THREAD_EXIT */
		struct {
			__u64 lifetime_ns;
		} exit;
		/* EV_PROCESS_START: the kernel already registered it */
		struct {
			__u32 parent_ns_tgid;
			__u32 slot;
		} fork;
		/* EV_SLOW_SYSCALL (the largest member) */
		struct {
			__u32 nr;
			__u32 switches;
			__s64 ret;
			__u64 duration_ns;
			/* Off the CPU during the syscall: blocked / runnable. */
			__u64 blocked_ns;
			__u64 runnable_ns;
		} slow;
	};
};

/* User stack frames recorded with a slow syscall (--stacks). */
#define MAX_STACK_DEPTH 16

/* Same layout as the kernel's struct bpf_stack_build_id. */
struct obs_frame {
	/* OBS_FRAME_* */
	__s32 status;
	unsigned char build_id[20];
	/* File offset in the object with build_id, or the raw address. */
	__u64 offset;
};

#define OBS_FRAME_EMPTY 0
#define OBS_FRAME_BUILD_ID 1
#define OBS_FRAME_IP 2

/* EV_SLOW_SYSCALL record when stacks are requested. */
struct stack_event {
	struct event ev;
	/* Bytes bpf_get_stack() wrote, or a negative error. */
	__s64 stack_bytes;
	struct obs_frame frames[MAX_STACK_DEPTH];
};

/* task_rec.flags: scheduler state when the task was scanned */
#define TASK_REC_ON_CPU 1   /* running on a CPU */
#define TASK_REC_RUNNABLE 2 /* not running, but waiting for a CPU */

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
	/* TASK_REC_* */
	__u32 flags;
	/* CLOCK_MONOTONIC, like bpf_ktime_get_ns(). */
	__u64 start_ns;
	/* CPU time of this thread so far (se.sum_exec_runtime). */
	__u64 cpu_ns;
	/* CPU time of the process's threads that already exited. */
	__u64 dead_cpu_ns;
	/* Resident pages of the process, per RSS_* kind. */
	__s64 rss_pages[RSS_KINDS];
	char comm[OBS_COMM_LEN];
};

#endif /* OBSERVER_H */
