#ifndef SC_SHM_UTILS_H
#define SC_SHM_UTILS_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "../shared-libs/scenario.h"

#define SHM_OBJECT_NAME "scenario-shm-object"
#define BUFFER_LIMIT 100

struct Info {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	uint64_t nrProduced;
	uint64_t nrConsumed;
	PacketData packets[BUFFER_LIMIT];
	bool finished;
};

#endif /* SC_SHM_UTILS_H */
