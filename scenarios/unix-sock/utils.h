#ifndef SC_UNIX_SOCK_UTILS_H
#define SC_UNIX_SOCK_UTILS_H

#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/types.h>

#define SOCKET_PATH "/tmp/scenario_producer_consumer.sock"

static inline int send_all(int fd, const void *buffer, size_t length)
{
	const char *p = (const char *)buffer;

	while (length > 0) {
		ssize_t n = send(fd, p, length, 0);

		if (n < 0 && errno == EINTR)
			continue;

		if (n <= 0)
			return -1;

		p += n;
		length -= (size_t)n;
	}

	return 0;
}

static inline int recv_all(int fd, void *buffer, size_t length)
{
	char *p = (char *)buffer;
	size_t received = 0;

	while (received < length) {
		ssize_t n = recv(fd, p + received, length - received, 0);

		if (n < 0 && errno == EINTR)
			continue;

		if (n < 0)
			return -1;

		if (n == 0)
			return received == 0 ? 0 : -1;

		received += (size_t)n;
	}

	return 1;
}

#endif /* SC_UNIX_SOCK_UTILS_H */
