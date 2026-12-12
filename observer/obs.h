/* Declarations shared by the user-side modules of the observer. */
#ifndef OBS_H
#define OBS_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "observer.h"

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
};

struct observer_bpf;

struct targets {
	struct observer_bpf *skel;
	struct target list[MAX_TARGETS];
	int n;
	/* The observer's own global tgid, for spawn mode. */
	__u32 self_tgid;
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
pid_t target_spawn(struct targets *ts, char **cmd, bool tree, bool hide_stdout);

/* events.c */
struct ring_buffer *events_open(struct targets *ts, int map_fd);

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

void print_meta(const struct obs_config *cfg, const struct targets *ts);
void print_sample(const struct target *t, __u64 elapsed_ns,
		  const struct proc_stats *s);

#endif /* OBS_H */
