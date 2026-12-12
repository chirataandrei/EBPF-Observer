/*
 * What the observer itself costs (--self-stats): how many times each of
 * its BPF programs ran and for how long, from the kernel's run time
 * statistics, and the CPU time of the observer process.
 */
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <bpf/bpf.h>

#include "obs.h"

#define MAX_PROGS 32

static struct {
	/* Run time statistics stay enabled while this is open. */
	int stats_fd;
	struct bpf_object *obj;
	/* Totals at the previous sample, in program order. */
	__u64 run_cnt[MAX_PROGS];
	__u64 run_ns[MAX_PROGS];
	__u64 cpu_ns;
} ss = {.stats_fd = -1};

/* CPU time of this process, user and kernel. */
static __u64 self_cpu_ns(void)
{
	struct rusage ru;

	if (getrusage(RUSAGE_SELF, &ru))
		return 0;
	return (__u64)(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) *
		       1000000000ULL +
	       (__u64)(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1000ULL;
}

/*
 * Call before the programs are loaded: a program's counters start at
 * zero, and only runs made while statistics are enabled are counted.
 */
int selfstats_init(struct bpf_object *obj)
{
	int fd = bpf_enable_stats(BPF_STATS_RUN_TIME);

	if (fd < 0) {
		pr_warn("--self-stats ignored: cannot enable BPF run time "
			"statistics: %s",
			strerror(errno));
		return -1;
	}
	ss.stats_fd = fd;
	ss.obj = obj;
	ss.cpu_ns = self_cpu_ns();
	return 0;
}

void selfstats_close(void)
{
	if (ss.stats_fd >= 0)
		close(ss.stats_fd);
	ss.stats_fd = -1;
}

/*
 * One observer_stats line for the interval that just ended. The counts
 * are system wide: a program on a shared tracepoint (sched_switch,
 * sys_enter) also runs, and returns early, for every other process.
 */
void selfstats_sample(__u64 elapsed_ns)
{
	struct bpf_prog_info info;
	struct bpf_program *prog;
	__u64 cnt, ns, cpu, total_ns = 0;
	__u32 len;
	int i = 0;
	int fd;

	if (ss.stats_fd < 0)
		return;

	jw_begin_event("observer_stats");
	jw_u64("interval_ms", (elapsed_ns + 500000) / 1000000);
	jw_arr_begin("programs");
	bpf_object__for_each_program(prog, ss.obj)
	{
		fd = bpf_program__fd(prog);
		/* Not loaded (--no-sched). */
		if (fd < 0 || i == MAX_PROGS)
			continue;
		memset(&info, 0, sizeof(info));
		len = sizeof(info);
		if (bpf_obj_get_info_by_fd(fd, &info, &len)) {
			i++;
			continue;
		}
		cnt = info.run_cnt - ss.run_cnt[i];
		ns = info.run_time_ns - ss.run_ns[i];
		ss.run_cnt[i] = info.run_cnt;
		ss.run_ns[i] = info.run_time_ns;
		i++;
		total_ns += ns;

		jw_obj_begin(NULL);
		jw_str("name", bpf_program__name(prog));
		jw_u64("run_cnt", cnt);
		jw_dbl("run_time_ms", ns / 1e6, 3);
		jw_dbl("avg_ns", cnt ? (double)ns / cnt : 0.0, 1);
		jw_obj_end();
	}
	jw_arr_end();

	/* Percentages are of one CPU, like cpu_percent. */
	jw_dbl("bpf_time_ms", total_ns / 1e6, 3);
	jw_dbl("bpf_cpu_percent",
	       elapsed_ns ? 100.0 * total_ns / elapsed_ns : 0, 2);
	cpu = self_cpu_ns();
	ns = cpu > ss.cpu_ns ? cpu - ss.cpu_ns : 0;
	ss.cpu_ns = cpu;
	jw_dbl("observer_cpu_ms", ns / 1e6, 3);
	jw_dbl("observer_cpu_percent", elapsed_ns ? 100.0 * ns / elapsed_ns : 0,
	       2);
	jw_end();
}
