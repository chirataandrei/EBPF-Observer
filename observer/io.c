/*
 * User side of the I/O metrics: tells the kernel side which syscalls
 * move data, and reports block device activity per interval.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <bpf/bpf.h>

#include "obs.h"
#include "observer.skel.h"

/*
 * Syscalls whose return value is a number of bytes read or written. They
 * are looked up by name in the table generated for the running kernel,
 * so a name that an architecture lacks (recv and send exist only on some)
 * is simply skipped. Calls that move data between two descriptors
 * (sendfile, splice, copy_file_range) are left out: they are neither.
 */
static const struct {
	const char *name;
	__u32 class;
} io_syscalls[] = {
	{"read", IO_READ},	{"pread64", IO_READ}, {"readv", IO_READ},
	{"preadv", IO_READ},	{"preadv2", IO_READ}, {"recvfrom", IO_READ},
	{"recvmsg", IO_READ},	{"recv", IO_READ},    {"write", IO_WRITE},
	{"pwrite64", IO_WRITE}, {"writev", IO_WRITE}, {"pwritev", IO_WRITE},
	{"pwritev2", IO_WRITE}, {"sendto", IO_WRITE}, {"sendmsg", IO_WRITE},
	{"send", IO_WRITE},
};

int io_init(struct observer_bpf *skel)
{
	size_t i;
	__u32 key;
	int nr, err, n = 0;

	for (i = 0; i < sizeof(io_syscalls) / sizeof(io_syscalls[0]); i++) {
		nr = syscall_nr(io_syscalls[i].name);
		if (nr < 0 || nr >= MAX_SYSCALL_NR)
			continue;
		key = nr;
		err = bpf_map__update_elem(skel->maps.io_class, &key,
					   sizeof(key), &io_syscalls[i].class,
					   sizeof(__u32), BPF_ANY);
		if (err) {
			pr_err("cannot fill the io_class map: %s",
			       strerror(-err));
			return err;
		}
		n++;
	}
	pr_debug("%d syscalls counted as I/O", n);
	return 0;
}

/* Devices seen so far and their totals at the previous sample. */
static struct {
	__u32 dev;
	struct blk_dev_stat prev;
} devs[MAX_BLK_DEVS];
static int ndevs;

static struct blk_dev_stat *dev_prev(__u32 dev)
{
	int i;

	for (i = 0; i < ndevs; i++)
		if (devs[i].dev == dev)
			return &devs[i].prev;
	if (ndevs == MAX_BLK_DEVS)
		return NULL;
	devs[ndevs].dev = dev;
	return &devs[ndevs++].prev;
}

/*
 * One block_device line for every device that completed requests in the
 * interval, whoever issued them: the journal and the kernel's writeback
 * threads do much of the I/O a process causes.
 */
int blkdevs_sample(struct targets *ts)
{
	static struct blk_dev_stat *percpu;
	struct bpf_map *map = ts->skel->maps.blk_devs;
	struct blk_dev_stat sum, delta, *prev;
	__u64 *s = (__u64 *)&sum, *d = (__u64 *)&delta, *p;
	__u32 key, next, *prevkey = NULL;
	char name[32];
	size_t w;
	int c;

	if (!percpu) {
		percpu = calloc(ts->ncpus, sizeof(*percpu));
		if (!percpu)
			return -ENOMEM;
	}
	while (!bpf_map__get_next_key(map, prevkey, &next, sizeof(next))) {
		key = next;
		prevkey = &key;
		if (bpf_map__lookup_elem(map, &key, sizeof(key), percpu,
					 ts->ncpus * sizeof(*percpu), 0))
			continue;
		memset(&sum, 0, sizeof(sum));
		for (c = 0; c < ts->ncpus; c++)
			for (w = 0; w < sizeof(sum) / sizeof(__u64); w++)
				s[w] += ((__u64 *)&percpu[c])[w];

		prev = dev_prev(key);
		if (!prev)
			continue;
		p = (__u64 *)prev;
		for (w = 0; w < sizeof(sum) / sizeof(__u64); w++) {
			d[w] = s[w] >= p[w] ? s[w] - p[w] : 0;
			p[w] = s[w];
		}
		if (!delta.requests)
			continue;

		snprintf(name, sizeof(name), "%u:%u", key >> 20, key & 0xfffff);
		jw_begin_event("block_device");
		jw_str("dev", name);
		jw_u64("requests", delta.requests);
		jw_u64("bytes", delta.bytes);
		jw_u64_array("latency_histogram_us", delta.hist, LAT_BUCKETS);
		jw_end();
	}
	return 0;
}
