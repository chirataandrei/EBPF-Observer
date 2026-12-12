#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

__u64 now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (__u64)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/*
 * Collect the spawned command, so it does not stay a zombie; with block,
 * wait for it to exit. Returns true once it has been collected.
 */
static bool reap(pid_t child, bool block)
{
	int status;

	if (waitpid(child, &status, block ? 0 : WNOHANG) <= 0)
		return false;
	if (WIFEXITED(status))
		pr_info("PID %d exited with status %d", child,
			WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		pr_info("PID %d killed by signal %d", child, WTERMSIG(status));
	return true;
}

static void install_signals(void)
{
	struct sigaction sa = {.sa_handler = on_signal};

	/* No SA_RESTART: a signal must cut the sleep short. */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}

/*
 * A missed process_exit event (full ring buffer) must not keep us running
 * forever: also check that the process still exists. kill(pid, 0) only
 * asks the kernel, it does not read any metric.
 */
static void check_alive(struct targets *ts)
{
	int i;

	for (i = 0; i < ts->n; i++) {
		struct target *t = &ts->list[i];

		if (!t->exited && kill(t->pid, 0) && errno == ESRCH) {
			pr_warn("PID %d is gone but its exit was not seen",
				t->pid);
			t->exited = true;
		}
	}
}

/*
 * Print one sample line per target and remember the new totals. Targets
 * that exited get this last sample (their final partial interval) and are
 * then dropped.
 */
static int sample(struct targets *ts, struct proc_stats *percpu, int ncpus,
		  __u64 elapsed_ns, __u64 *dropped)
{
	static struct proc_stats cur[MAX_TARGETS];
	struct proc_stats delta;
	__u64 *c, *d, *p;
	size_t w;
	int i, err;

	check_alive(ts);
	for (i = 0; i < ts->n; i++) {
		err = target_read(ts, &ts->list[i], percpu, ncpus, &cur[i]);
		if (err) {
			pr_err("failed to read stats of PID %d: %s",
			       ts->list[i].pid, strerror(-err));
			return err;
		}
	}
	/* After the counters, so nothing is counted twice. */
	if (!ts->cfg->no_sched)
		targets_add_inflight(ts, cur);
	err = syscalls_sample(ts);
	if (!err)
		err = fds_sample(ts);
	if (err) {
		pr_err("failed to read the per-syscall or per-fd table: %s",
		       strerror(-err));
		return err;
	}

	app_sample(ts);

	*dropped = 0;
	for (i = 0; i < ts->n; i++) {
		struct target *t = &ts->list[i];

		/*
		 * Kernel counters are cumulative: report the difference. A
		 * time still in progress was estimated at the previous
		 * sample; if the kernel's figure has not caught up with that
		 * estimate yet, report 0 and keep the estimate.
		 */
		c = (__u64 *)&cur[i];
		d = (__u64 *)&delta;
		p = (__u64 *)&t->prev;
		for (w = 0; w < PROC_STATS_WORDS; w++) {
			if (c[w] >= p[w]) {
				d[w] = c[w] - p[w];
				p[w] = c[w];
			} else {
				d[w] = 0;
			}
		}
		target_read_rss(ts, t);
		print_sample(ts, t, elapsed_ns, &delta);
		*dropped += delta.dropped_events;
		t->n_slow = 0;
	}
	for (i = ts->n - 1; i >= 0; i--)
		if (ts->list[i].exited)
			target_remove(ts, &ts->list[i]);
	return blkdevs_sample(ts);
}

/*
 * The page fault programs are fentry/fexit programs, which need BPF
 * trampolines; a kernel may lack them (older arm64) or not export the
 * function. They are attached by hand, so that the observer can go on
 * without page fault metrics instead of refusing to start.
 */
static void faults_prepare(struct observer_bpf *skel, struct obs_config *cfg)
{
	bpf_program__set_autoattach(skel->progs.on_fault_enter, false);
	bpf_program__set_autoattach(skel->progs.on_fault_exit, false);
	if (libbpf_find_vmlinux_btf_id("handle_mm_fault", BPF_TRACE_FENTRY) > 0)
		return;
	bpf_program__set_autoload(skel->progs.on_fault_enter, false);
	bpf_program__set_autoload(skel->progs.on_fault_exit, false);
	cfg->no_faults = true;
}

static void faults_attach(struct observer_bpf *skel, struct obs_config *cfg)
{
	if (cfg->no_faults)
		goto off;
	skel->links.on_fault_enter =
		bpf_program__attach(skel->progs.on_fault_enter);
	if (!skel->links.on_fault_enter)
		goto fail;
	skel->links.on_fault_exit =
		bpf_program__attach(skel->progs.on_fault_exit);
	if (skel->links.on_fault_exit)
		return;
	bpf_link__destroy(skel->links.on_fault_enter);
	skel->links.on_fault_enter = NULL;
fail:
	cfg->no_faults = true;
off:
	pr_warn("page fault metrics are not available on this kernel "
		"(no fentry on handle_mm_fault)");
}

/* Threshold for slow syscall events: the lower of the two that are set. */
static __u64 event_threshold(const struct obs_config *cfg)
{
	__u64 slow = cfg->top ? cfg->slow_us * 1000ULL : 0;
	__u64 alert = cfg->alert_us * 1000ULL;

	if (!slow || (alert && alert < slow))
		return alert;
	return slow;
}

/*
 * Events were lost: the ring buffer cannot keep up with slow syscall
 * events at this threshold. Double it, except past the alert threshold:
 * alerts are explicitly asked for, and the losses are reported anyway.
 */
static void raise_threshold(struct targets *ts, struct observer_bpf *skel)
{
	__u64 alert = ts->cfg->alert_us * 1000ULL;
	__u64 cur = skel->bss->event_ns, next = cur * 2;

	if (!cur || (alert && cur >= alert))
		return;
	if (alert && next > alert)
		next = alert;
	skel->bss->event_ns = next;
	if (ts->slow_ns)
		ts->slow_ns = next;
	pr_warn("events lost: slow syscall threshold raised to %llu us",
		(unsigned long long)next / 1000);
}

int main(int argc, char **argv)
{
	LIBBPF_OPTS(bpf_object_open_opts, open_opts);
	struct proc_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	struct ring_buffer *rb = NULL;
	static struct targets ts;
	struct obs_config cfg;
	__u64 interval_ns, next, last, now, end = 0, dropped;
	FILE *out = stdout;
	struct stat st;
	struct target *t;
	pid_t child = 0;
	int timeout_ms;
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
	skel->rodata->per_syscall = cfg.per_syscall > 0;
	skel->rodata->want_stacks = cfg.stacks;
	skel->rodata->per_fd = cfg.per_fd > 0;
	skel->rodata->page_size = sysconf(_SC_PAGESIZE);
	faults_prepare(skel, &cfg);
	app_prepare(skel, &cfg);
	/* Since Linux 6.5; without it the issuing task owns the request. */
	if (libbpf_find_vmlinux_btf_id("block_io_start", BPF_TRACE_RAW_TP) > 0)
		skel->rodata->rq_owner_at_start = true;
	else
		bpf_program__set_autoload(skel->progs.on_io_start, false);
	/* The task iterator runs on demand, not as an attached probe. */
	bpf_program__set_autoattach(skel->progs.dump_tasks, false);
	if (cfg.no_sched) {
		bpf_program__set_autoload(skel->progs.on_switch, false);
		bpf_program__set_autoload(skel->progs.on_wakeup, false);
		bpf_program__set_autoload(skel->progs.on_wakeup_new, false);
		bpf_program__set_autoload(skel->progs.on_migrate, false);
	}
	/* Before load, so every run of every program is counted. */
	if (cfg.self_stats && selfstats_init(skel->obj))
		cfg.self_stats = false;

	err = observer_bpf__load(skel);
	if (!err)
		err = io_init(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		pr_err("failed to load/attach BPF programs: %s",
		       strerror(-err));
		goto out;
	}

	faults_attach(skel, &cfg);
	if (app_attach(skel, &cfg))
		goto out;

	/* After attach, so nothing that starts in between is missed. */
	if (targets_init(&ts, skel, cfg.pids, cfg.npids, cfg.tree))
		goto out;
	ts.cfg = &cfg;
	ts.ncpus = ncpus;
	ts.slow_ns = cfg.top ? cfg.slow_us * 1000ULL : 0;
	skel->bss->event_ns = event_threshold(&cfg);
	if (cfg.cmd) {
		child = target_spawn(&ts, cfg.cmd, cfg.tree, out == stdout);
		if (child < 0)
			goto out;
	}

	output_init(out);
	print_meta(&cfg, &ts);

	rb = events_open(&ts, bpf_map__fd(skel->maps.events));
	if (!rb)
		goto out;

	install_signals();
	pr_info("sampling every %u ms; Ctrl-C to stop", cfg.interval_ms);

	interval_ns = (__u64)cfg.interval_ms * 1000000ULL;
	last = now_ns();
	next = last + interval_ns;
	if (cfg.duration_s)
		end = last + (__u64)cfg.duration_s * 1000000000ULL;

	/*
	 * Wait for events until the next sampling deadline. A signal makes
	 * ring_buffer__poll() return early and ends the loop without
	 * emitting a partial interval.
	 */
	while (!stopping) {
		now = now_ns();
		if (now < next) {
			timeout_ms = (next - now + 999999) / 1000000;
			err = ring_buffer__poll(rb, timeout_ms);
			if (err < 0 && err != -EINTR) {
				pr_err("ring buffer poll failed: %s",
				       strerror(-err));
				goto out;
			}
			continue;
		}

		/* Fixed deadlines: no drift from the time spent sampling. */
		next += interval_ns;
		/* Events that happened before the sample come before it. */
		ring_buffer__consume(rb);
		/*
		 * Our own child stays a zombie until we collect it, and a
		 * zombie still answers kill(pid, 0): if its process_exit
		 * event was lost, only this notices that it is gone.
		 */
		if (child > 0 && reap(child, false)) {
			t = target_find_pid(&ts, child);
			if (t)
				t->exited = true;
			child = 0;
		}
		if (sample(&ts, percpu, ncpus, now - last, &dropped))
			goto out;
		if (cfg.self_stats)
			selfstats_sample(now - last);
		if (dropped)
			raise_threshold(&ts, skel);
		last = now;

		if (!ts.n) {
			pr_info("all observed processes have exited");
			break;
		}
		if (end && next > end + interval_ns / 2)
			break;
	}
	ret = 0;

out:
	ring_buffer__free(rb);
	app_close();
	observer_bpf__destroy(skel);
	selfstats_close();
	free(percpu);
	if (out && out != stdout)
		fclose(out);
	if (child > 0 && !reap(child, !stopping))
		pr_info("PID %d is still running", child);
	pr_debug("observer exiting with status %d", ret);
	log_close();
	return ret;
}
