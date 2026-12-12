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

#define SAMPLE_INTERVAL_SEC 1

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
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
	struct stat st;
	int ret = 1;
	int ncpus;
	pid_t pid;
	int err;

	if (argc != 2 || parse_pid(argv[1], &pid)) {
		fprintf(stderr, "Usage: %s PID\n", argv[0]);
		return 1;
	}

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0) {
		fprintf(stderr, "Cannot determine CPU count: %s\n",
			strerror(-ncpus));
		return 1;
	}

	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu) {
		perror("calloc");
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		goto out;
	}
	if (stat("/proc/self/ns/pid", &st)) {
		perror("stat /proc/self/ns/pid");
		goto out;
	}
	skel->rodata->target_tgid = pid;
	skel->rodata->pidns_dev = st.st_dev;
	skel->rodata->pidns_ino = st.st_ino;

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to load/attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);

	while (!stopping) {
		sleep(SAMPLE_INTERVAL_SEC);
		if (stopping)
			break; /* don't emit a partial interval */

		err = read_totals(skel->maps.stats, percpu, ncpus, &cur);
		if (err) {
			fprintf(stderr, "Failed to read stats: %s\n",
				strerror(-err));
			goto out;
		}
		delta = cur;
		stats_sub(&delta, &prev);
		prev = cur;
		print_sample(stdout, pid, &delta);
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(percpu);
	return ret;
}
