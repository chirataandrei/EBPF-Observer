/*
 * Scenario producer over a Unix socket: market-data's producer with a
 * configurable pace and number of consumers (see scenario.h). Messages
 * are dealt to the consumers in turn, one connection each.
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "../shared-libs/scenario.h"
#include "utils.h"

int main(void)
{
	unsigned long messages = sc_env("SC_MESSAGES", 3000000);
	unsigned long consumers = sc_env("SC_CONSUMERS", 1);
	struct sockaddr_un addr = {0};
	struct sc_pace pace;
	PacketData packet;
	unsigned long i;
	int server_fd;
	uint64_t seq;
	int ret = 1;
	int *fds;

	sc_pace_init(&pace);
	if (consumers < 1 || consumers > 64) {
		fprintf(stderr, "SC_CONSUMERS must be between 1 and 64\n");
		return 2;
	}
	fds = calloc(consumers, sizeof(*fds));
	if (!fds) {
		perror("calloc");
		return 1;
	}

	server_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (server_fd < 0) {
		perror("socket");
		return 1;
	}

	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCKET_PATH);
	unlink(SOCKET_PATH);

	if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("bind");
		close(server_fd);
		return 1;
	}
	if (listen(server_fd, consumers) < 0) {
		perror("listen");
		goto out;
	}

	printf("[producer]: Waiting for %lu consumer(s)...\n", consumers);
	fflush(stdout);
	for (i = 0; i < consumers; i++) {
		fds[i] = accept(server_fd, NULL, NULL);
		if (fds[i] < 0) {
			perror("accept");
			goto out;
		}
	}

	for (seq = 1; seq <= messages; seq++) {
		/* Timestamped just before it is handed to the socket. */
		sc_fill(&packet, seq);
		sc_publish(&pace, seq);
		if (send_all(fds[(seq - 1) % consumers], &packet,
			     sizeof(packet)) < 0) {
			perror("send");
			goto out;
		}
		sc_pace(&pace, seq);
	}
	printf("[producer]: produced %lu messages\n", messages);
	ret = 0;

out:
	for (i = 0; i < consumers; i++) {
		if (fds[i] > 0) {
			shutdown(fds[i], SHUT_WR);
			close(fds[i]);
		}
	}
	close(server_fd);
	unlink(SOCKET_PATH);
	free(fds);
	return ret;
}
