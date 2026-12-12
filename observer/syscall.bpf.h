/*
 * Per-syscall statistics and slow syscall events, included by
 * observer.bpf.c and used by its sys_exit program.
 */
#ifndef SYSCALL_BPF_H
#define SYSCALL_BPF_H

/*
 * Add one completed syscall to the (process, syscall) entry, creating it
 * on first use. A full table is counted as a lost record.
 */
static __always_inline void count_syscall(struct proc_stats *s, __u32 slot,
					  __u32 nr, __u64 dur, bool error)
{
	struct sc_key key = {.slot = slot};
	struct sc_stat *v, zero = {};
	__u64 epoch = sc_epoch;
	__u32 i = epoch & 1;

	key.nr = nr < MAX_SYSCALL_NR ? nr : MAX_SYSCALL_NR - 1;
	v = bpf_map_lookup_elem(&sc_stats, &key);
	if (!v) {
		bpf_map_update_elem(&sc_stats, &key, &zero, BPF_NOEXIST);
		v = bpf_map_lookup_elem(&sc_stats, &key);
		if (!v) {
			s->dropped_events++;
			return;
		}
	}

	v->count++;
	if (error)
		v->errors++;
	v->total_ns += dur;
	/* First syscall of a new interval on this CPU: restart the max. */
	if (v->max_epoch[i] != epoch) {
		v->max_epoch[i] = epoch;
		v->max_ns[i] = 0;
	}
	if (dur > v->max_ns[i])
		v->max_ns[i] = dur;
}

/*
 * Report a syscall that took at least event_ns, with what the scheduler
 * did to it (switch_out/switch_in fill the sc_* fields while it runs)
 * and, with --stacks, the user stack that made it.
 */
static __always_inline void slow_syscall(void *ctx, struct thread_state *st,
					 __u32 slot, __u64 dur, long ret)
{
	struct task_struct *task = bpf_get_current_task_btf();
	struct stack_event *se = NULL;
	struct event *e;

	if (want_stacks) {
		e = new_event_size(EV_SLOW_SYSCALL, task, slot,
				   sizeof(struct stack_event));
		se = (struct stack_event *)e;
	} else {
		e = new_event(EV_SLOW_SYSCALL, task, slot);
	}
	if (!e)
		return;

	e->slow.nr = st->sc_nr;
	e->slow.ret = ret;
	e->slow.duration_ns = dur;
	e->slow.blocked_ns = st->sc_blocked_ns;
	e->slow.runnable_ns = st->sc_runnable_ns;
	e->slow.switches = st->sc_switches;
	if (se)
		se->stack_bytes =
			bpf_get_stack(ctx, se->frames, sizeof(se->frames),
				      BPF_F_USER_STACK | BPF_F_USER_BUILD_ID);
	bpf_ringbuf_submit(e, 0);
}

#endif /* SYSCALL_BPF_H */
