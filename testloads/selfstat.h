/*
 * What the kernel's scheduler accounting says about the calling thread,
 * read from /proc/thread-self. The test programs report it on exit so the
 * observer's figures can be checked against an independent source. Only
 * the tests read /proc; the observer does not.
 */
#ifndef SELFSTAT_H
#define SELFSTAT_H

#include <stdio.h>
#include <string.h>

struct selfstat {
	double cpu_ms;		 /* schedstat: time on a CPU */
	double run_delay_ms;	 /* schedstat: time waiting on a run queue */
	double sleep_overrun_ms; /* sleeper: elapsed minus requested sleep */
	unsigned long long voluntary;
	unsigned long long involuntary;
	unsigned long long migrations;
};

static struct selfstat selfstat_total;

/* Add the calling thread's counters to selfstat_total (under a lock). */
static void selfstat_add_thread(void)
{
	unsigned long long run_ns, wait_ns, v;
	char line[256];
	FILE *f;

	f = fopen("/proc/thread-self/schedstat", "r");
	if (f) {
		if (fscanf(f, "%llu %llu", &run_ns, &wait_ns) == 2) {
			selfstat_total.cpu_ms += run_ns / 1e6;
			selfstat_total.run_delay_ms += wait_ns / 1e6;
		}
		fclose(f);
	}

	f = fopen("/proc/thread-self/sched", "r");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *colon = strchr(line, ':');

		if (!colon || sscanf(colon + 1, "%llu", &v) != 1)
			continue;
		if (!strncmp(line, "nr_voluntary_switches", 21))
			selfstat_total.voluntary += v;
		else if (!strncmp(line, "nr_involuntary_switches", 23))
			selfstat_total.involuntary += v;
		else if (!strncmp(line, "se.nr_migrations", 16))
			selfstat_total.migrations += v;
	}
	fclose(f);
}

/* One JSON line on stderr, tagged so scripts can find it. */
static void selfstat_print(void)
{
	fprintf(stderr,
		"{\"selfstat\":1,\"cpu_ms\":%.3f,\"run_delay_ms\":%.3f,"
		"\"voluntary\":%llu,\"involuntary\":%llu,"
		"\"migrations\":%llu,\"sleep_overrun_ms\":%.3f}\n",
		selfstat_total.cpu_ms, selfstat_total.run_delay_ms,
		selfstat_total.voluntary, selfstat_total.involuntary,
		selfstat_total.migrations, selfstat_total.sleep_overrun_ms);
}

#endif /* SELFSTAT_H */
