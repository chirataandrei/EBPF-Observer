/*
 * Per-syscall table: turns the cumulative per-CPU entries of the
 * sc_stats map into per-interval rows for every target.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <bpf/bpf.h>

#include "obs.h"
#include "observer.skel.h"
#include "syscall_names.h"

#define NR_NAMES (sizeof(syscall_names) / sizeof(syscall_names[0]))

const char *syscall_name(__u32 nr)
{
	static char buf[32];

	if (nr < NR_NAMES && syscall_names[nr])
		return syscall_names[nr];
	snprintf(buf, sizeof(buf), "syscall_%u", nr);
	return buf;
}

/* Number of the syscall called name on the running kernel, or -1. */
int syscall_nr(const char *name)
{
	size_t nr;

	for (nr = 0; nr < NR_NAMES; nr++)
		if (syscall_names[nr] && !strcmp(syscall_names[nr], name))
			return nr;
	return -1;
}

static struct target *slot_target(struct targets *ts, __u32 slot)
{
	int i;

	for (i = 0; i < ts->n; i++)
		if (ts->list[i].slot == slot)
			return &ts->list[i];
	return NULL;
}

static int by_total_desc(const void *a, const void *b)
{
	const struct sc_row *x = a, *y = b;

	if (x->total_ns != y->total_ns)
		return x->total_ns < y->total_ns ? 1 : -1;
	return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

static __u64 delta(__u64 cur, __u64 *prev)
{
	__u64 d = cur >= *prev ? cur - *prev : 0;

	*prev = cur;
	return d;
}

/* Add one map entry (all CPUs) to its target's rows for the interval. */
static int add_entry(struct targets *ts, const struct sc_key *key,
		     const struct sc_stat *percpu, __u64 epoch)
{
	struct sc_stat sum = {};
	struct sc_prev *prev;
	struct sc_row *row;
	struct target *t;
	__u32 i = epoch & 1;
	__u64 max = 0;
	int cpu;

	t = slot_target(ts, key->slot);
	if (!t || key->nr >= MAX_SYSCALL_NR)
		return 0;
	if (!t->sc_prev) {
		t->sc_prev = calloc(MAX_SYSCALL_NR, sizeof(*t->sc_prev));
		t->sc_rows = calloc(MAX_SYSCALL_NR, sizeof(*t->sc_rows));
		if (!t->sc_prev || !t->sc_rows)
			return -ENOMEM;
	}

	for (cpu = 0; cpu < ts->ncpus; cpu++) {
		const struct sc_stat *v = &percpu[cpu];

		sum.count += v->count;
		sum.errors += v->errors;
		sum.total_ns += v->total_ns;
		/* Only the finished interval's slot counts. */
		if (v->max_epoch[i] == epoch && v->max_ns[i] > max)
			max = v->max_ns[i];
	}

	prev = &t->sc_prev[key->nr];
	row = &t->sc_rows[t->n_sc_rows];
	row->nr = key->nr;
	row->count = delta(sum.count, &prev->count);
	row->errors = delta(sum.errors, &prev->errors);
	row->total_ns = delta(sum.total_ns, &prev->total_ns);
	row->max_ns = max;
	if (row->count)
		t->n_sc_rows++;
	return 0;
}

/*
 * Close the interval: advance sc_epoch (new syscalls go to the other max
 * slot), then read every entry. A syscall that completes while the map is
 * being read may land in this interval or the next one, so the rows can
 * differ from syscall_count by a few calls; over a run they add up.
 */
int syscalls_sample(struct targets *ts)
{
	struct bpf_map *map = ts->skel->maps.sc_stats;
	struct sc_key key, next, *prev = NULL;
	struct sc_stat *percpu;
	__u64 epoch;
	int i, err = 0;

	for (i = 0; i < ts->n; i++)
		ts->list[i].n_sc_rows = 0;
	if (!ts->cfg->per_syscall)
		return 0;

	percpu = calloc(ts->ncpus, sizeof(*percpu));
	if (!percpu)
		return -ENOMEM;

	epoch = __atomic_fetch_add(&ts->skel->bss->sc_epoch, 1,
				   __ATOMIC_SEQ_CST);
	while (!bpf_map__get_next_key(map, prev, &next, sizeof(next))) {
		key = next;
		prev = &key;
		if (bpf_map__lookup_elem(map, &key, sizeof(key), percpu,
					 ts->ncpus * sizeof(*percpu), 0))
			continue;
		err = add_entry(ts, &key, percpu, epoch);
		if (err)
			break;
	}
	free(percpu);

	for (i = 0; i < ts->n; i++)
		qsort(ts->list[i].sc_rows, ts->list[i].n_sc_rows,
		      sizeof(struct sc_row), by_total_desc);
	return err;
}

/* Drop the map entries and buffers of a target that is going away. */
void syscalls_forget(struct targets *ts, struct target *t)
{
	struct bpf_map *map = ts->skel->maps.sc_stats;
	struct sc_key key, next, *prev = NULL;
	struct sc_key stale[64];
	int n, i;

	/* Deleting while walking restarts the walk, so collect first. */
	do {
		n = 0;
		prev = NULL;
		while (n < 64 &&
		       !bpf_map__get_next_key(map, prev, &next, sizeof(next))) {
			key = next;
			prev = &key;
			if (key.slot == t->slot)
				stale[n++] = key;
		}
		for (i = 0; i < n; i++)
			bpf_map__delete_elem(map, &stale[i], sizeof(stale[i]),
					     0);
	} while (n == 64);

	free(t->sc_prev);
	free(t->sc_rows);
	free(t->slow);
	t->sc_prev = NULL;
	t->sc_rows = NULL;
	t->slow = NULL;
}
