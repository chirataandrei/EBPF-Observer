/*
 * Memory metrics, included by observer.bpf.c: page faults (fentry/fexit
 * on handle_mm_fault) and resident memory (kmem:rss_stat).
 */
#ifndef MEM_BPF_H
#define MEM_BPF_H

/* Faults the kernel does not count either: the address was not valid. */
#define FAULT_ERRORS                                         \
	(VM_FAULT_OOM | VM_FAULT_SIGBUS | VM_FAULT_SIGSEGV | \
	 VM_FAULT_HWPOISON | VM_FAULT_HWPOISON_LARGE | VM_FAULT_FALLBACK)

/*
 * The kernel's own, approximate, count of an mm counter: what the
 * rss_stat tracepoint reports too. kind must be a constant.
 */
#define MM_COUNTER(mm, kind) BPF_CORE_READ(mm, rss_stat[kind].count)

static __always_inline __u64 pages_to_bytes(__s64 pages)
{
	return pages > 0 ? pages * page_size : 0;
}

/*
 * Take the resident memory of a process from its mm, for the moments
 * when no rss_stat event will tell: a child just forked (its counters
 * were filled in by the parent) and a program just exec-ed.
 */
static __always_inline void rss_read(__u32 slot, struct task_struct *task)
{
	struct mm_struct *mm = BPF_CORE_READ(task, mm);
	struct rss_info *r = bpf_map_lookup_elem(&rss, &slot);

	if (!r || !mm)
		return;
	r->bytes[RSS_FILE] = pages_to_bytes(MM_COUNTER(mm, RSS_FILE));
	r->bytes[RSS_ANON] = pages_to_bytes(MM_COUNTER(mm, RSS_ANON));
	r->bytes[RSS_SWAP] = pages_to_bytes(MM_COUNTER(mm, RSS_SWAP));
	r->bytes[RSS_SHMEM] = pages_to_bytes(MM_COUNTER(mm, RSS_SHMEM));
}

/*
 * One of the mm counters changed; size is its new value in bytes. Only
 * changes a process makes to its own mm (curr) are attributed.
 */
SEC("tracepoint/kmem/rss_stat")
int on_rss_stat(struct trace_event_raw_rss_stat *ctx)
{
	struct target_info *t;
	struct rss_info *r;
	__u32 member;
	long size;

	if (!ctx->curr)
		return 0;
	t = lookup_target(bpf_get_current_pid_tgid() >> 32);
	if (!t)
		return 0;
	r = bpf_map_lookup_elem(&rss, &t->slot);
	member = ctx->member;
	if (!r || member >= RSS_KINDS)
		return 0;
	size = ctx->size;
	r->bytes[member] = size > 0 ? size : 0;
	return 0;
}

/*
 * A page fault of the current thread starts. A fault the kernel retries
 * (it had to wait for I/O without the mm lock) enters twice: keep the
 * first entry time, so its duration covers the wait.
 */
SEC("fentry/handle_mm_fault")
int BPF_PROG(on_fault_enter, struct vm_area_struct *vma, unsigned long address,
	     unsigned int flags, struct pt_regs *regs)
{
	__u32 tid = (__u32)bpf_get_current_pid_tgid();
	struct thread_state *st;

	st = bpf_map_lookup_elem(&threads, &tid);
	if (st && !st->pf_enter_ns)
		st->pf_enter_ns = bpf_ktime_get_ns();
	return 0;
}

/*
 * Counted like the kernel counts min_flt and maj_flt (mm_account_fault):
 * not while a retry is pending, not for invalid addresses; major if this
 * attempt or the one before it had to do I/O.
 */
SEC("fexit/handle_mm_fault")
int BPF_PROG(on_fault_exit, struct vm_area_struct *vma, unsigned long address,
	     unsigned int flags, struct pt_regs *regs, vm_fault_t ret)
{
	__u32 tid = (__u32)bpf_get_current_pid_tgid();
	struct thread_state *st;
	struct proc_stats *s;
	__u64 start;

	st = bpf_map_lookup_elem(&threads, &tid);
	if (!st || !st->pf_enter_ns)
		return 0;
	if (ret & VM_FAULT_RETRY)
		return 0;
	start = st->pf_enter_ns;
	st->pf_enter_ns = 0;
	if (ret & FAULT_ERRORS)
		return 0;

	s = slot_stats(st->slot);
	if (!s)
		return 0;
	if ((ret & VM_FAULT_MAJOR) || (flags & FAULT_FLAG_TRIED))
		s->major_faults++;
	else
		s->minor_faults++;
	s->fault_hist[lat_bucket(bpf_ktime_get_ns() - start)]++;
	return 0;
}

#endif /* MEM_BPF_H */
