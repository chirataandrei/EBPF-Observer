/*
 * Observer diagnostics. Stdout carries only JSON; everything else goes
 * through here, either to stderr or to the file given with --log-file.
 */
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "obs.h"

static int log_level = L_INFO;
static FILE *log_file;

static const char *const level_names[] = {
	[L_ERR] = "ERROR",   [L_WARN] = "WARN",	  [L_INFO] = "INFO",
	[L_DEBUG] = "DEBUG", [L_TRACE] = "TRACE",
};

static void log_vprintf(int level, const char *fmt, va_list ap)
{
	FILE *f = log_file ? log_file : stderr;
	struct timespec ts;
	struct tm tm;
	va_list ap2;

	clock_gettime(CLOCK_REALTIME, &ts);
	localtime_r(&ts.tv_sec, &tm);

	va_copy(ap2, ap);
	fprintf(f, "%02d:%02d:%02d.%03ld %-5s ", tm.tm_hour, tm.tm_min,
		tm.tm_sec, ts.tv_nsec / 1000000, level_names[level]);
	vfprintf(f, fmt, ap);
	fputc('\n', f);
	fflush(f);

	/* Errors still reach the terminal when a log file is in use. */
	if (log_file && level == L_ERR) {
		fprintf(stderr, "observer: ");
		vfprintf(stderr, fmt, ap2);
		fputc('\n', stderr);
	}
	va_end(ap2);
}

void log_msg(int level, const char *fmt, ...)
{
	va_list ap;

	if (level > log_level)
		return;
	va_start(ap, fmt);
	log_vprintf(level, fmt, ap);
	va_end(ap);
}

/* libbpf messages: warnings always, debug output only at -vv. */
static int libbpf_print(enum libbpf_print_level level, const char *fmt,
			va_list ap)
{
	int ours;
	char buf[1024];
	size_t len;

	switch (level) {
	case LIBBPF_WARN:
		ours = L_WARN;
		break;
	case LIBBPF_INFO:
		ours = L_DEBUG;
		break;
	default:
		if (log_level < L_TRACE)
			return 0;
		ours = L_DEBUG;
		break;
	}
	if (ours > log_level)
		return 0;

	/* libbpf lines carry their own '\n'. */
	vsnprintf(buf, sizeof(buf), fmt, ap);
	len = strlen(buf);
	if (len && buf[len - 1] == '\n')
		buf[len - 1] = '\0';
	log_msg(ours, "%s", buf);
	return 0;
}

int log_init(int level, const char *path)
{
	log_level = level;
	if (path) {
		log_file = fopen(path, "a");
		if (!log_file) {
			fprintf(stderr,
				"observer: cannot open log file %s: %s\n", path,
				strerror(errno));
			return -1;
		}
	}
	libbpf_set_print(libbpf_print);
	return 0;
}

void log_close(void)
{
	if (log_file)
		fclose(log_file);
	log_file = NULL;
}
