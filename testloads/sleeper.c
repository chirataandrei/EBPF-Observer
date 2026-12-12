/*
 * Sleep test: one thread that works for WORK_US microseconds, then sleeps
 * for PERIOD_MS milliseconds, for SECONDS seconds.
 *
 * Usage: sleeper [PERIOD_MS [SECONDS [WORK_US]]]   (defaults: 10 5 0)
 *
 * Expected: one voluntary switch per period, cpu_percent close to
 * WORK_US / (PERIOD_MS * 1000 + WORK_US) * 100, and off-CPU time that is
 * almost all blocked, in periods of about PERIOD_MS each. Prints the
 * kernel's own accounting on exit (selfstat line on stderr).
 */
#include <stdlib.h>
#include <time.h>

#include "selfstat.h"

static double now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static volatile unsigned long sink;

int main(int argc, char **argv)
{
	long period_ms = argc > 1 ? atol(argv[1]) : 10;
	long seconds = argc > 2 ? atol(argv[2]) : 5;
	long work_us = argc > 3 ? atol(argv[3]) : 0;
	struct timespec ts;
	double end, stop, before_sleep;
	unsigned long i;

	if (period_ms <= 0 || period_ms >= 1000 || seconds <= 0 ||
	    work_us < 0) {
		fprintf(stderr,
			"usage: %s [PERIOD_MS<1000 [SECONDS [WORK_US]]]\n",
			argv[0]);
		return 1;
	}

	end = now_s() + seconds;
	while (now_s() < end) {
		stop = now_s() + work_us / 1e6;
		while (now_s() < stop)
			for (i = 0; i < 1000; i++)
				sink += i;
		ts.tv_sec = 0;
		ts.tv_nsec = period_ms * 1000000L;
		before_sleep = now_s();
		while (nanosleep(&ts, &ts))
			;
		/* The wakeup-to-CPU delay fits inside the excess sleep time. */
		selfstat_total.sleep_overrun_ms +=
			(now_s() - before_sleep) * 1000 - period_ms;
	}

	selfstat_add_thread();
	selfstat_print();
	return 0;
}
