/* Declarations shared by the user-side modules of the observer. */
#ifndef OBS_H
#define OBS_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>
#include <linux/types.h>

#include "observer.h"

/* cli.c */
int parse_pid(const char *str, pid_t *pid);

/* output.c */
void print_sample(FILE *out, pid_t pid, const struct syscall_stats *s);

#endif /* OBS_H */
