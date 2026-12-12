/*
 * Thread lifecycle test: every second, start K short-lived threads that
 * each sleep for LIFE_MS and exit. Run for SECONDS seconds.
 *
 * Usage: threads [K [SECONDS [LIFE_MS]]]   (defaults: 5 10 100)
 *
 * The observer should report exactly K thread_start and K thread_exit
 * events per second, with lifetime_ms close to LIFE_MS.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static long life_ms = 100;

static void sleep_ms(long ms)
{
	struct timespec ts = {
		.tv_sec = ms / 1000,
		.tv_nsec = (ms % 1000) * 1000000L,
	};

	while (nanosleep(&ts, &ts))
		;
}

static void *worker(void *arg)
{
	(void)arg;
	sleep_ms(life_ms);
	return NULL;
}

int main(int argc, char **argv)
{
	long k = argc > 1 ? atol(argv[1]) : 5;
	long seconds = argc > 2 ? atol(argv[2]) : 10;
	pthread_t *tids;
	long s, i;

	if (argc > 3)
		life_ms = atol(argv[3]);
	if (k <= 0 || seconds <= 0 || life_ms < 0 || life_ms >= 1000) {
		fprintf(stderr, "usage: %s [K [SECONDS [LIFE_MS<1000]]]\n",
			argv[0]);
		return 1;
	}

	tids = calloc(k, sizeof(*tids));
	if (!tids)
		return 1;

	for (s = 0; s < seconds; s++) {
		for (i = 0; i < k; i++)
			if (pthread_create(&tids[i], NULL, worker, NULL)) {
				perror("pthread_create");
				return 1;
			}
		for (i = 0; i < k; i++)
			pthread_join(tids[i], NULL);
		sleep_ms(1000 - life_ms);
	}

	free(tids);
	return 0;
}
