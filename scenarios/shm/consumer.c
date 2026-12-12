/*
 * Scenario consumer over shared memory: market-data's consumer with a
 * configurable amount of work per message (see scenario.h).
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "utils.h"

int main(void)
{
	struct sc_consumer consumer;
	struct Info *info;
	PacketData packet;
	void *ptr;
	int fd;

	if (sc_consumer_init(&consumer) < 0)
		return 1;

	fd = shm_open(SHM_OBJECT_NAME, O_RDWR, 0666);
	if (fd < 0) {
		perror("shm_open");
		return 1;
	}

	ptr = mmap(NULL, sizeof(struct Info), PROT_READ | PROT_WRITE,
		   MAP_SHARED, fd, 0);
	if (ptr == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	info = ptr;

	for (;;) {
		pthread_mutex_lock(&info->mutex);

		/* waiting while the buffer is empty */
		while (info->nrConsumed == info->nrProduced && !info->finished)
			pthread_cond_wait(&info->cond, &info->mutex);

		if (info->nrConsumed == info->nrProduced && info->finished) {
			pthread_mutex_unlock(&info->mutex);
			break;
		}

		packet = info->packets[info->nrConsumed % BUFFER_LIMIT];
		info->nrConsumed++;
		/*
		 * The producer and the other consumers wait on the same
		 * condition: wake them all, so the one this is meant for
		 * (the producer, if the buffer was full) is among them.
		 */
		pthread_cond_broadcast(&info->cond);

		pthread_mutex_unlock(&info->mutex);

		if (sc_consume(&consumer, &packet) < 0)
			return 1;
	}

	sc_consumer_done(&consumer);
	close(fd);
	munmap(ptr, sizeof(struct Info));
	/* With several consumers only the first one finds it. */
	shm_unlink(SHM_OBJECT_NAME);
	return 0;
}
