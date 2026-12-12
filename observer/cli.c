/* Command line parsing. */
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "obs.h"

static const char usage_text[] =
	"Usage: %s [options] PID [PID...]\n"
	"       %s [options] [PID...] -- COMMAND [ARG...]\n"
	"\n"
	"Attach to the given processes, or run COMMAND and observe it from "
	"its\n"
	"first instruction, and print one JSON line per process for every\n"
	"sampling interval. Stops when every observed process has exited.\n"
	"\n"
	"Options:\n"
	"  -i, --interval MS     sampling interval in ms (default 1000)\n"
	"  -d, --duration SEC    stop after SEC seconds (default: run until\n"
	"                        interrupted)\n"
	"  -t, --tree            also observe the children of the processes,\n"
	"                        present and future (a whole process tree)\n"
	"  -o, --output FILE     write JSON to FILE instead of stdout\n"
	"  -l, --log-file FILE   write diagnostics to FILE instead of stderr\n"
	"  -v, --verbose         more diagnostics (-vv adds libbpf debug "
	"output)\n"
	"  -q, --quiet           errors only\n"
	"  -h, --help            show this help\n";

void usage(FILE *f, const char *prog)
{
	fprintf(f, usage_text, prog, prog);
}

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

static int parse_uint(const char *str, unsigned long min, unsigned long max,
		      unsigned long *out)
{
	unsigned long val;
	char *end;

	if (*str == '-')
		return -1;
	errno = 0;
	val = strtoul(str, &end, 10);
	if (errno || end == str || *end || val < min || val > max)
		return -1;
	*out = val;
	return 0;
}

int parse_args(int argc, char **argv, struct obs_config *cfg)
{
	static const struct option longopts[] = {
		{"interval", required_argument, NULL, 'i'},
		{"duration", required_argument, NULL, 'd'},
		{"tree", no_argument, NULL, 't'},
		{"output", required_argument, NULL, 'o'},
		{"log-file", required_argument, NULL, 'l'},
		{"verbose", no_argument, NULL, 'v'},
		{"quiet", no_argument, NULL, 'q'},
		{"help", no_argument, NULL, 'h'},
		{NULL, 0, NULL, 0},
	};
	unsigned long val;
	int opt;
	int i;

	memset(cfg, 0, sizeof(*cfg));
	cfg->interval_ms = 1000;
	cfg->log_level = L_INFO;

	while ((opt = getopt_long(argc, argv, "+i:d:to:l:vqh", longopts,
				  NULL)) != -1) {
		switch (opt) {
		case 'i':
			if (parse_uint(optarg, 10, 3600 * 1000, &val)) {
				fprintf(stderr, "invalid interval: %s\n",
					optarg);
				return -1;
			}
			cfg->interval_ms = val;
			break;
		case 'd':
			if (parse_uint(optarg, 1, UINT_MAX, &val)) {
				fprintf(stderr, "invalid duration: %s\n",
					optarg);
				return -1;
			}
			cfg->duration_s = val;
			break;
		case 't':
			cfg->tree = true;
			break;
		case 'o':
			cfg->output = optarg;
			break;
		case 'l':
			cfg->log_file = optarg;
			break;
		case 'v':
			if (cfg->log_level < L_TRACE)
				cfg->log_level++;
			break;
		case 'q':
			cfg->log_level = L_ERR;
			break;
		case 'h':
			usage(stdout, argv[0]);
			exit(0);
		default:
			return -1;
		}
	}

	/* getopt consumes a "--" that comes right after the options. */
	if (optind > 1 && !strcmp(argv[optind - 1], "--") && optind < argc) {
		cfg->cmd = &argv[optind];
		argc = optind;
	}
	for (i = optind; i < argc; i++) {
		if (!strcmp(argv[i], "--")) {
			if (i + 1 < argc)
				cfg->cmd = &argv[i + 1];
			break;
		}
		if (cfg->npids == MAX_TARGETS) {
			fprintf(stderr, "too many PIDs (max %d)\n",
				MAX_TARGETS);
			return -1;
		}
		if (parse_pid(argv[i], &cfg->pids[cfg->npids])) {
			fprintf(stderr, "invalid PID: %s\n", argv[i]);
			return -1;
		}
		cfg->npids++;
	}

	if (!cfg->npids && !cfg->cmd) {
		fprintf(stderr, "no PID or command given\n");
		return -1;
	}
	return 0;
}
