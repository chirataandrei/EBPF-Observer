/*
 * Individual events from the ring buffer: printed as JSON lines between
 * the samples, in the same output.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "obs.h"

static void begin_task_event(const char *name, const struct event *e)
{
	jw_begin_event(name);
	jw_u64("ktime_ns", e->ts_ns);
	jw_i64("pid", e->ns_tgid);
	jw_i64("tid", e->ns_tid);
	jw_str("comm", e->comm);
	jw_u64("cpu", e->cpu);
}

/* Frames recorded with a slow syscall, or -1 if none were asked for. */
static int stack_frames(const struct event *e, size_t size)
{
	const struct stack_event *se = (const void *)e;

	if (size < sizeof(*se))
		return -1;
	if (se->stack_bytes <= 0)
		return 0;
	return se->stack_bytes / sizeof(struct obs_frame);
}

/* Keep the cfg->top slowest syscalls of the interval, slowest first. */
static void keep_slow(struct targets *ts, struct target *t,
		      const struct event *e, int nframes)
{
	const struct stack_event *se = (const void *)e;
	unsigned int top = ts->cfg->top;
	struct slow_rec *r;
	int i;

	if (!t->slow) {
		t->slow = calloc(top, sizeof(*t->slow));
		if (!t->slow)
			return;
	}
	if (t->n_slow == (int)top) {
		if (e->slow.duration_ns <= t->slow[top - 1].duration_ns)
			return;
		t->n_slow--;
	}
	for (i = t->n_slow;
	     i > 0 && t->slow[i - 1].duration_ns < e->slow.duration_ns; i--)
		t->slow[i] = t->slow[i - 1];
	t->n_slow++;

	r = &t->slow[i];
	r->tid = e->ns_tid;
	r->nr = e->slow.nr;
	r->ret = e->slow.ret;
	r->duration_ns = e->slow.duration_ns;
	r->blocked_ns = e->slow.blocked_ns;
	r->runnable_ns = e->slow.runnable_ns;
	r->switches = e->slow.switches;
	r->nframes = nframes;
	if (nframes > 0)
		memcpy(r->frames, se->frames, nframes * sizeof(r->frames[0]));
}

/*
 * A syscall above the event threshold: goes into the slowest_syscalls
 * list if it passes that list's threshold, and becomes a latency_alert
 * line (and a warning in the log) if it passes the alert threshold.
 */
static void slow_syscall(struct targets *ts, const struct event *e, size_t size)
{
	const struct stack_event *se = (const void *)e;
	__u64 alert_ns = ts->cfg->alert_us * 1000ULL;
	int nframes = stack_frames(e, size);
	struct target *t;

	t = target_find(ts, e->tgid);
	if (t && ts->slow_ns && ts->cfg->top &&
	    e->slow.duration_ns >= ts->slow_ns)
		keep_slow(ts, t, e, nframes);

	if (!alert_ns || e->slow.duration_ns < alert_ns)
		return;
	begin_task_event("latency_alert", e);
	jw_str("syscall", syscall_name(e->slow.nr));
	jw_u64("nr", e->slow.nr);
	jw_i64("ret", e->slow.ret);
	jw_dbl("duration_us", e->slow.duration_ns / 1e3, 1);
	if (!ts->cfg->no_sched) {
		jw_dbl("blocked_us", e->slow.blocked_ns / 1e3, 1);
		jw_dbl("runnable_us", e->slow.runnable_ns / 1e3, 1);
		jw_u64("switches", e->slow.switches);
	}
	if (nframes >= 0)
		jw_stack("stack", se->frames, nframes);
	jw_end();
	if (ts->cfg->no_sched) {
		pr_warn("PID %d TID %d (%s): %s took %.3f ms", e->ns_tgid,
			e->ns_tid, e->comm, syscall_name(e->slow.nr),
			e->slow.duration_ns / 1e6);
		return;
	}
	pr_warn("PID %d TID %d (%s): %s took %.3f ms (blocked %.3f ms, "
		"runnable %.3f ms, %u switches)",
		e->ns_tgid, e->ns_tid, e->comm, syscall_name(e->slow.nr),
		e->slow.duration_ns / 1e6, e->slow.blocked_ns / 1e6,
		e->slow.runnable_ns / 1e6, e->slow.switches);
}

static int handle_event(void *ctx, void *data, size_t size)
{
	struct targets *ts = ctx;
	const struct event *e = data;
	struct target *t;

	if (size < sizeof(*e))
		return 0;

	switch (e->type) {
	case EV_THREAD_START:
		begin_task_event("thread_start", e);
		jw_i64("parent_tid", e->start.parent_ns_tid);
		jw_end();
		break;
	case EV_THREAD_EXIT:
		begin_task_event("thread_exit", e);
		jw_dbl("lifetime_ms", e->exit.lifetime_ns / 1e6, 3);
		jw_end();
		break;
	case EV_PROCESS_START:
		begin_task_event("process_start", e);
		jw_i64("parent_pid", e->fork.parent_ns_tgid);
		jw_end();
		target_track(ts, e->tgid, e->ns_tgid, e->fork.slot, e->comm);
		break;
	case EV_PROCESS_EXIT:
		begin_task_event("process_exit", e);
		jw_end();
		t = target_find(ts, e->tgid);
		if (t) {
			/* Reported once more at the next sample, then dropped. */
			t->exited = true;
			pr_info("PID %d (%s) exited", t->pid, t->comm);
		}
		break;
	case EV_PROCESS_EXEC:
		begin_task_event("process_exec", e);
		jw_end();
		t = target_find(ts, e->tgid);
		if (t)
			snprintf(t->comm, sizeof(t->comm), "%s", e->comm);
		break;
	case EV_SLOW_SYSCALL:
		slow_syscall(ts, e, size);
		break;
	default:
		pr_warn("unknown event type %u", e->type);
		break;
	}
	return 0;
}

struct ring_buffer *events_open(struct targets *ts, int map_fd)
{
	struct ring_buffer *rb;

	rb = ring_buffer__new(map_fd, handle_event, ts, NULL);
	if (!rb)
		pr_err("cannot open the events ring buffer: %s",
		       strerror(errno));
	return rb;
}
