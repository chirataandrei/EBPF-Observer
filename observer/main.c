#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "obs.h"
#include "observer.skel.h"

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static __u64 now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (__u64)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* Sleep until an absolute CLOCK_MONOTONIC deadline; false if interrupted. */
static bool sleep_until(__u64 deadline_ns)
{
	struct timespec ts = {
		.tv_sec = deadline_ns / 1000000000ULL,
		.tv_nsec = deadline_ns % 1000000000ULL,
	};

	return clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == 0;
}

static void install_signals(void)
{
	struct sigaction sa = {.sa_handler = on_signal};

	/* No SA_RESTART: a signal must cut the sleep short. */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}

static void stats_add(struct syscall_stats *dst,
		      const struct syscall_stats *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->errors += src->errors;
	dst->unmatched_exits += src->unmatched_exits;
	dst->start_failures += src->start_failures;
}

static void stats_sub(struct syscall_stats *dst,
		      const struct syscall_stats *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->errors -= src->errors;
	dst->unmatched_exits -= src->unmatched_exits;
	dst->start_failures -= src->start_failures;
}

static int read_totals(const struct bpf_map *map, struct syscall_stats *percpu,
		       int ncpus, struct syscall_stats *total)
{
	__u32 zero = 0;
	int cpu;
	int err;

	/*
	 * A per-CPU lookup fills one value per possible CPU, so the buffer
	 * must hold ncpus entries (each value is padded to 8 bytes; the
	 * struct is all __u64, so sizeof() already is).
	 */
	err = bpf_map__lookup_elem(map, &zero, sizeof(zero), percpu,
				   ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	memset(total, 0, sizeof(*total));
	for (cpu = 0; cpu < ncpus; cpu++)
		stats_add(total, &percpu[cpu]);
	return 0;
}

int main(int argc, char **argv)
{
	struct syscall_stats prev = {0}, cur, delta;
	struct syscall_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	LIBBPF_OPTS(bpf_object_open_opts, open_opts);
	struct obs_config cfg;
	__u64 interval_ns, next, end = 0;
	FILE *out = stdout;
	struct stat st;
	int ret = 1;
	int ncpus;
	pid_t pid;
	int err;

	if (parse_args(argc, argv, &cfg)) {
		fprintf(stderr, "Try '%s --help'.\n", argv[0]);
		return 1;
	}
	if (log_init(cfg.log_level, cfg.log_file))
		return 1;
	pid = cfg.pids[0];
	if (cfg.npids > 1)
		pr_warn("only the first PID is observed for now");

	if (cfg.output) {
		out = fopen(cfg.output, "w");
		if (!out) {
			pr_err("cannot open %s: %s", cfg.output,
			       strerror(errno));
			goto out;
		}
	}

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0) {
		pr_err("cannot determine CPU count: %s", strerror(-ncpus));
		goto out;
	}

	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu) {
		pr_err("out of memory");
		goto out;
	}

	/* -vv: also ask the verifier for per-program statistics. */
	open_opts.kernel_log_level = cfg.log_level >= L_TRACE ? 4 : 0;
	skel = observer_bpf__open_opts(&open_opts);
	if (!skel) {
		pr_err("failed to open BPF object");
		goto out;
	}
	if (stat("/proc/self/ns/pid", &st)) {
		pr_err("stat /proc/self/ns/pid: %s", strerror(errno));
		goto out;
	}
	skel->rodata->target_tgid = pid;
	skel->rodata->pidns_dev = st.st_dev;
	skel->rodata->pidns_ino = st.st_ino;

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		pr_err("failed to load/attach BPF programs: %s",
		       strerror(-err));
		goto out;
	}

	install_signals();
	pr_info("watching PID %d every %u ms; Ctrl-C to stop", pid,
		cfg.interval_ms);

	interval_ns = (__u64)cfg.interval_ms * 1000000ULL;
	next = now_ns() + interval_ns;
	if (cfg.duration_s)
		end = now_ns() + (__u64)cfg.duration_s * 1000000000ULL;

	while (!stopping) {
		if (!sleep_until(next) || stopping)
			break; /* don't emit a partial interval */
		/* Fixed deadlines: no drift from the time spent sampling. */
		next += interval_ns;

		err = read_totals(skel->maps.stats, percpu, ncpus, &cur);
		if (err) {
			pr_err("failed to read stats: %s", strerror(-err));
			goto out;
		}
		delta = cur;
		stats_sub(&delta, &prev);
		prev = cur;
		print_sample(out, pid, &delta);

		if (end && next > end + interval_ns / 2)
			break;
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(percpu);
	if (out && out != stdout)
		fclose(out);
	pr_debug("observer exiting with status %d", ret);
	log_close();
	return ret;
}
