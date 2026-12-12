/*
 * Individual events from the ring buffer: printed as JSON lines between
 * the samples, in the same output.
 */
#include <errno.h>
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
