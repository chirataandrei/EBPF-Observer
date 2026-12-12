/*
 * The set of observed processes. User space owns the list; the kernel
 * side only sees the targets map (global tgid -> slot).
 *
 * PIDs on the command line are numbers in the observer's PID namespace,
 * while BPF programs see global IDs. The iter/task program walks every
 * task once and reports both, which is how a PID is translated.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <bpf/bpf.h>

#include "obs.h"
#include "observer.skel.h"

int scan_tasks(struct observer_bpf *skel, struct task_rec **recs, size_t *n)
{
	struct bpf_link *link;
	size_t len = 0, cap = 64 * sizeof(struct task_rec);
	char *buf, *tmp;
	ssize_t r;
	int fd;

	*recs = NULL;
	*n = 0;

	link = bpf_program__attach_iter(skel->progs.dump_tasks, NULL);
	if (!link)
		return -errno;
	fd = bpf_iter_create(bpf_link__fd(link));
	if (fd < 0) {
		r = -errno;
		bpf_link__destroy(link);
		return r;
	}

	buf = malloc(cap);
	if (!buf)
		goto oom;
	/* Records may be split across reads: collect bytes, parse at end. */
	for (;;) {
		if (cap - len < 4096) {
			cap *= 2;
			tmp = realloc(buf, cap);
			if (!tmp)
				goto oom;
			buf = tmp;
		}
		r = read(fd, buf + len, cap - len);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			r = -errno;
			free(buf);
			close(fd);
			bpf_link__destroy(link);
			return r;
		}
		if (r == 0)
			break;
		len += r;
	}
	close(fd);
	bpf_link__destroy(link);

	*recs = (struct task_rec *)buf;
	*n = len / sizeof(struct task_rec);
	return 0;

oom:
	free(buf);
	close(fd);
	bpf_link__destroy(link);
	return -ENOMEM;
}

struct target *target_find(struct targets *ts, __u32 tgid)
{
	int i;

	for (i = 0; i < ts->n; i++)
		if (ts->list[i].tgid == tgid)
			return &ts->list[i];
	return NULL;
}

struct target *target_find_pid(struct targets *ts, pid_t pid)
{
	int i;

	for (i = 0; i < ts->n; i++)
		if (ts->list[i].pid == pid)
			return &ts->list[i];
	return NULL;
}

/* Add a process the targets map already holds to the user-side list. */
struct target *target_track(struct targets *ts, __u32 tgid, pid_t pid,
			    __u32 slot, const char *comm)
{
	struct target *t;

	t = target_find(ts, tgid);
	if (t)
		return t;
	if (ts->n == MAX_TARGETS) {
		pr_warn("too many targets, not reporting PID %d", pid);
		return NULL;
	}

	t = &ts->list[ts->n++];
	memset(t, 0, sizeof(*t));
	t->tgid = tgid;
	t->pid = pid;
	t->slot = slot;
	snprintf(t->comm, sizeof(t->comm), "%s", comm);
	pr_info("observing PID %d (%s), global tgid %u, slot %u", pid, comm,
		tgid, slot);
	return t;
}

/* Register a process in the targets map and in the user-side list. */
struct target *target_add(struct targets *ts, __u32 tgid, pid_t pid,
			  const char *comm, __u32 flags)
{
	struct target_info info = {};
	struct target *t;
	int err;

	t = target_find(ts, tgid);
	if (t)
		return t;

	/* The kernel takes slots from the same counter for new children. */
	info.slot = __atomic_fetch_add(&ts->skel->bss->next_slot, 1,
				       __ATOMIC_SEQ_CST);
	if (info.slot >= MAX_TARGETS) {
		pr_warn("too many targets, not observing PID %d", pid);
		return NULL;
	}
	info.ns_tgid = pid;
	info.flags = flags;
	err = bpf_map__update_elem(ts->skel->maps.targets, &tgid, sizeof(tgid),
				   &info, sizeof(info), BPF_NOEXIST);
	if (err) {
		pr_err("cannot add PID %d to the targets map: %s", pid,
		       strerror(-err));
		return NULL;
	}
	return target_track(ts, tgid, pid, info.slot, comm);
}

/*
 * --tree: add the descendants that already exist. Repeat until nothing
 * changes, so grandchildren are found whatever the order of the records.
 */
static int add_descendants(struct targets *ts, const struct task_rec *recs,
			   size_t n)
{
	bool changed = true;
	int added = 0;
	size_t j;

	while (changed) {
		changed = false;
		for (j = 0; j < n; j++) {
			const struct task_rec *r = &recs[j];

			if (r->tid != r->tgid || !r->ns_tgid ||
			    target_find(ts, r->tgid) ||
			    !target_find(ts, r->ppid))
				continue;
			if (!target_add(ts, r->tgid, r->ns_tgid, r->comm,
					TARGET_TREE))
				return added;
			added++;
			changed = true;
		}
	}
	return added;
}

/*
 * The memory a process already had when we found it: from then on the
 * rss_stat tracepoint reports every change, but only of the counters
 * that do change.
 */
static void set_rss(struct targets *ts, const struct target *t,
		    const struct task_rec *rec)
{
	__u64 page = ts->skel->rodata->page_size;
	struct rss_info rss;
	int k;

	for (k = 0; k < RSS_KINDS; k++)
		rss.bytes[k] =
			rec->rss_pages[k] > 0 ? rec->rss_pages[k] * page : 0;
	bpf_map__update_elem(ts->skel->maps.rss, &t->slot, sizeof(t->slot),
			     &rss, sizeof(rss), BPF_ANY);
}

/*
 * Create the threads map entries of the targets' existing threads. Not
 * strictly needed for syscalls (sys_enter creates missing entries), but
 * a thread that never makes a syscall would otherwise stay unknown.
 *
 * The scheduler state each thread starts with comes from the scan: a
 * thread on a CPU has its slice counted from now, any other one is off
 * the CPU from now (runnable or blocked). Observation starts now, so
 * nothing from before is counted. The CPU time the process used before
 * becomes its base_cpu_ns, which keeps cpu_time_ms cumulative.
 */
static void add_threads(struct targets *ts, const struct task_rec *recs,
			size_t n)
{
	struct thread_state st;
	struct target *t;
	__u64 now = now_ns();
	size_t j;
	int added = 0;

	for (j = 0; j < n; j++) {
		t = target_find(ts, recs[j].tgid);
		if (!t)
			continue;
		t->base_cpu_ns += recs[j].cpu_ns;
		if (recs[j].tid == recs[j].tgid) {
			t->base_cpu_ns += recs[j].dead_cpu_ns;
			set_rss(ts, t, &recs[j]);
		}

		memset(&st, 0, sizeof(st));
		st.tgid = t->tgid;
		st.slot = t->slot;
		if (recs[j].flags & TASK_REC_ON_CPU) {
			st.oncpu_ns = now;
		} else {
			st.offcpu_ns = now;
			if (recs[j].flags & TASK_REC_RUNNABLE)
				st.runnable_ns = now;
		}
		/* NOEXIST: sys_enter may have created it already. */
		if (!bpf_map__update_elem(ts->skel->maps.threads, &recs[j].tid,
					  sizeof(recs[j].tid), &st, sizeof(st),
					  BPF_NOEXIST))
			added++;
	}
	pr_debug("added %d existing threads", added);
}

/*
 * Resolve the command line PIDs and register them. Fails if any of them
 * does not name a process: silently observing nothing helps nobody.
 */
int targets_init(struct targets *ts, struct observer_bpf *skel,
		 const pid_t *pids, int npids, bool tree)
{
	struct task_rec *recs;
	size_t n, j;
	int err, i;

	memset(ts, 0, sizeof(*ts));
	ts->skel = skel;

	err = scan_tasks(skel, &recs, &n);
	if (err) {
		pr_err("task iterator failed: %s", strerror(-err));
		return err;
	}
	pr_debug("task iterator returned %zu tasks", n);

	for (j = 0; j < n; j++)
		if (recs[j].ns_tgid == (__u32)getpid() &&
		    recs[j].tid == recs[j].tgid)
			ts->self_tgid = recs[j].tgid;

	for (i = 0; i < npids; i++) {
		const struct task_rec *leader = NULL;

		/* The group leader is the task whose tid equals its tgid. */
		for (j = 0; j < n; j++) {
			if (recs[j].ns_tgid == (__u32)pids[i] &&
			    recs[j].tid == recs[j].tgid) {
				leader = &recs[j];
				break;
			}
		}
		if (!leader) {
			pr_err("no process with PID %d", pids[i]);
			err = -ESRCH;
			break;
		}
		if (!target_add(ts, leader->tgid, pids[i], leader->comm,
				tree ? TARGET_TREE : 0)) {
			err = -ENOSPC;
			break;
		}
	}

	if (!err && tree)
		pr_debug("added %d existing descendants",
			 add_descendants(ts, recs, n));
	if (!err)
		add_threads(ts, recs, n);
	free(recs);
	return err;
}

/* Sum the per-CPU copies of a target's counters. */
int target_read(struct targets *ts, const struct target *t,
		struct proc_stats *percpu, int ncpus, struct proc_stats *total)
{
	const __u64 *w;
	__u64 *sum = (__u64 *)total;
	size_t i;
	int cpu, err;

	/*
	 * A per-CPU lookup fills one value per possible CPU, so the buffer
	 * holds ncpus entries (each padded to 8 bytes; struct proc_stats is
	 * all __u64, so sizeof() already is).
	 */
	err = bpf_map__lookup_elem(ts->skel->maps.stats, &t->slot,
				   sizeof(t->slot), percpu,
				   ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	memset(total, 0, sizeof(*total));
	for (cpu = 0; cpu < ncpus; cpu++) {
		w = (const __u64 *)&percpu[cpu];
		for (i = 0; i < PROC_STATS_WORDS; i++)
			sum[i] += w[i];
	}
	return 0;
}

static struct proc_stats *slot_totals(struct targets *ts,
				      struct proc_stats *totals, __u32 slot)
{
	int i;

	for (i = 0; i < ts->n; i++)
		if (ts->list[i].slot == slot)
			return &totals[i];
	return NULL;
}

/*
 * The kernel credits a slice or a wait only when it ends. A thread that
 * spins for seconds without being switched out, or sleeps for seconds,
 * would show nothing and then everything at once. Add what is still in
 * progress, from the timestamps in the threads map, to totals (indexed
 * like ts->list). The clock is the same as bpf_ktime_get_ns().
 *
 * now is taken before each lookup: a state seen in the entry was still
 * going on at now, so the kernel will later credit at least as much as
 * is estimated here, and the totals never go backwards.
 */
void targets_add_inflight(struct targets *ts, struct proc_stats *totals)
{
	struct bpf_map *threads = ts->skel->maps.threads;
	struct thread_state st;
	struct proc_stats *s;
	__u32 key, next, *prev = NULL;
	__u64 now, from;

	while (!bpf_map__get_next_key(threads, prev, &next, sizeof(next))) {
		key = next;
		prev = &key;
		now = now_ns();
		if (bpf_map__lookup_elem(threads, &key, sizeof(key), &st,
					 sizeof(st), 0))
			continue;
		s = slot_totals(ts, totals, st.slot);
		if (!s)
			continue;

		if (st.oncpu_ns) {
			if (now > st.oncpu_ns)
				s->cpu_ns += now - st.oncpu_ns;
			continue;
		}
		if (st.runnable_ns && now > st.runnable_ns)
			s->runnable_delay_ns += now - st.runnable_ns;
		if (st.offcpu_ns && now > st.offcpu_ns) {
			s->offcpu_ns += now - st.offcpu_ns;
			if (st.runnable_ns) {
				from = st.runnable_ns > st.offcpu_ns
					       ? st.runnable_ns
					       : st.offcpu_ns;
				if (now > from)
					s->offcpu_runnable_ns += now - from;
			}
		}
	}
}

/* Snapshot of the process's resident memory, for the sample line. */
void target_read_rss(struct targets *ts, struct target *t)
{
	if (bpf_map__lookup_elem(ts->skel->maps.rss, &t->slot, sizeof(t->slot),
				 &t->rss, sizeof(t->rss), 0))
		memset(&t->rss, 0, sizeof(t->rss));
}

/*
 * Forget a process that has exited: drop it from the targets map and
 * remove any threads map entries it left behind (a thread that exited
 * between the task scan and its registration, for example).
 */
void target_remove(struct targets *ts, struct target *t)
{
	struct bpf_map *threads = ts->skel->maps.threads;
	struct thread_state st;
	__u32 key, next, *prev = NULL;
	__u32 stale[64];
	int nstale = 0, i;

	bpf_map__delete_elem(ts->skel->maps.targets, &t->tgid, sizeof(t->tgid),
			     0);

	while (!bpf_map__get_next_key(threads, prev, &next, sizeof(next))) {
		if (!bpf_map__lookup_elem(threads, &next, sizeof(next), &st,
					  sizeof(st), 0) &&
		    st.tgid == t->tgid && nstale < 64)
			stale[nstale++] = next;
		key = next;
		prev = &key;
	}
	for (i = 0; i < nstale; i++)
		bpf_map__delete_elem(threads, &stale[i], sizeof(stale[i]), 0);
	if (nstale)
		pr_debug("removed %d stale thread entries of PID %d", nstale,
			 t->pid);

	syscalls_forget(ts, t);
	fds_forget(ts, t);
	pr_debug("no longer observing PID %d", t->pid);
	*t = ts->list[--ts->n];
}

/*
 * Find the entry the fork program made for a spawned child and track it.
 * Its process_start event is printed later, after the meta line.
 */
static struct target *track_spawned(struct targets *ts, pid_t child,
				    const char *path)
{
	struct bpf_map *map = ts->skel->maps.targets;
	struct target_info info;
	__u32 key, next, *prev = NULL;
	const char *name = strrchr(path, '/');

	name = name ? name + 1 : path;
	while (!bpf_map__get_next_key(map, prev, &next, sizeof(next))) {
		if (!bpf_map__lookup_elem(map, &next, sizeof(next), &info,
					  sizeof(info), 0) &&
		    info.ns_tgid == (__u32)child)
			return target_track(ts, next, child, info.slot, name);
		key = next;
		prev = &key;
	}
	return NULL;
}

/*
 * Run cmd as a new target. The fork program registers the child while
 * fork() is still running in our context (spawn_parent), so the child is
 * observed from its first instruction: nothing it does is missed, unlike
 * attaching to a PID that is already running.
 *
 * Returns the child's PID, or -1.
 */
pid_t target_spawn(struct targets *ts, char **cmd, bool tree, bool hide_stdout)
{
	struct observer_bpf *skel = ts->skel;
	int devnull = -1;
	pid_t child;

	if (!ts->self_tgid) {
		pr_err("cannot find the observer in the task list");
		return -1;
	}
	/* Our JSON is on stdout: keep the command's output out of it. */
	if (hide_stdout) {
		devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (devnull < 0) {
			pr_err("open /dev/null: %s", strerror(errno));
			return -1;
		}
	}

	skel->bss->spawn_flags = tree ? TARGET_TREE : 0;
	__atomic_store_n(&skel->bss->spawn_parent, ts->self_tgid,
			 __ATOMIC_SEQ_CST);
	child = fork();
	if (child == 0) {
		if (devnull >= 0)
			dup2(devnull, STDOUT_FILENO);
		execvp(cmd[0], cmd);
		fprintf(stderr, "observer: cannot run %s: %s\n", cmd[0],
			strerror(errno));
		_exit(127);
	}
	__atomic_store_n(&skel->bss->spawn_parent, 0, __ATOMIC_SEQ_CST);
	if (devnull >= 0)
		close(devnull);
	if (child < 0) {
		pr_err("fork: %s", strerror(errno));
		return -1;
	}

	if (!track_spawned(ts, child, cmd[0])) {
		pr_err("the command (PID %d) was not registered", child);
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		return -1;
	}
	pr_info("started PID %d: %s", child, cmd[0]);
	return child;
}
