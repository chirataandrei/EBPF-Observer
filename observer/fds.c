/*
 * Per-descriptor I/O (--per-fd): turns the cumulative entries of the
 * fd_stats map into per-interval rows for every target.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <bpf/bpf.h>

#include "obs.h"
#include "observer.skel.h"

/* Totals of each map entry at the previous sample. */
static struct fd_row *prevs;
static int nprev, cap_prev;

static struct fd_row *prev_of(const struct fd_key *key)
{
	struct fd_row *p;
	int i;

	for (i = 0; i < nprev; i++)
		if (!memcmp(&prevs[i].key, key, sizeof(*key)))
			return &prevs[i];
	if (nprev == cap_prev) {
		p = realloc(prevs, (cap_prev + 64) * sizeof(*prevs));
		if (!p)
			return NULL;
		prevs = p;
		cap_prev += 64;
	}
	p = &prevs[nprev++];
	memset(p, 0, sizeof(*p));
	p->key = *key;
	return p;
}

static struct target *slot_target(struct targets *ts, __u32 slot)
{
	int i;

	for (i = 0; i < ts->n; i++)
		if (ts->list[i].slot == slot)
			return &ts->list[i];
	return NULL;
}

/*
 * What a counter gained since the previous sample. An entry the kernel
 * evicted and created again restarts from zero: then all of it is new.
 */
static __u64 gained(__u64 cur, __u64 *prev)
{
	__u64 d = cur >= *prev ? cur - *prev : cur;

	*prev = cur;
	return d;
}

static int by_bytes_desc(const void *a, const void *b)
{
	const struct fd_row *x = a, *y = b;
	__u64 bx = x->io.read_bytes + x->io.write_bytes;
	__u64 by = y->io.read_bytes + y->io.write_bytes;

	if (bx != by)
		return bx < by ? 1 : -1;
	return x->key.fd - y->key.fd;
}

int fds_sample(struct targets *ts)
{
	struct bpf_map *map = ts->skel->maps.fd_stats;
	struct fd_key key, next, *prevkey = NULL;
	struct fd_row *prev, *row;
	struct fd_stat cur, d;
	struct target *t;
	int i;

	if (!ts->cfg->per_fd)
		return 0;
	for (i = 0; i < ts->n; i++)
		ts->list[i].n_fd_rows = 0;

	while (!bpf_map__get_next_key(map, prevkey, &next, sizeof(next))) {
		key = next;
		prevkey = &key;
		if (bpf_map__lookup_elem(map, &key, sizeof(key), &cur,
					 sizeof(cur), 0))
			continue;
		t = slot_target(ts, key.slot);
		prev = prev_of(&key);
		if (!t || !prev)
			continue;

		d = cur;
		d.read_bytes = gained(cur.read_bytes, &prev->io.read_bytes);
		d.write_bytes = gained(cur.write_bytes, &prev->io.write_bytes);
		d.read_ops = gained(cur.read_ops, &prev->io.read_ops);
		d.write_ops = gained(cur.write_ops, &prev->io.write_ops);
		if (!d.read_ops && !d.write_ops)
			continue;

		if (t->n_fd_rows == t->cap_fd_rows) {
			row = realloc(t->fd_rows, (t->cap_fd_rows + 16) *
							  sizeof(*t->fd_rows));
			if (!row)
				return -ENOMEM;
			t->fd_rows = row;
			t->cap_fd_rows += 16;
		}
		row = &t->fd_rows[t->n_fd_rows++];
		row->key = key;
		row->io = d;
	}

	for (i = 0; i < ts->n; i++)
		qsort(ts->list[i].fd_rows, ts->list[i].n_fd_rows,
		      sizeof(struct fd_row), by_bytes_desc);
	return 0;
}

/* Drop the map entries and buffers of a target that is going away. */
void fds_forget(struct targets *ts, struct target *t)
{
	struct bpf_map *map = ts->skel->maps.fd_stats;
	struct fd_key key, next, *prevkey = NULL;
	struct fd_key stale[64];
	int n, i;

	/* Deleting while walking restarts the walk, so collect first. */
	do {
		n = 0;
		prevkey = NULL;
		while (n < 64 && !bpf_map__get_next_key(map, prevkey, &next,
							sizeof(next))) {
			key = next;
			prevkey = &key;
			if (key.slot == t->slot)
				stale[n++] = key;
		}
		for (i = 0; i < n; i++)
			bpf_map__delete_elem(map, &stale[i], sizeof(stale[i]),
					     0);
	} while (n == 64);

	for (i = 0; i < nprev;) {
		if (prevs[i].key.slot == t->slot)
			prevs[i] = prevs[--nprev];
		else
			i++;
	}
	free(t->fd_rows);
	t->fd_rows = NULL;
	t->n_fd_rows = t->cap_fd_rows = 0;
}
