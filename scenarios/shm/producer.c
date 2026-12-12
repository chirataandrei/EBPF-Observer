/*
 * Scenario producer over shared memory: market-data's producer with a
 * configurable pace (see scenario.h). Any number of consumers may take
 * messages from the same circular buffer.
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "utils.h"

int main(void)
{
	unsigned long messages = sc_env("SC_MESSAGES", 3000000);
	pthread_mutexattr_t attr;
	pthread_condattr_t condattr;
	struct sc_pace pace;
	struct Info *info;
	PacketData packet;
	uint64_t seq;
	void *ptr;
	int fd;

	sc_pace_init(&pace);

	fd = shm_open(SHM_OBJECT_NAME, O_CREAT | O_RDWR, 0666);
	if (fd < 0) {
		perror("shm_open");
		return 1;
	}
	if (ftruncate(fd, sizeof(struct Info)) == -1) {
		perror("ftruncate");
		close(fd);
		return 1;
	}

	ptr = mmap(NULL, sizeof(struct Info), PROT_READ | PROT_WRITE,
		   MAP_SHARED, fd, 0);
	if (ptr == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(ptr, 0, sizeof(struct Info));
	info = ptr;

	pthread_mutexattr_init(&attr);
	pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
	pthread_mutex_init(&info->mutex, &attr);
	pthread_mutexattr_destroy(&attr);

	pthread_condattr_init(&condattr);
	pthread_condattr_setpshared(&condattr, PTHREAD_PROCESS_SHARED);
	pthread_cond_init(&info->cond, &condattr);
	pthread_condattr_destroy(&condattr);

	for (seq = 1; seq <= messages; seq++) {
		pthread_mutex_lock(&info->mutex);

		/* waiting while the buffer is full */
		while (info->nrProduced - info->nrConsumed == BUFFER_LIMIT)
			pthread_cond_wait(&info->cond, &info->mutex);

		/* Timestamp and publish only when the message can enter the queue. */
		sc_fill(&packet, seq);
		sc_publish(&pace, seq);
		info->packets[info->nrProduced % BUFFER_LIMIT] = packet;
		info->nrProduced++;
		pthread_cond_signal(&info->cond);

		pthread_mutex_unlock(&info->mutex);

		sc_pace(&pace, seq);
	}

	pthread_mutex_lock(&info->mutex);
	info->finished = true;
	/* Every consumer has to see the end, not only one of them. */
	pthread_cond_broadcast(&info->cond);
	pthread_mutex_unlock(&info->mutex);

	printf("[producer]: produced %lu messages\n", messages);
	close(fd);
	munmap(ptr, sizeof(struct Info));
	return 0;
}
