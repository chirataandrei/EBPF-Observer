/*
 * I/O metrics, included by observer.bpf.c: bytes and operations of the
 * read and write like syscalls, and block device request latency.
 */
#ifndef IO_BPF_H
#define IO_BPF_H

/*
 * Called for every completed syscall of a target. Which syscalls move
 * data, and in which direction, is in the io_class map: user space
 * fills it by name, so no syscall number is written here.
 */
static __always_inline void count_io(struct proc_stats *s, __u32 nr, __u64 dur,
				     long ret)
{
	__u32 *class = bpf_map_lookup_elem(&io_class, &nr);

	if (!class || *class == IO_NONE)
		return;
	if (ret < 0) {
		s->io_errors++;
		return;
	}
	if (*class == IO_READ) {
		s->read_bytes += ret;
		s->read_ops++;
	} else {
		s->write_bytes += ret;
		s->write_ops++;
	}
	s->io_hist[lat_bucket(dur)]++;
}

/*
 * A request is handed to the device driver. Remember when, and whether
 * an observed process is doing it: writes that the kernel flushes later
 * (a kworker, the journal) are issued by another task and only count
 * for the device. A request issued again (requeue) restarts its time.
 */
SEC("tp_btf/block_rq_issue")
int BPF_PROG(on_rq_issue, struct request *rq)
{
	struct rq_info info = {};
	struct target_info *t;
	__u64 key = (__u64)rq;

	t = lookup_target(bpf_get_current_pid_tgid() >> 32);
	info.issue_ns = bpf_ktime_get_ns();
	info.slot1 = t ? t->slot + 1 : 0;
	bpf_map_update_elem(&rq_start, &key, &info, BPF_ANY);
	return 0;
}

SEC("tp_btf/block_rq_complete")
int BPF_PROG(on_rq_complete, struct request *rq, int error,
	     unsigned int nr_bytes)
{
	struct blk_dev_stat *d, zero = {};
	struct gendisk *disk;
	struct proc_stats *s;
	struct rq_info *info;
	__u64 key = (__u64)rq;
	__u32 dev, slot, b;

	info = bpf_map_lookup_elem(&rq_start, &key);
	if (!info)
		return 0;
	b = lat_bucket(bpf_ktime_get_ns() - info->issue_ns);
	slot = info->slot1;
	/* Later partial completions of the same request find no entry. */
	bpf_map_delete_elem(&rq_start, &key);

	if (slot) {
		slot--;
		s = slot_stats(slot);
		if (s) {
			s->block_requests++;
			s->block_hist[b]++;
		}
	}

	disk = BPF_CORE_READ(rq, q, disk);
	if (!disk)
		return 0;
	dev = (__u32)BPF_CORE_READ(disk, major) << 20 |
	      (__u32)BPF_CORE_READ(disk, first_minor);
	d = bpf_map_lookup_elem(&blk_devs, &dev);
	if (!d) {
		bpf_map_update_elem(&blk_devs, &dev, &zero, BPF_NOEXIST);
		d = bpf_map_lookup_elem(&blk_devs, &dev);
		if (!d)
			return 0;
	}
	d->requests++;
	d->bytes += nr_bytes;
	d->hist[b]++;
	return 0;
}

#endif /* IO_BPF_H */
