/* Declarations shared by the user-side modules of the observer. */
#ifndef OBS_H
#define OBS_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>
#include <linux/types.h>

#include "observer.h"

struct obs_config {
	unsigned int interval_ms; /* sampling interval */
	unsigned int duration_s;  /* 0: until interrupted */
	const char *output;	  /* NULL: stdout */
	pid_t pids[MAX_TARGETS];  /* as given, in our PID namespace */
	int npids;
};

/* cli.c */
int parse_pid(const char *str, pid_t *pid);
int parse_args(int argc, char **argv, struct obs_config *cfg);
void usage(FILE *f, const char *prog);

/* output.c */
void print_sample(FILE *out, pid_t pid, const struct syscall_stats *s);

#endif /* OBS_H */
