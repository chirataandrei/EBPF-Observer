/*
 * Scenario consumer over a Unix socket: market-data's consumer with a
 * configurable amount of work per message (see scenario.h).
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
	struct sockaddr_un addr = {0};
	struct sc_consumer consumer;
	PacketData packet;
	int result;
	int fd;

	if (sc_consumer_init(&consumer) < 0)
		return 1;

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		perror("socket");
		return 1;
	}

	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCKET_PATH);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("connect");
		close(fd);
		return 1;
	}

	for (;;) {
		result = recv_all(fd, &packet, sizeof(packet));
		if (result == 0)
			break;
		if (result < 0) {
			perror("recv");
			close(fd);
			return 1;
		}
		if (sc_consume(&consumer, &packet) < 0) {
			close(fd);
			return 1;
		}
	}

	sc_consumer_done(&consumer);
	close(fd);
	return 0;
}
