/* Declarations shared by the user-side modules of the observer. */
#ifndef OBS_H
#define OBS_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "observer.h"

/* Binaries that can be given with --app. */
#define MAX_APPS 8

struct obs_config {
	/* Sampling interval. */
	unsigned int interval_ms;
	/* 0: run until interrupted. */
	unsigned int duration_s;
	/* NULL: JSON goes to stdout, diagnostics to stderr. */
	const char *output;
	const char *log_file;
	/* L_* */
	int log_level;
	/* Also observe every descendant of the given processes. */
	bool tree;
	/* As given on the command line, in our PID namespace. */
	pid_t pids[MAX_TARGETS];
	int npids;
	/* Command to run under observation (after "--"), or NULL. */
	char **cmd;
	/* Syscalls listed per process and interval (0: no table). */
	unsigned int per_syscall;
	/* Slowest syscalls listed per interval, and the threshold. */
	unsigned int top;
	unsigned long slow_us;
	/* latency_alert for syscalls at least this long (0: off). */
	unsigned long alert_us;
	/* Descriptors listed per process and interval (0: no table). */
	unsigned int per_fd;
	/* Record user stacks of slow syscalls. */
	bool stacks;
	/* Binaries whose work_* marker functions get uprobes (--app). */
	const char *apps[MAX_APPS];
	int napps;
	/* Report what the observer itself costs (observer_stats lines). */
	bool self_stats;
	/* Leave the scheduler programs out: no scheduler metrics. */
	bool no_sched;
	/* Set at startup if the page fault programs cannot be used here. */
	bool no_faults;
};

/* One syscall's figures for the interval being reported. */
struct sc_row {
	__u32 nr;
	__u64 count;
	__u64 errors;
	__u64 total_ns;
	__u64 max_ns;
};

/* Cumulative per-syscall counters at the previous sample. */
struct sc_prev {
	__u64 count;
	__u64 errors;
	__u64 total_ns;
};

/* One descriptor's I/O in the interval being reported. */
struct fd_row {
	struct fd_key key;
	/* Interval values; mode and name as in the map. */
	struct fd_stat io;
};

/* A slow syscall, as kept for the slowest_syscalls list. */
struct slow_rec {
	pid_t tid;
	__u32 nr;
	__s64 ret;
	__u64 duration_ns;
	__u64 blocked_ns;
	__u64 runnable_ns;
	__u32 switches;
	/* Frames recorded, -1 if no stack was asked for. */
	int nframes;
	struct obs_frame frames[MAX_STACK_DEPTH];
};

/* One observed process. */
struct target {
	/* Global tgid: key of the targets map. */
	__u32 tgid;
	/* PID in the observer's namespace: what the JSON shows. */
	pid_t pid;
	/* Index into the per-CPU stats array. */
	__u32 slot;
	char comm[OBS_COMM_LEN];
	/* Saw process_exit: report one last sample, then forget it. */
	bool exited;
	/* CPU time it had used before we started observing it. */
	__u64 base_cpu_ns;
	/* Counters at the previous sample. */
	struct proc_stats prev;
	/* Resident memory when last sampled. */
	struct rss_info rss;
	/* Position in the application's stream of work when last sampled. */
	struct app_info app;
	/* Per-syscall table (allocated on first use, MAX_SYSCALL_NR). */
	struct sc_prev *sc_prev;
	/* This interval's syscalls, sorted by total time. */
	struct sc_row *sc_rows;
	int n_sc_rows;
	/* This interval's descriptors with I/O, most bytes first. */
	struct fd_row *fd_rows;
	int n_fd_rows;
	int cap_fd_rows;
	/* This interval's slowest syscalls (cfg->top entries), slowest first. */
	struct slow_rec *slow;
	int n_slow;
};

struct observer_bpf;

struct targets {
	struct observer_bpf *skel;
	struct target list[MAX_TARGETS];
	int n;
	/* The observer's own global tgid, for spawn mode. */
	__u32 self_tgid;
	const struct obs_config *cfg;
	int ncpus;
	/* Current threshold of the slowest_syscalls list (0: off). */
	__u64 slow_ns;
	/* Highest work ID any target has published so far (--app). */
	__u64 app_published_id;
};

/* log.c: levels, from most to least severe */
enum { L_ERR, L_WARN, L_INFO, L_DEBUG, L_TRACE };

int log_init(int level, const char *path);
void log_close(void);
void log_msg(int level, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

#define pr_err(...) log_msg(L_ERR, __VA_ARGS__)
#define pr_warn(...) log_msg(L_WARN, __VA_ARGS__)
#define pr_info(...) log_msg(L_INFO, __VA_ARGS__)
#define pr_debug(...) log_msg(L_DEBUG, __VA_ARGS__)

/* cli.c */
int parse_pid(const char *str, pid_t *pid);
int parse_args(int argc, char **argv, struct obs_config *cfg);
void usage(FILE *f, const char *prog);

/* targets.c */
int scan_tasks(struct observer_bpf *skel, struct task_rec **recs, size_t *n);
int targets_init(struct targets *ts, struct observer_bpf *skel,
		 const pid_t *pids, int npids, bool tree);
struct target *target_find(struct targets *ts, __u32 tgid);
struct target *target_find_pid(struct targets *ts, pid_t pid);
struct target *target_add(struct targets *ts, __u32 tgid, pid_t pid,
			  const char *comm, __u32 flags);
struct target *target_track(struct targets *ts, __u32 tgid, pid_t pid,
			    __u32 slot, const char *comm);
int target_read(struct targets *ts, const struct target *t,
		struct proc_stats *percpu, int ncpus, struct proc_stats *total);
void target_remove(struct targets *ts, struct target *t);
void targets_add_inflight(struct targets *ts, struct proc_stats *totals);
void target_read_rss(struct targets *ts, struct target *t);
pid_t target_spawn(struct targets *ts, char **cmd, bool tree, bool hide_stdout);

/* syscalls.c */
const char *syscall_name(__u32 nr);
int syscall_nr(const char *name);
int syscalls_sample(struct targets *ts);
void syscalls_forget(struct targets *ts, struct target *t);

/* events.c */
struct ring_buffer *events_open(struct targets *ts, int map_fd);

/* io.c */
int io_init(struct observer_bpf *skel);
int blkdevs_sample(struct targets *ts);
int fds_sample(struct targets *ts);
void fds_forget(struct targets *ts, struct target *t);

/* app.c */
void app_prepare(struct observer_bpf *skel, const struct obs_config *cfg);
int app_attach(struct observer_bpf *skel, const struct obs_config *cfg);
void app_sample(struct targets *ts);
void app_close(void);

/* selfstats.c */
int selfstats_init(struct bpf_object *obj);
void selfstats_sample(__u64 elapsed_ns);
void selfstats_close(void);

/* main.c */
__u64 now_ns(void);

/* output.c: JSON Lines writer */
#define SCHEMA_VERSION 2

void output_init(FILE *f);
void jw_begin(void);
void jw_begin_event(const char *event);
void jw_end(void);
void jw_obj_begin(const char *key);
void jw_obj_end(void);
void jw_arr_begin(const char *key);
void jw_arr_end(void);
void jw_u64(const char *key, unsigned long long v);
void jw_i64(const char *key, long long v);
void jw_dbl(const char *key, double v, int decimals);
void jw_str(const char *key, const char *v);
void jw_u64_array(const char *key, const __u64 *v, int n);
void jw_stack(const char *key, const struct obs_frame *f, int n);

void print_meta(const struct obs_config *cfg, const struct targets *ts);
void print_sample(const struct targets *ts, const struct target *t,
		  __u64 elapsed_ns, const struct proc_stats *s);

#endif /* OBS_H */
