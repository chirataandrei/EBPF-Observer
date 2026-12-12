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

/* Print one sample line per target and remember the new totals. */
static int sample(struct targets *ts, struct proc_stats *percpu, int ncpus,
		  __u64 elapsed_ns)
{
	struct proc_stats cur, delta;
	const __u64 *p;
	__u64 *d;
	size_t w;
	int i, err;

	for (i = 0; i < ts->n; i++) {
		struct target *t = &ts->list[i];

		err = target_read(ts, t, percpu, ncpus, &cur);
		if (err) {
			pr_err("failed to read stats of PID %d: %s", t->pid,
			       strerror(-err));
			return err;
		}
		/* Kernel counters are cumulative: report the difference. */
		delta = cur;
		d = (__u64 *)&delta;
		p = (const __u64 *)&t->prev;
		for (w = 0; w < PROC_STATS_WORDS; w++)
			d[w] -= p[w];
		t->prev = cur;
		print_sample(t, elapsed_ns, &delta);
	}
	return 0;
}

int main(int argc, char **argv)
{
	LIBBPF_OPTS(bpf_object_open_opts, open_opts);
	struct proc_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	static struct targets ts;
	struct obs_config cfg;
	__u64 interval_ns, next, last, now, end = 0;
	FILE *out = stdout;
	struct stat st;
	int ret = 1;
	int ncpus;
	int err;

	if (parse_args(argc, argv, &cfg)) {
		fprintf(stderr, "Try '%s --help'.\n", argv[0]);
		return 1;
	}
	if (log_init(cfg.log_level, cfg.log_file))
		return 1;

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
	/*
	 * Identifies our PID namespace, so BPF can translate global IDs into
	 * the PIDs we print. This is not a metric read from /proc.
	 */
	if (stat("/proc/self/ns/pid", &st)) {
		pr_err("stat /proc/self/ns/pid: %s", strerror(errno));
		goto out;
	}
	skel->rodata->pidns_ino = st.st_ino;
	/* The task iterator runs on demand, not as an attached probe. */
	bpf_program__set_autoattach(skel->progs.dump_tasks, false);

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		pr_err("failed to load/attach BPF programs: %s",
		       strerror(-err));
		goto out;
	}

	/* After attach, so nothing that starts in between is missed. */
	if (targets_init(&ts, skel, cfg.pids, cfg.npids))
		goto out;

	output_init(out);
	print_meta(&cfg, &ts);

	install_signals();
	pr_info("sampling every %u ms; Ctrl-C to stop", cfg.interval_ms);

	interval_ns = (__u64)cfg.interval_ms * 1000000ULL;
	last = now_ns();
	next = last + interval_ns;
	if (cfg.duration_s)
		end = last + (__u64)cfg.duration_s * 1000000000ULL;

	while (!stopping) {
		if (!sleep_until(next) || stopping)
			break; /* don't emit a partial interval */
		/* Fixed deadlines: no drift from the time spent sampling. */
		next += interval_ns;

		now = now_ns();
		if (sample(&ts, percpu, ncpus, now - last))
			goto out;
		last = now;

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
