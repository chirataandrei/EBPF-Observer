/*
 * Application metrics (--app BINARY): puts uprobes on the marker
 * functions work_publish, work_start and work_finish of the given
 * binaries and reads where each process is in the stream of work.
 */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <bpf/bpf.h>

#include "obs.h"
#include "observer.skel.h"

#define N_MARKERS 3

static struct bpf_link *links[MAX_APPS * N_MARKERS];
static int nlinks;

static const char *machine_name(unsigned int machine)
{
	switch (machine) {
	case OBS_EM_X86_64:
		return "x86_64";
	case OBS_EM_AARCH64:
		return "arm64";
	default:
		return "another architecture";
	}
}

/*
 * A uprobe replaces an instruction of the binary with a breakpoint of
 * the kernel's architecture. In a binary of another architecture, which
 * runs under emulation, that is not a breakpoint but garbage in the
 * middle of the code, and the program crashes: refuse such a binary.
 */
static int check_binary(const char *path, unsigned int kernel_machine)
{
	Elf64_Ehdr eh;
	ssize_t n;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		pr_err("--app %s: %s", path, strerror(errno));
		return -1;
	}
	n = read(fd, &eh, sizeof(eh));
	close(fd);
	if (n != (ssize_t)sizeof(eh) || memcmp(eh.e_ident, ELFMAG, SELFMAG)) {
		pr_err("--app %s: not an ELF file", path);
		return -1;
	}
	if (kernel_machine && eh.e_machine != kernel_machine) {
		pr_err("--app %s: built for %s, but the kernel is %s; a probe "
		       "would crash code that runs under emulation",
		       path, machine_name(eh.e_machine),
		       machine_name(kernel_machine));
		return -1;
	}
	return 0;
}

/* Probe every marker the binary has; returns how many, or -1. */
static int attach_binary(struct observer_bpf *skel, const char *path)
{
	const struct {
		const char *func;
		struct bpf_program *prog;
	} markers[N_MARKERS] = {
		{"work_publish", skel->progs.on_work_publish},
		{"work_start", skel->progs.on_work_start},
		{"work_finish", skel->progs.on_work_finish},
	};
	libbpf_print_fn_t print;
	struct bpf_link *link;
	int i, err, found = 0;

	for (i = 0; i < N_MARKERS; i++) {
		LIBBPF_OPTS(bpf_uprobe_opts, opts,
			    .func_name = markers[i].func);

		/* A marker the binary lacks is not worth a warning. */
		print = libbpf_set_print(NULL);
		/* -1: every process that runs the binary, now or later. */
		link = bpf_program__attach_uprobe_opts(markers[i].prog, -1,
						       path, 0, &opts);
		err = errno;
		libbpf_set_print(print);
		if (!link) {
			if (err == ENOENT) {
				pr_debug("--app %s: no %s", path,
					 markers[i].func);
				continue;
			}
			pr_err("--app %s: cannot probe %s: %s", path,
			       markers[i].func, strerror(err));
			return -1;
		}
		links[nlinks++] = link;
		found++;
	}
	if (!found)
		pr_err("--app %s: none of work_publish, work_start and "
		       "work_finish found (is the binary stripped?)",
		       path);
	else
		pr_info("%d application markers probed in %s", found, path);
	return found ? found : -1;
}

/* Before load: without --app the uprobe programs are not loaded at all. */
void app_prepare(struct observer_bpf *skel, const struct obs_config *cfg)
{
	struct bpf_program *progs[N_MARKERS] = {
		skel->progs.on_work_publish,
		skel->progs.on_work_start,
		skel->progs.on_work_finish,
	};
	int i;

	for (i = 0; i < N_MARKERS; i++) {
		bpf_program__set_autoattach(progs[i], false);
		if (!cfg->napps)
			bpf_program__set_autoload(progs[i], false);
	}
}

int app_attach(struct observer_bpf *skel, const struct obs_config *cfg)
{
	int i;

	for (i = 0; i < cfg->napps; i++) {
		if (check_binary(cfg->apps[i], skel->rodata->kernel_machine) ||
		    attach_binary(skel, cfg->apps[i]) < 0)
			return -1;
	}
	return 0;
}

void app_close(void)
{
	while (nlinks > 0)
		bpf_link__destroy(links[--nlinks]);
}

/*
 * Read each target's position in the stream. The newest published ID is
 * remembered across samples, so a consumer's backlog can still be told
 * after the producer has exited.
 */
void app_sample(struct targets *ts)
{
	struct target *t;
	int i;

	if (!ts->cfg->napps)
		return;
	for (i = 0; i < ts->n; i++) {
		t = &ts->list[i];
		if (bpf_map__lookup_elem(ts->skel->maps.app, &t->slot,
					 sizeof(t->slot), &t->app,
					 sizeof(t->app), 0))
			memset(&t->app, 0, sizeof(t->app));
		if (t->app.published_id > ts->app_published_id)
			ts->app_published_id = t->app.published_id;
	}
}
