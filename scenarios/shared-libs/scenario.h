/*
 * What the scenario producers and consumers share: the message, the
 * parameters (environment variables) and the consumer's work on a message.
 *
 * Parameters, all optional:
 *   SC_MESSAGES    producer: messages to send (default 3000000, as many
 *                  as market-data-long has updates)
 *   SC_BURST       producer: pause after every SC_BURST messages
 *                  (default 0: never pause)
 *   SC_PAUSE_US    producer: length of that pause, in microseconds
 *   SC_CONSUMERS   producer: consumers to serve (default 1)
 *   SC_DELAY_US    consumer: sleep this long for every message (default 0)
 *   SC_LOG         consumer: append every update to this file
 *   SC_SYNC_EVERY  consumer: fsync the log after this many updates
 *                  (default 0: never)
 *   SC_MARK_EVERY  both: call the marker functions for every Nth message
 *                  (default 1: for all of them)
 */
#ifndef SCENARIO_H
#define SCENARIO_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "helper.h"

typedef struct packet {
	/* CLOCK_MONOTONIC when the update was produced. */
	struct timespec timestamp;
	/* 1, 2, 3, ... over the whole run, whoever consumes it. */
	uint64_t seq;
	unsigned int price;
	char symbol[7];
} PacketData;

/*
 * Markers for observing the application from outside: empty functions
 * for a tool to put probes on (the observer's --app option), called
 * around the unit of work. They say what the kernel cannot see: which
 * message is being handled and when it was published.
 *
 *   work_publish(id)            the producer made message id available
 *   work_start(id, publish_ns)  a consumer starts on it; publish_ns is
 *                               the message's CLOCK_MONOTONIC timestamp
 *   work_finish(id)             the consumer is done with it
 *
 * noinline and the empty asm keep the calls in the program at any
 * optimization level. Without a probe a call costs a few nanoseconds;
 * with one, about a microsecond: SC_MARK_EVERY thins them out.
 */
__attribute__((noinline)) void work_publish(uint64_t id)
{
	(void)id;
	__asm__ volatile("");
}

__attribute__((noinline)) void work_start(uint64_t id, uint64_t publish_ns)
{
	(void)id;
	(void)publish_ns;
	__asm__ volatile("");
}

__attribute__((noinline)) void work_finish(uint64_t id)
{
	(void)id;
	__asm__ volatile("");
}

static inline unsigned long sc_env(const char *name, unsigned long def)
{
	const char *v = getenv(name);
	unsigned long n;
	char *end;

	if (!v || !*v)
		return def;
	errno = 0;
	n = strtoul(v, &end, 10);
	if (errno || *end || *v == '-') {
		fprintf(stderr, "%s: not a number: %s\n", name, v);
		exit(2);
	}
	return n;
}

static inline void sc_sleep_us(unsigned long us)
{
	struct timespec ts = {us / 1000000, (us % 1000000) * 1000};

	while (clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts) == EINTR)
		;
}

/* The next update: a symbol and a price that keep changing. */
static inline void sc_fill(PacketData *p, uint64_t seq)
{
	static const char *const symbols[] = {"IBM",  "AMZN", "GOOGL", "NVDA",
					      "MSFT", "AAPL", "META",  "TSLA",
					      "F",    "BMW"};
	static uint64_t x = 88172645463325252ULL;

	/* xorshift64 */
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;

	memset(p, 0, sizeof(*p));
	strcpy(p->symbol, symbols[x % 10]);
	p->price = (x >> 8) % 1000 + 1;
	p->seq = seq;
	clock_gettime(CLOCK_MONOTONIC, &p->timestamp);
}

/* The producer's pace: SC_BURST messages, then a pause of SC_PAUSE_US. */
struct sc_pace {
	unsigned long burst;
	unsigned long pause_us;
	unsigned long mark_every;
};

static inline void sc_pace_init(struct sc_pace *pace)
{
	pace->burst = sc_env("SC_BURST", 0);
	pace->pause_us = sc_env("SC_PAUSE_US", 0);
	pace->mark_every = sc_env("SC_MARK_EVERY", 1);
}

/* Call right before the message is handed to the consumers. */
static inline void sc_publish(const struct sc_pace *pace, uint64_t seq)
{
	if (pace->mark_every && seq % pace->mark_every == 0)
		work_publish(seq);
}

static inline void sc_pace(const struct sc_pace *pace, uint64_t seq)
{
	if (pace->burst && pace->pause_us && seq % pace->burst == 0)
		sc_sleep_us(pace->pause_us);
}

/* What a consumer does with every message. */
struct sc_consumer {
	HashMap map;
	unsigned long delay_us;
	unsigned long sync_every;
	unsigned long mark_every;
	int log_fd;
	uint64_t consumed;
};

static inline int sc_consumer_init(struct sc_consumer *c)
{
	const char *log = getenv("SC_LOG");

	memset(c, 0, sizeof(*c));
	c->delay_us = sc_env("SC_DELAY_US", 0);
	c->sync_every = sc_env("SC_SYNC_EVERY", 0);
	c->mark_every = sc_env("SC_MARK_EVERY", 1);
	c->log_fd = -1;
	if (log && *log) {
		c->log_fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (c->log_fd < 0) {
			perror(log);
			return -1;
		}
	}
	if (map_init(&c->map, 10) < 0) {
		perror("map_init");
		return -1;
	}
	return 0;
}

static inline int sc_consume(struct sc_consumer *c, const PacketData *p)
{
	bool marked = c->mark_every && p->seq % c->mark_every == 0;
	char line[48];
	int len;

	if (marked)
		work_start(p->seq, (uint64_t)p->timestamp.tv_sec * 1000000000 +
					   p->timestamp.tv_nsec);
	if (map_set(&c->map, p->symbol, p->price) < 0) {
		perror("map_set");
		return -1;
	}
	c->consumed++;
	if (c->log_fd >= 0) {
		len = snprintf(line, sizeof(line), "%s %u\n", p->symbol,
			       p->price);
		if (write(c->log_fd, line, len) != len) {
			perror("write");
			return -1;
		}
		if (c->sync_every && c->consumed % c->sync_every == 0 &&
		    fsync(c->log_fd) < 0) {
			perror("fsync");
			return -1;
		}
	}
	if (c->delay_us)
		sc_sleep_us(c->delay_us);
	if (marked)
		work_finish(p->seq);
	return 0;
}

static inline void sc_consumer_done(struct sc_consumer *c)
{
	printf("[consumer]: consumed %llu messages\n",
	       (unsigned long long)c->consumed);
	map_destroy(&c->map);
	if (c->log_fd >= 0)
		close(c->log_fd);
}

#endif /* SCENARIO_H */
