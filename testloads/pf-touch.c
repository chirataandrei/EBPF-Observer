/*
 * pf-touch ANON_PAGES [HOLD_MS [FILE_PAGES [SHMEM_PAGES]]]
 *
 * Page faults and resident memory with a known answer:
 *  - maps ANON_PAGES anonymous pages and writes to each one once: one
 *    minor fault and one more resident anonymous page per page;
 *  - writes a file of FILE_PAGES pages, drops it from the page cache,
 *    maps it and reads every page with readahead off: major faults and
 *    resident file pages;
 *  - maps SHMEM_PAGES pages of a memfd and writes to them: resident
 *    shared memory.
 * Then it reports what the kernel counted (getrusage, /proc/self/status)
 * as one JSON line on stderr and keeps the memory for HOLD_MS, so that
 * an observer can sample it. Only this test reads /proc.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define TMP_FILE "pf-touch.tmp"

static long page;

static void die(const char *what)
{
	perror(what);
	exit(1);
}

/* Resident memory in kB: RssAnon, RssFile, RssShmem. */
static void read_rss(long kb[3])
{
	static const char *const keys[] = {"RssAnon:", "RssFile:", "RssShmem:"};
	char line[128];
	FILE *f = fopen("/proc/self/status", "r");
	int i;

	kb[0] = kb[1] = kb[2] = 0;
	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
		for (i = 0; i < 3; i++)
			if (!strncmp(line, keys[i], strlen(keys[i])))
				kb[i] = atol(line + strlen(keys[i]));
	fclose(f);
}

static volatile unsigned char sink;

static void touch(unsigned char *p, long pages, int write)
{
	long i;

	for (i = 0; i < pages; i++) {
		if (write)
			p[i * page] = 1;
		else
			sink += p[i * page];
	}
}

static unsigned char *map_file(long pages)
{
	unsigned char *p, *buf;
	long i;
	int fd;

	fd = open(TMP_FILE, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		die(TMP_FILE);
	buf = calloc(1, page);
	for (i = 0; i < pages; i++)
		if (write(fd, buf, page) != page)
			die("write");
	free(buf);
	/* On disk and out of the page cache: reading it needs I/O. */
	if (fsync(fd) || posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED))
		die("fsync/fadvise");
	p = mmap(NULL, pages * page, PROT_READ, MAP_PRIVATE, fd, 0);
	if (p == MAP_FAILED)
		die("mmap file");
	/* No readahead and no fault-around: one fault per page. */
	madvise(p, pages * page, MADV_RANDOM);
	close(fd);
	unlink(TMP_FILE);
	return p;
}

int main(int argc, char **argv)
{
	long anon = argc > 1 ? atol(argv[1]) : 25600;
	long hold_ms = argc > 2 ? atol(argv[2]) : 1000;
	long file = argc > 3 ? atol(argv[3]) : 0;
	long shmem = argc > 4 ? atol(argv[4]) : 0;
	struct timespec ts = {hold_ms / 1000, hold_ms % 1000 * 1000000L};
	unsigned char *a, *f = NULL, *s = NULL;
	struct rusage r0, r1, r2;
	long kb[3];
	int fd;

	page = sysconf(_SC_PAGESIZE);
	a = mmap(NULL, anon * page, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (a == MAP_FAILED)
		die("mmap");
	/* A huge page would take one fault for 512 pages. */
	madvise(a, anon * page, MADV_NOHUGEPAGE);
	if (file)
		f = map_file(file);
	if (shmem) {
		fd = memfd_create("pf-touch", 0);
		if (fd < 0 || ftruncate(fd, shmem * page))
			die("memfd");
		s = mmap(NULL, shmem * page, PROT_READ | PROT_WRITE, MAP_SHARED,
			 fd, 0);
		if (s == MAP_FAILED)
			die("mmap memfd");
		close(fd);
	}

	getrusage(RUSAGE_SELF, &r0);
	touch(a, anon, 1);
	getrusage(RUSAGE_SELF, &r1);
	if (f)
		touch(f, file, 0);
	if (s)
		touch(s, shmem, 1);
	getrusage(RUSAGE_SELF, &r2);
	read_rss(kb);

	fprintf(stderr,
		"{\"pftouch\":1,\"page_size\":%ld,\"anon_pages\":%ld,"
		"\"file_pages\":%ld,\"shmem_pages\":%ld,"
		"\"anon_minor\":%ld,\"file_major\":%ld,"
		"\"minor\":%ld,\"major\":%ld,"
		"\"rss_anon_kb\":%ld,\"rss_file_kb\":%ld,\"rss_shmem_kb\":%ld}"
		"\n",
		page, anon, file, shmem, r1.ru_minflt - r0.ru_minflt,
		r2.ru_majflt - r1.ru_majflt, r2.ru_minflt, r2.ru_majflt, kb[0],
		kb[1], kb[2]);

	nanosleep(&ts, NULL);
	return 0;
}
