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
	"  -h, --help            show this help\n"
	"\n"
	"Syscall details:\n"
	"      --per-syscall K   list the K syscalls with the most total "
	"time\n"
	"                        per process and interval (default 8, 0: "
	"off)\n"
	"      --top N           list the N slowest syscalls per interval\n"
	"                        (default 5, 0: off)\n"
	"      --slow-us US      only syscalls of at least US microseconds "
	"go\n"
	"                        into that list (default 1000)\n"
	"      --alert-us US     latency_alert line and warning for every\n"
	"                        syscall of at least US microseconds "
	"(default off)\n"
	"      --stacks          add the user stack to slow syscalls and "
	"alerts\n"
	"      --per-fd K        list the K descriptors (files, sockets, "
	"pipes)\n"
	"                        with the most bytes read and written per\n"
	"                        process and interval (default 4, 0: off)\n"
	"\n"
	"Application metrics:\n"
	"      --app BINARY      probe the marker functions work_publish,\n"
	"                        work_start and work_finish of BINARY: "
	"messages,\n"
	"                        message latency, processing time, queue "
	"depth\n"
	"                        (may be given several times)\n"
	"\n"
	"Cost of the observer:\n"
	"      --self-stats      observer_stats line per interval: runs and "
	"time of\n"
	"                        every BPF program, CPU time of the observer\n"
	"      --no-sched        do not load the scheduler programs (no CPU "
	"time,\n"
	"                        context switch, runnable or off-CPU "
	"metrics)\n";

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
	enum {
		OPT_PER_SYSCALL = 256,
		OPT_TOP,
		OPT_SLOW_US,
		OPT_ALERT_US,
		OPT_STACKS,
		OPT_PER_FD,
		OPT_SELF_STATS,
		OPT_NO_SCHED,
		OPT_APP,
	};
	static const struct option longopts[] = {
		{"per-syscall", required_argument, NULL, OPT_PER_SYSCALL},
		{"top", required_argument, NULL, OPT_TOP},
		{"slow-us", required_argument, NULL, OPT_SLOW_US},
		{"alert-us", required_argument, NULL, OPT_ALERT_US},
		{"stacks", no_argument, NULL, OPT_STACKS},
		{"per-fd", required_argument, NULL, OPT_PER_FD},
		{"self-stats", no_argument, NULL, OPT_SELF_STATS},
		{"no-sched", no_argument, NULL, OPT_NO_SCHED},
		{"app", required_argument, NULL, OPT_APP},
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
	cfg->per_syscall = 8;
	cfg->top = 5;
	cfg->slow_us = 1000;
	cfg->per_fd = 4;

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
		case OPT_PER_SYSCALL:
			if (parse_uint(optarg, 0, MAX_SYSCALL_NR, &val)) {
				fprintf(stderr, "invalid --per-syscall: %s\n",
					optarg);
				return -1;
			}
			cfg->per_syscall = val;
			break;
		case OPT_TOP:
			if (parse_uint(optarg, 0, 100, &val)) {
				fprintf(stderr, "invalid --top: %s\n", optarg);
				return -1;
			}
			cfg->top = val;
			break;
		case OPT_SLOW_US:
		case OPT_ALERT_US:
			if (parse_uint(optarg, 1, 3600UL * 1000000, &val)) {
				fprintf(stderr, "invalid threshold: %s\n",
					optarg);
				return -1;
			}
			if (opt == OPT_SLOW_US)
				cfg->slow_us = val;
			else
				cfg->alert_us = val;
			break;
		case OPT_STACKS:
			cfg->stacks = true;
			break;
		case OPT_PER_FD:
			if (parse_uint(optarg, 0, MAX_FD_ENTRIES, &val)) {
				fprintf(stderr, "invalid --per-fd: %s\n",
					optarg);
				return -1;
			}
			cfg->per_fd = val;
			break;
		case OPT_SELF_STATS:
			cfg->self_stats = true;
			break;
		case OPT_NO_SCHED:
			cfg->no_sched = true;
			break;
		case OPT_APP:
			if (cfg->napps == MAX_APPS) {
				fprintf(stderr, "too many --app (max %d)\n",
					MAX_APPS);
				return -1;
			}
			cfg->apps[cfg->napps++] = optarg;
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
