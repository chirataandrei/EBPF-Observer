/*
 * Application metrics, included by observer.bpf.c: uprobes on three
 * marker functions that an application calls around its unit of work
 * (--app BINARY, attached by user space in app.c).
 *
 *   work_publish(id)             a producer made message id available
 *   work_start(id, publish_ns)   a consumer starts on it; publish_ns is
 *                                the CLOCK_MONOTONIC time it was made at
 *   work_finish(id)              the same thread is done with it
 *
 * The kernel cannot tell where a message begins and ends in shared
 * memory or in a byte stream; these calls say it, whatever the IPC. IDs
 * are expected to grow along the stream (1, 2, 3, ...), which is what
 * lets a backlog be computed from the highest ID on each side. The
 * programs run in the context of the calling thread, and the uprobes
 * fire for every process that runs the binary: other processes are
 * filtered out by the targets lookup, like syscalls.
 */
#ifndef APP_BPF_H
#define APP_BPF_H

SEC("uprobe")
int BPF_UPROBE(on_work_publish, __u64 id)
{
	struct target_info *t;
	struct proc_stats *s;
	struct app_info *a;

	t = lookup_target(bpf_get_current_pid_tgid() >> 32);
	if (!t)
		return 0;
	s = slot_stats(t->slot);
	if (s)
		s->app_published++;
	a = bpf_map_lookup_elem(&app, &t->slot);
	if (a && id > a->published_id)
		a->published_id = id;
	return 0;
}

SEC("uprobe")
int BPF_UPROBE(on_work_start, __u64 id, __u64 publish_ns)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u64 now = bpf_ktime_get_ns();
	struct thread_state *st;
	struct target_info *t;
	struct proc_stats *s;
	struct app_info *a;

	t = lookup_target(pid_tgid >> 32);
	if (!t)
		return 0;
	st = get_thread((__u32)pid_tgid, pid_tgid >> 32, t);
	if (st)
		st->work_start_ns = now;
	a = bpf_map_lookup_elem(&app, &t->slot);
	if (a && id > a->started_id)
		a->started_id = id;
	s = slot_stats(t->slot);
	if (!s)
		return 0;
	s->app_started++;
	/* A publish time from another clock would be in the future. */
	if (publish_ns && publish_ns <= now) {
		s->app_latency_ns += now - publish_ns;
		s->app_latency_hist[lat_bucket(now - publish_ns)]++;
	}
	return 0;
}

SEC("uprobe")
int BPF_UPROBE(on_work_finish, __u64 id)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u32 tid = (__u32)pid_tgid;
	__u64 now = bpf_ktime_get_ns();
	struct thread_state *st;
	struct target_info *t;
	struct proc_stats *s;

	t = lookup_target(pid_tgid >> 32);
	if (!t)
		return 0;
	s = slot_stats(t->slot);
	if (!s)
		return 0;
	s->app_finished++;
	st = bpf_map_lookup_elem(&threads, &tid);
	if (st && st->work_start_ns) {
		s->app_work_ns += now - st->work_start_ns;
		s->app_work_hist[lat_bucket(now - st->work_start_ns)]++;
		st->work_start_ns = 0;
	}
	return 0;
}

#endif /* APP_BPF_H */
