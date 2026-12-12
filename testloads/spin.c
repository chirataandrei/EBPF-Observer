/*
 * CPU test: N threads that busy-loop for SECONDS seconds, while the main
 * thread waits for them.
 *
 * Usage: spin [N [SECONDS]]   (defaults: 1 5)
 *
 * Expected: cpu_percent close to N * 100 (if N CPUs are free), almost no
 * voluntary switches. Pinned to fewer CPUs than threads (taskset -c 0
 * spin 2), the threads share the CPU: each gets about half of it, and the
 * other half shows up as runnable delay and involuntary switches.
 *
 * On exit, prints the kernel's own accounting for all threads (selfstat
 * line on stderr) for comparison.
 */
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#include "selfstat.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct timespec deadline;
static volatile unsigned long sink;

static int before_deadline(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec < deadline.tv_sec || (now.tv_sec == deadline.tv_sec &&
						now.tv_nsec < deadline.tv_nsec);
}

static void *spinner(void *arg)
{
	unsigned long i;

	(void)arg;
	while (before_deadline())
		for (i = 0; i < 100000; i++)
			sink += i;

	pthread_mutex_lock(&lock);
	selfstat_add_thread();
	pthread_mutex_unlock(&lock);
	return NULL;
}

int main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 1;
	long seconds = argc > 2 ? atol(argv[2]) : 5;
	pthread_t *tids;
	long i;

	if (n <= 0 || seconds <= 0) {
		fprintf(stderr, "usage: %s [N [SECONDS]]\n", argv[0]);
		return 1;
	}
	tids = calloc(n, sizeof(*tids));
	if (!tids)
		return 1;

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec += seconds;
	for (i = 0; i < n; i++)
		if (pthread_create(&tids[i], NULL, spinner, NULL)) {
			perror("pthread_create");
			return 1;
		}
	for (i = 0; i < n; i++)
		pthread_join(tids[i], NULL);

	selfstat_add_thread();
	selfstat_print();
	free(tids);
	return 0;
}
