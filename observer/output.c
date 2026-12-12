/*
 * JSON output: one object per line (JSON Lines). A tiny writer keeps track
 * of commas so the callers only name keys and values.
 */
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/utsname.h>

#include "obs.h"

#define JW_MAX_DEPTH 8

static struct {
	FILE *f;
	int depth;
	bool first[JW_MAX_DEPTH];
} jw;

void output_init(FILE *f)
{
	jw.f = f;
}

static void jw_sep(const char *key)
{
	if (!jw.first[jw.depth])
		fputc(',', jw.f);
	jw.first[jw.depth] = false;
	if (key)
		fprintf(jw.f, "\"%s\":", key);
}

static void jw_push(char c)
{
	fputc(c, jw.f);
	if (jw.depth < JW_MAX_DEPTH - 1)
		jw.depth++;
	jw.first[jw.depth] = true;
}

static void jw_pop(char c)
{
	fputc(c, jw.f);
	if (jw.depth > 0)
		jw.depth--;
}

void jw_begin(void)
{
	jw.depth = 0;
	jw.first[0] = true;
	jw_push('{');
}

void jw_end(void)
{
	jw_pop('}');
	fputc('\n', jw.f);
	fflush(jw.f);
}

void jw_obj_begin(const char *key)
{
	jw_sep(key);
	jw_push('{');
}

void jw_obj_end(void)
{
	jw_pop('}');
}

void jw_arr_begin(const char *key)
{
	jw_sep(key);
	jw_push('[');
}

void jw_arr_end(void)
{
	jw_pop(']');
}

void jw_u64(const char *key, unsigned long long v)
{
	jw_sep(key);
	fprintf(jw.f, "%llu", v);
}

void jw_i64(const char *key, long long v)
{
	jw_sep(key);
	fprintf(jw.f, "%lld", v);
}

void jw_dbl(const char *key, double v, int decimals)
{
	jw_sep(key);
	fprintf(jw.f, "%.*f", decimals, v);
}

void jw_str(const char *key, const char *v)
{
	const unsigned char *p;

	jw_sep(key);
	fputc('"', jw.f);
	for (p = (const unsigned char *)v; *p; p++) {
		if (*p == '"' || *p == '\\')
			fprintf(jw.f, "\\%c", *p);
		else if (*p < 0x20 || *p >= 0x7f)
			fprintf(jw.f, "\\u%04x", *p);
		else
			fputc(*p, jw.f);
	}
	fputc('"', jw.f);
}

void jw_u64_array(const char *key, const __u64 *v, int n)
{
	int i;

	jw_arr_begin(key);
	for (i = 0; i < n; i++)
		jw_u64(NULL, v[i]);
	jw_arr_end();
}

/*
 * A user stack: {"build_id","offset"} per frame where the kernel could
 * read the object's build ID (scripts/symbolize.py turns them into
 * function names), {"ip"} otherwise.
 */
void jw_stack(const char *key, const struct obs_frame *f, int n)
{
	char hex[2 * sizeof(f->build_id) + 1], addr[24];
	size_t b;
	int i;

	jw_arr_begin(key);
	for (i = 0; i < n; i++, f++) {
		if (f->status == OBS_FRAME_EMPTY)
			continue;
		jw_obj_begin(NULL);
		snprintf(addr, sizeof(addr), "0x%llx",
			 (unsigned long long)f->offset);
		if (f->status == OBS_FRAME_BUILD_ID) {
			for (b = 0; b < sizeof(f->build_id); b++)
				snprintf(hex + 2 * b, 3, "%02x",
					 f->build_id[b]);
			jw_str("build_id", hex);
			jw_str("offset", addr);
		} else {
			jw_str("ip", addr);
		}
		jw_obj_end();
	}
	jw_arr_end();
}

/* Every line starts the same way: wall-clock seconds, then its kind. */
void jw_begin_event(const char *event)
{
	jw_begin();
	jw_i64("timestamp", (long long)time(NULL));
	jw_str("event", event);
}

static double ns_to_ms(__u64 ns)
{
	return ns / 1e6;
}

void print_meta(const struct obs_config *cfg, const struct targets *ts)
{
	static const __u64 syscall_bounds[] = {10, 100, 1000, 10000};
	__u64 lat_bounds[LAT_BUCKETS - 1];
	struct utsname u;
	__u64 b = 1;
	int i;

	for (i = 0; i < LAT_BUCKETS - 1; i++, b *= 10)
		lat_bounds[i] = b;
	if (uname(&u))
		memset(&u, 0, sizeof(u));

	jw_begin_event("meta");
	jw_u64("schema_version", SCHEMA_VERSION);
	jw_u64("interval_ms", cfg->interval_ms);
	jw_str("arch", u.machine);
	jw_str("kernel", u.release);
	/* Upper bounds of every bucket but the last, which is open. */
	jw_u64_array("syscall_histogram_bounds_us", syscall_bounds,
		     SYSCALL_HIST_BUCKETS - 1);
	jw_u64_array("latency_histogram_bounds_us", lat_bounds,
		     LAT_BUCKETS - 1);
	jw_u64("per_syscall", cfg->per_syscall);
	jw_u64("per_fd", cfg->per_fd);
	jw_u64("top_slow_syscalls", cfg->top);
	jw_u64("slow_syscall_threshold_us", cfg->top ? cfg->slow_us : 0);
	jw_u64("alert_threshold_us", cfg->alert_us);
	jw_u64("stacks", cfg->stacks);
	jw_u64("scheduler", !cfg->no_sched);
	jw_u64("self_stats", cfg->self_stats);
	jw_u64("page_faults", !cfg->no_faults);
	jw_arr_begin("app");
	for (i = 0; i < cfg->napps; i++)
		jw_str(NULL, cfg->apps[i]);
	jw_arr_end();
	jw_arr_begin("targets");
	for (i = 0; i < ts->n; i++) {
		jw_obj_begin(NULL);
		jw_i64("pid", ts->list[i].pid);
		jw_str("comm", ts->list[i].comm);
		jw_obj_end();
	}
	jw_arr_end();
	jw_end();
}

static void print_syscalls(const struct target *t, unsigned int k)
{
	const struct sc_row *r;
	int i;

	jw_arr_begin("syscalls");
	for (i = 0; i < t->n_sc_rows && i < (int)k; i++) {
		r = &t->sc_rows[i];
		jw_obj_begin(NULL);
		jw_str("name", syscall_name(r->nr));
		jw_u64("nr", r->nr);
		jw_u64("count", r->count);
		jw_u64("errors", r->errors);
		jw_dbl("total_us", r->total_ns / 1e3, 1);
		jw_dbl("avg_us", r->total_ns / 1e3 / r->count, 2);
		jw_dbl("max_us", r->max_ns / 1e3, 1);
		jw_obj_end();
	}
	jw_arr_end();
}

static void print_slowest(const struct target *t, bool sched)
{
	const struct slow_rec *r;
	int i;

	jw_arr_begin("slowest_syscalls");
	for (i = 0; i < t->n_slow; i++) {
		r = &t->slow[i];
		jw_obj_begin(NULL);
		jw_str("name", syscall_name(r->nr));
		jw_i64("tid", r->tid);
		jw_i64("ret", r->ret);
		jw_dbl("duration_us", r->duration_ns / 1e3, 1);
		if (sched) {
			jw_dbl("blocked_us", r->blocked_ns / 1e3, 1);
			jw_dbl("runnable_us", r->runnable_ns / 1e3, 1);
			jw_u64("switches", r->switches);
		}
		if (r->nframes >= 0)
			jw_stack("stack", r->frames, r->nframes);
		jw_obj_end();
	}
	jw_arr_end();
}

/* The scheduler keys of a sample line (absent with --no-sched). */
static void print_sched(const struct target *t, __u64 elapsed_ns,
			const struct proc_stats *s)
{
	/* cpu_time_ms is cumulative: t->prev holds the running totals. */
	jw_dbl("cpu_time_ms", ns_to_ms(t->base_cpu_ns + t->prev.cpu_ns), 3);
	jw_dbl("cpu_percent", elapsed_ns ? 100.0 * s->cpu_ns / elapsed_ns : 0.0,
	       1);
	jw_u64("context_switches",
	       s->voluntary_switches + s->involuntary_switches);
	jw_u64("voluntary_context_switches", s->voluntary_switches);
	jw_u64("involuntary_context_switches", s->involuntary_switches);
	jw_u64("cpu_migrations", s->cpu_migrations);
	jw_dbl("runnable_delay_ms", ns_to_ms(s->runnable_delay_ns), 3);
	jw_u64_array("runnable_delay_histogram_us", s->runnable_hist,
		     LAT_BUCKETS);
	jw_dbl("off_cpu_time_ms", ns_to_ms(s->offcpu_ns), 3);
	/* Clamped: the two parts are estimated a few ns apart. */
	jw_dbl("off_cpu_blocked_ms",
	       s->offcpu_ns > s->offcpu_runnable_ns
		       ? ns_to_ms(s->offcpu_ns - s->offcpu_runnable_ns)
		       : 0.0,
	       3);
	jw_dbl("off_cpu_runnable_ms", ns_to_ms(s->offcpu_runnable_ns), 3);
	jw_u64_array("off_cpu_histogram_us", s->offcpu_hist, LAT_BUCKETS);
}

/* Memory: page faults of the interval and resident memory right now. */
static void print_mem(const struct targets *ts, const struct target *t,
		      const struct proc_stats *s)
{
	const __u64 *rss = t->rss.bytes;

	if (!ts->cfg->no_faults) {
		jw_u64("page_faults", s->minor_faults + s->major_faults);
		jw_u64("minor_page_faults", s->minor_faults);
		jw_u64("major_page_faults", s->major_faults);
		jw_u64_array("page_fault_duration_histogram_us", s->fault_hist,
			     LAT_BUCKETS);
	}
	jw_u64("rss_bytes", rss[RSS_FILE] + rss[RSS_ANON] + rss[RSS_SHMEM]);
	jw_u64("rss_anon_bytes", rss[RSS_ANON]);
	jw_u64("rss_file_bytes", rss[RSS_FILE]);
	jw_u64("rss_shmem_bytes", rss[RSS_SHMEM]);
}

static const char *fd_type(__u32 mode)
{
	switch (mode & S_IFMT) {
	case S_IFREG:
		return "file";
	case S_IFSOCK:
		return "socket";
	case S_IFIFO:
		return "pipe";
	case S_IFCHR:
		return "char";
	case S_IFBLK:
		return "block";
	case S_IFDIR:
		return "dir";
	default:
		return "other";
	}
}

/* The descriptors that carried the interval's I/O, most bytes first. */
static void print_fds(const struct target *t, unsigned int k)
{
	const struct fd_row *r;
	int i;

	jw_arr_begin("io");
	for (i = 0; i < t->n_fd_rows && i < (int)k; i++) {
		r = &t->fd_rows[i];
		jw_obj_begin(NULL);
		jw_i64("fd", r->key.fd);
		jw_str("type", fd_type(r->io.mode));
		jw_u64("ino", r->key.ino);
		if (r->io.name[0])
			jw_str("name", r->io.name);
		jw_u64("read_bytes", r->io.read_bytes);
		jw_u64("read_operations", r->io.read_ops);
		jw_u64("write_bytes", r->io.write_bytes);
		jw_u64("write_operations", r->io.write_ops);
		jw_obj_end();
	}
	jw_arr_end();
}

/* I/O of the interval: syscall level, then block device level. */
static void print_io(const struct proc_stats *s)
{
	jw_u64("read_bytes", s->read_bytes);
	jw_u64("write_bytes", s->write_bytes);
	jw_u64("read_operations", s->read_ops);
	jw_u64("write_operations", s->write_ops);
	jw_u64("io_errors", s->io_errors);
	jw_u64_array("io_duration_histogram_us", s->io_hist, LAT_BUCKETS);
	jw_u64("block_io_requests", s->block_requests);
	jw_u64_array("block_io_latency_histogram_us", s->block_hist,
		     LAT_BUCKETS);
}

/*
 * Application markers of the interval (--app). The averages complete
 * the histograms, whose buckets are a decade wide. queue_depth is the
 * consumer's backlog right now, in work IDs: how far the last message it
 * started is behind the newest one published. It needs the producer to
 * be observed too, and is left out until both sides have been seen.
 */
static void print_app(const struct targets *ts, const struct target *t,
		      const struct proc_stats *s)
{
	__u64 timed = 0, worked = 0;
	int b;

	for (b = 0; b < LAT_BUCKETS; b++) {
		timed += s->app_latency_hist[b];
		worked += s->app_work_hist[b];
	}
	jw_u64("messages_published", s->app_published);
	jw_u64("messages_started", s->app_started);
	jw_u64("messages_finished", s->app_finished);
	jw_dbl("message_latency_avg_us",
	       timed ? s->app_latency_ns / 1e3 / timed : 0.0, 1);
	jw_u64_array("message_latency_histogram_us", s->app_latency_hist,
		     LAT_BUCKETS);
	jw_dbl("processing_time_avg_us",
	       worked ? s->app_work_ns / 1e3 / worked : 0.0, 1);
	jw_u64_array("processing_time_histogram_us", s->app_work_hist,
		     LAT_BUCKETS);
	if (ts->app_published_id && t->app.started_id)
		jw_u64("queue_depth",
		       ts->app_published_id > t->app.started_id
			       ? ts->app_published_id - t->app.started_id
			       : 0);
}

void print_sample(const struct targets *ts, const struct target *t,
		  __u64 elapsed_ns, const struct proc_stats *s)
{
	unsigned long long calls = 0;
	int b;

	/* syscall_count is the histogram total, so the two always agree. */
	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		calls += s->syscall_hist[b];

	jw_begin_event("sample");
	jw_i64("pid", t->pid);
	jw_str("comm", t->comm);
	jw_u64("interval_ms", (elapsed_ns + 500000) / 1000000);
	jw_u64("syscall_count", calls);
	jw_u64("syscall_errors", s->syscall_errors);
	jw_u64("unmatched_exits", s->unmatched_exits);
	jw_u64("start_failures", s->start_failures);
	jw_u64_array("syscall_duration_histogram", s->syscall_hist,
		     SYSCALL_HIST_BUCKETS);

	if (!ts->cfg->no_sched)
		print_sched(t, elapsed_ns, s);
	print_mem(ts, t, s);
	print_io(s);
	if (ts->cfg->per_fd)
		print_fds(t, ts->cfg->per_fd);
	if (ts->cfg->napps)
		print_app(ts, t, s);

	if (ts->cfg->per_syscall)
		print_syscalls(t, ts->cfg->per_syscall);
	if (ts->cfg->top)
		print_slowest(t, !ts->cfg->no_sched);

	jw_u64("dropped_events", s->dropped_events);
	jw_end();
}
