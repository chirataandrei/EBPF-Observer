/*
 * I/O metrics, included by observer.bpf.c: bytes and operations of the
 * read and write like syscalls, and block device request latency.
 */
#ifndef IO_BPF_H
#define IO_BPF_H

/*
 * Add a successful read or write to its descriptor's entry. The syscall
 * just used the descriptor, so it is a valid index of the fd table; the
 * file behind it is identified by its inode. Type and name are looked
 * up once, when the entry is created.
 */
static __always_inline void count_fd(__u32 slot, __s32 fd, __u32 class,
				     long bytes)
{
	struct task_struct *task = (void *)bpf_get_current_task();
	struct fd_key key = {.slot = slot, .fd = fd};
	struct fd_stat *v, init = {};
	struct file *file = NULL;
	struct inode *inode;
	struct file **fds;

	if (fd < 0)
		return;
	fds = BPF_CORE_READ(task, files, fdt, fd);
	if (bpf_probe_read_kernel(&file, sizeof(file), fds + fd) || !file)
		return;
	inode = BPF_CORE_READ(file, f_inode);
	key.ino = BPF_CORE_READ(inode, i_ino);

	v = bpf_map_lookup_elem(&fd_stats, &key);
	if (!v) {
		init.mode = BPF_CORE_READ(inode, i_mode);
		bpf_probe_read_kernel_str(
			init.name, sizeof(init.name),
			BPF_CORE_READ(file, f_path.dentry, d_name.name));
		bpf_map_update_elem(&fd_stats, &key, &init, BPF_NOEXIST);
		v = bpf_map_lookup_elem(&fd_stats, &key);
		if (!v)
			return;
	}
	if (class == IO_READ) {
		__sync_fetch_and_add(&v->read_bytes, bytes);
		__sync_fetch_and_add(&v->read_ops, 1);
	} else {
		__sync_fetch_and_add(&v->write_bytes, bytes);
		__sync_fetch_and_add(&v->write_ops, 1);
	}
}

/*
 * Called for every completed syscall of a target. Which syscalls move
 * data, and in which direction, is in the io_class map: user space
 * fills it by name, so no syscall number is written here.
 */
static __always_inline void count_io(struct proc_stats *s, __u32 slot,
				     const struct thread_state *st, __u64 dur,
				     long ret)
{
	__u32 nr = st->sc_nr;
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
	if (per_fd)
		count_fd(slot, st->sc_fd, *class, ret);
}

/*
 * A request is handed to the device driver. Remember when, and whether
 * an observed process is doing it: writes that the kernel flushes later
 * (a kworker, the journal) are issued by another task and only count
 * for the device. A request issued again (requeue) restarts its time.
 */
/*
 * A request is set up from a bio, in the context of the task that
 * submitted it: this is where it gets its owner. Not every kernel has
 * this tracepoint (see rq_owner_at_start).
 */
SEC("tp_btf/block_io_start")
int BPF_PROG(on_io_start, struct request *rq)
{
	struct rq_info info = {};
	struct target_info *t;
	__u64 key = (__u64)rq;

	t = lookup_target(bpf_get_current_pid_tgid() >> 32);
	if (!t)
		return 0;
	info.slot1 = t->slot + 1;
	bpf_map_update_elem(&rq_start, &key, &info, BPF_ANY);
	return 0;
}

/*
 * The request goes to the device driver. This can happen later and in
 * any context (an interrupt that completes another request dispatches
 * the next one), so the current task is the owner only as a fallback.
 */
SEC("tp_btf/block_rq_issue")
int BPF_PROG(on_rq_issue, struct request *rq)
{
	struct rq_info info = {}, *started;
	struct target_info *t;
	__u64 key = (__u64)rq;

	info.issue_ns = bpf_ktime_get_ns();
	started = bpf_map_lookup_elem(&rq_start, &key);
	if (started) {
		started->issue_ns = info.issue_ns;
		return 0;
	}
	if (!rq_owner_at_start) {
		t = lookup_target(bpf_get_current_pid_tgid() >> 32);
		info.slot1 = t ? t->slot + 1 : 0;
	}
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
	__u64 key = (__u64)rq, issued;
	__u32 dev, slot, b;

	info = bpf_map_lookup_elem(&rq_start, &key);
	if (!info)
		return 0;
	b = lat_bucket(bpf_ktime_get_ns() - info->issue_ns);
	slot = info->slot1;
	issued = info->issue_ns;
	/* Later partial completions of the same request find no entry. */
	bpf_map_delete_elem(&rq_start, &key);
	/* Ended without reaching the driver: there is no latency. */
	if (!issued)
		return 0;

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
