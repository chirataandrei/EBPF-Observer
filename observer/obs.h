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
	/* As given on the command line, in our PID namespace. */
	pid_t pids[MAX_TARGETS];
	int npids;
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

/* output.c */
void print_sample(FILE *out, pid_t pid, const struct syscall_stats *s);

#endif /* OBS_H */
