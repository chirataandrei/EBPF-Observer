/*
 * Scheduler metrics, included by observer.bpf.c.
 *
 * Every handler here starts with a lookup in the threads map, keyed by
 * the global tid of the task the event is about (not current: a wakeup
 * or a migration usually runs on another task's behalf). Threads that do
 * not belong to an observed process have no entry, so they cost one
 * lookup. The handlers never create entries: the last sched_switch after
 * sched_process_exit must not bring a thread back.
 *
 * A thread's life is a sequence of on-CPU slices and off-CPU periods:
 *
 *   switch in --(on CPU)--> switch out --(off CPU)--> switch in ...
 *
 * An off-CPU period starts blocked (voluntary switch: sleep, lock, I/O)
 * or runnable (involuntary switch: preempted). A blocked period turns
 * runnable at the wakeup. The runnable part ends at the next switch in.
 */
#ifndef SCHED_BPF_H
#define SCHED_BPF_H

/* Credit the slice a thread spent on the CPU until now. */
static __always_inline void end_oncpu(struct thread_state *st,
				      struct proc_stats *s, __u64 now)
{
	if (st->oncpu_ns && now > st->oncpu_ns)
		s->cpu_ns += now - st->oncpu_ns;
	st->oncpu_ns = 0;
}

static __always_inline void switch_out(struct thread_state *st, bool preempt,
				       unsigned int prev_state, __u64 now)
{
	struct proc_stats *s = slot_stats(st->slot);

	if (!s)
		return;
	end_oncpu(st, s, now);
	/*
	 * Same rule as the kernel's nvcsw/nivcsw: only a switch out of a
	 * thread that asked to sleep (state not TASK_RUNNING) and was not
	 * preempted is voluntary. Anything else leaves it on the run queue.
	 */
	if (preempt || prev_state == 0) {
		s->involuntary_switches++;
		st->runnable_ns = now;
	} else {
		s->voluntary_switches++;
		st->runnable_ns = 0;
	}
	if (st->sc_enter_ns)
		st->sc_switches++;
	st->offcpu_ns = now;
}

static __always_inline void switch_in(struct thread_state *st, __u64 now)
{
	struct proc_stats *s = slot_stats(st->slot);
	__u64 d, r, from;

	if (s && st->runnable_ns && now > st->runnable_ns) {
		d = now - st->runnable_ns;
		s->runnable_delay_ns += d;
		s->runnable_hist[lat_bucket(d)]++;
	}
	if (s && st->offcpu_ns && now > st->offcpu_ns) {
		d = now - st->offcpu_ns;
		s->offcpu_ns += d;
		s->offcpu_hist[lat_bucket(d)]++;
		r = 0;
		if (st->runnable_ns) {
			from = st->runnable_ns > st->offcpu_ns ? st->runnable_ns
							       : st->offcpu_ns;
			r = now - from;
			s->offcpu_runnable_ns += r;
		}
		/* Inside a syscall: evidence for a slow syscall event. */
		if (st->sc_enter_ns) {
			st->sc_runnable_ns += r;
			st->sc_blocked_ns += d - r;
		}
	}
	st->oncpu_ns = now;
	st->offcpu_ns = 0;
	st->runnable_ns = 0;
}

SEC("tp_btf/sched_switch")
int BPF_PROG(on_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	struct thread_state *st;
	__u64 now = 0;
	__u32 tid;

	tid = prev->pid;
	st = bpf_map_lookup_elem(&threads, &tid);
	if (st) {
		now = bpf_ktime_get_ns();
		switch_out(st, preempt, prev_state, now);
	}

	tid = next->pid;
	st = bpf_map_lookup_elem(&threads, &tid);
	if (st) {
		if (!now)
			now = bpf_ktime_get_ns();
		switch_in(st, now);
	}
	return 0;
}

/*
 * A blocked thread became runnable. Ignored while the thread is still on
 * a CPU (woken before it got to switch out) or already runnable.
 */
static __always_inline void mark_runnable(struct task_struct *p)
{
	__u32 tid = p->pid;
	struct thread_state *st;

	st = bpf_map_lookup_elem(&threads, &tid);
	if (st && !st->oncpu_ns && !st->runnable_ns)
		st->runnable_ns = bpf_ktime_get_ns();
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_wakeup, struct task_struct *p)
{
	mark_runnable(p);
	return 0;
}

/* First wakeup of a new thread: its wait for the first slice counts. */
SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_wakeup_new, struct task_struct *p)
{
	mark_runnable(p);
	return 0;
}

SEC("tp_btf/sched_migrate_task")
int BPF_PROG(on_migrate, struct task_struct *p, int dest_cpu)
{
	__u32 tid = p->pid;
	struct thread_state *st;
	struct proc_stats *s;

	st = bpf_map_lookup_elem(&threads, &tid);
	if (!st)
		return 0;
	s = slot_stats(st->slot);
	if (s)
		s->cpu_migrations++;
	return 0;
}

#endif /* SCHED_BPF_H */
