/*
 * io-lab [BLOCKS [BLOCK_SIZE [MESSAGES]]]
 *
 * I/O with a known answer, through a file, a pipe and a socket pair:
 *  - writes BLOCKS blocks to a file (write, pwrite, writev), with an
 *    fsync every 10 blocks, and reads them back (read, pread);
 *  - sends MESSAGES messages of 64 bytes through a pipe and as many
 *    through a UNIX socket pair, reading each one back;
 *  - makes 7 reads that fail (bad descriptor).
 * Reports the bytes and calls it made as one JSON line on stderr; the
 * line itself is included in the totals. Linked statically, so that the
 * dynamic loader adds no reads of its own.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/uio.h>

#define TMP_FILE "io-lab.tmp"
#define MSG_SIZE 64
#define BAD_READS 7

static unsigned long long rd_bytes, wr_bytes, rd_ops, wr_ops, errors, fsyncs;

static void die(const char *what)
{
	perror(what);
	exit(1);
}

static void wr(ssize_t n, size_t want)
{
	if (n != (ssize_t)want)
		die("write");
	wr_bytes += n;
	wr_ops++;
}

static void rd(ssize_t n, size_t want)
{
	if (n != (ssize_t)want)
		die("read");
	rd_bytes += n;
	rd_ops++;
}

static void file_io(long blocks, size_t bs)
{
	char *buf = malloc(bs);
	struct iovec iov[2];
	long i;
	int fd;

	memset(buf, 'x', bs);
	fd = open(TMP_FILE, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		die(TMP_FILE);
	iov[0].iov_base = buf;
	iov[0].iov_len = bs / 2;
	iov[1].iov_base = buf + bs / 2;
	iov[1].iov_len = bs - bs / 2;
	for (i = 0; i < blocks; i++) {
		if (i % 3 == 0)
			wr(write(fd, buf, bs), bs);
		else if (i % 3 == 1)
			wr(pwrite(fd, buf, bs, i * bs), bs);
		else
			wr(writev(fd, iov, 2), bs);
		/* pwrite does not move the file offset */
		if (lseek(fd, (i + 1) * bs, SEEK_SET) < 0)
			die("lseek");
		if (i % 10 == 9) {
			if (fsync(fd))
				die("fsync");
			fsyncs++;
		}
	}
	if (lseek(fd, 0, SEEK_SET) < 0)
		die("lseek");
	for (i = 0; i < blocks; i++) {
		if (i % 2)
			rd(pread(fd, buf, bs, i * bs), bs);
		else
			rd(read(fd, buf, bs), bs);
		if (lseek(fd, (i + 1) * bs, SEEK_SET) < 0)
			die("lseek");
	}
	close(fd);
	unlink(TMP_FILE);
	free(buf);
}

static void message_io(long messages)
{
	char msg[MSG_SIZE] = "message";
	int p[2], s[2];
	long i;

	if (pipe(p) || socketpair(AF_UNIX, SOCK_STREAM, 0, s))
		die("pipe/socketpair");
	for (i = 0; i < messages; i++) {
		wr(write(p[1], msg, sizeof(msg)), sizeof(msg));
		rd(read(p[0], msg, sizeof(msg)), sizeof(msg));
		wr(send(s[0], msg, sizeof(msg), 0), sizeof(msg));
		rd(recv(s[1], msg, sizeof(msg), 0), sizeof(msg));
	}
	close(p[0]);
	close(p[1]);
	close(s[0]);
	close(s[1]);
}

int main(int argc, char **argv)
{
	long blocks = argc > 1 ? atol(argv[1]) : 1000;
	size_t bs = argc > 2 ? (size_t)atol(argv[2]) : 4096;
	long messages = argc > 3 ? atol(argv[3]) : 500;
	char line[256], c;
	int i, len;

	file_io(blocks, bs);
	message_io(messages);
	for (i = 0; i < BAD_READS; i++)
		if (read(-1, &c, 1) < 0)
			errors++;

	/* Fixed width fields: the length is known before the totals are. */
	len = snprintf(line, sizeof(line),
		       "{\"iolab\":1,\"read_bytes\":%12d,\"write_bytes\":%12d,"
		       "\"read_ops\":%10d,\"write_ops\":%10d,"
		       "\"io_errors\":%6d,\"fsyncs\":%8d}\n",
		       0, 0, 0, 0, 0, 0);
	wr_bytes += len;
	wr_ops++;
	snprintf(line, sizeof(line),
		 "{\"iolab\":1,\"read_bytes\":%12llu,\"write_bytes\":%12llu,"
		 "\"read_ops\":%10llu,\"write_ops\":%10llu,"
		 "\"io_errors\":%6llu,\"fsyncs\":%8llu}\n",
		 rd_bytes, wr_bytes, rd_ops, wr_ops, errors, fsyncs);
	if (write(2, line, len) != len)
		return 1;
	return 0;
}
