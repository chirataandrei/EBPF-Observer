/* Command line parsing. */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#include "obs.h"

int parse_pid(const char *str, pid_t *pid)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*pid = (pid_t)val;
	return 0;
}
