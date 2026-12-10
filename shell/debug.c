/*
 * The browser's debugging (debug.h). The crash handler is best effort:
 * once memory is broken, only the backtrace is sure to come out, so it
 * writes that first and asks gdb for the full one (with line numbers,
 * every thread) after.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <execinfo.h>
#else
#include <stdint.h>
#include <dlfcn.h>
#include <unwind.h>
#endif
#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <soie/soie.h>
#include "debug.h"

int debug_level;

#define TRAIL 64
static char trail[TRAIL][200];
static int ntrail;
static double t0;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* the trail */
static char page_url[1024];
static char crash_path[600];
static char gdb[] = "/usr/bin/gdb";
static int have_gdb;

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

void debug(int level, const char *fmt, ...)
{
	char full[8192];
	int n;
	va_list ap;

	n = snprintf(full, sizeof(full), "%8.3f ", now() - t0);
	va_start(ap, fmt);
	vsnprintf(full + n, sizeof(full) - (size_t)n, fmt, ap);
	va_end(ap);
	/* the trail keeps the start, stderr gets it all; from any thread */
	pthread_mutex_lock(&lock);
	snprintf(trail[ntrail++ % TRAIL], sizeof(trail[0]), "%s", full);
	if (level <= debug_level)
		fprintf(stderr, "soie: %s\n", full);
	pthread_mutex_unlock(&lock);
}

void debug_page(const char *url)
{
	snprintf(page_url, sizeof(page_url), "%s", url);
}

void debug_trail(int fd)
{
	int i = ntrail > TRAIL ? ntrail - TRAIL : 0;

	for (; i < ntrail; i++) {
		const char *l = trail[i % TRAIL];

		if (write(fd, l, strlen(l)) < 0 || write(fd, "\n", 1) < 0)
			return;
	}
}

const char *debug_dir(void)
{
	static char dir[512];
	const char *c = getenv("XDG_CACHE_HOME"), *h = getenv("HOME");

	if (*dir)
		return dir;
	if (c && *c) {
		snprintf(dir, sizeof(dir), "%s", c);
	} else if (h && *h) {
		snprintf(dir, sizeof(dir), "%s/.cache", h);
	} else {
		return NULL;
	}
	mkdir(dir, 0700);
	strncat(dir, "/soie", sizeof(dir) - strlen(dir) - 1);
	if (mkdir(dir, 0700) && access(dir, W_OK)) {
		*dir = '\0';
		return NULL;
	}
	return dir;
}

/*
 * Freezes, for bug reports: a line per task of a second or more in
 * busy.log, beside the crash reports, without SOIE_DEBUG too (users
 * say "it freezes", this says where and how long). The address without
 * its query and fragment, where tokens live. Past 64 KB it starts
 * again, the old one kept as busy.log.old.
 */
void debug_busy(double secs, const char *what, const char *url)
{
	char path[600], old[610], date[32];
	const char *dir = secs >= 1 ? debug_dir() : NULL;
	struct stat st;
	time_t now;
	FILE *f;
	size_t n;

	if (!dir)
		return;
	snprintf(path, sizeof(path), "%s/busy.log", dir);
	if (!stat(path, &st) && st.st_size > 65536) {
		snprintf(old, sizeof(old), "%s.old", path);
		rename(path, old);
	}
	if (!(f = fopen(path, "a")))
		return;
	now = time(NULL);
	strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", localtime(&now));
	url = url ? url : "";
	n = strcspn(url, "?#");
	fprintf(f, "%s %5.1f s %s: %.*s\n", date, secs, what, (int)n, url);
	fclose(f);
}

static void put(int fd, const char *s)
{
	if (fd >= 0 && write(fd, s, strlen(s)) < 0)
		return;
}


#if !defined(__GLIBC__)
struct uw_state {
	void **frames;
	int count;
	int max;
};

static _Unwind_Reason_Code uw_cb(struct _Unwind_Context *ctx, void *arg)
{
	struct uw_state *st = arg;
	uintptr_t pc = _Unwind_GetIP(ctx);
	if (pc && st->count < st->max)
		st->frames[st->count++] = (void *)pc;
	return st->count < st->max ? _URC_NO_REASON : _URC_END_OF_STACK;
}

static void write_unwind_bt(int fd)
{
	void *frames[48];
	struct uw_state st = { frames, 0, 48 };
	char line[320];
	int i;

	if (fd < 0)
		return;
	_Unwind_Backtrace(uw_cb, &st);
	for (i = 0; i < st.count; i++) {
		Dl_info info;
		memset(&info, 0, sizeof(info));
		if (dladdr(frames[i], &info) && (info.dli_fname || info.dli_sname)) {
			unsigned long off = info.dli_saddr
				? (unsigned long)((char *)frames[i] - (char *)info.dli_saddr)
				: (unsigned long)((char *)frames[i] - (char *)info.dli_fbase);
			snprintf(line, sizeof(line), "  #%02d %p %s(%s+0x%lx)\n",
				i, frames[i],
				info.dli_fname ? info.dli_fname : "?",
				info.dli_sname ? info.dli_sname : "",
				off);
		} else {
			snprintf(line, sizeof(line), "  #%02d %p\n", i, frames[i]);
		}
		if (write(fd, line, strlen(line)) < 0)
			break;
	}
}
#endif

static void crashed(int sig)
{
#if defined(__GLIBC__)
	void *frames[64];
	int n;
#endif
	char buf[1400];
	int fd, i;
	pid_t pid;

	fd = *crash_path ? open(crash_path, O_WRONLY | O_CREAT | O_TRUNC,
		0600) : -1;
	snprintf(buf, sizeof(buf), "\nsoie %s crashed: signal %d (%s)\n"
		"page: %s\n", soie_version(), sig, sig == SIGSEGV ? "SIGSEGV" :
		sig == SIGBUS ? "SIGBUS" : sig == SIGFPE ? "SIGFPE" :
		sig == SIGILL ? "SIGILL" : sig == SIGABRT ? "SIGABRT" : "?",
		page_url);
	put(2, buf);
	put(fd, buf);
	put(fd, "\nlast events:\n");
	debug_trail(fd);
	put(fd, "\nbacktrace:\n");
#if defined(__GLIBC__)
	n = backtrace(frames, 64);
	if (fd >= 0)
		backtrace_symbols_fd(frames, n, fd);
#else
	if (fd >= 0)
		write_unwind_bt(fd);
#endif
	if (have_gdb && fd >= 0) {
		/* the whole story, from outside: gdb attaches to us */
		put(fd, "\ngdb:\n");
		snprintf(buf, sizeof(buf), "%d", (int)getpid());
		if ((pid = fork()) == 0) {
			dup2(fd, 1);
			dup2(fd, 2);
			execl(gdb, "gdb", "-nx", "-batch", "-p", buf,
				"-ex", "info threads", "-ex", "thread apply all bt",
				(char *)NULL);
			_exit(127);
		}
		if (pid > 0)
			waitpid(pid, &i, 0);
	}
	if (fd >= 0) {
		close(fd);
		snprintf(buf, sizeof(buf), "crash report: %s\n", crash_path);
		put(2, buf);
	} else {
#if defined(__GLIBC__)
		backtrace_symbols_fd(frames, n, 2);
#else
		write_unwind_bt(2);
#endif
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

void debug_init(void)
{
	static const int sigs[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL,
		SIGABRT };
	static char altstack[65536];
	const char *e = getenv("SOIE_DEBUG"), *dir;
	struct sigaction sa;
	stack_t ss;
#if defined(__GLIBC__)
	void *f[2];
#endif
	size_t i;

	t0 = now();
	debug_level = e ? atoi(e) : 0;
	if (e && !debug_level)
		debug_level = 1;
	if ((dir = debug_dir()))
		snprintf(crash_path, sizeof(crash_path), "%s/crash-%d.txt", dir,
			(int)getpid());
	have_gdb = !getenv("SOIE_NO_GDB") && !access(gdb, X_OK);
#if defined(__linux__) && defined(PR_SET_PTRACER)
	/* under Yama, gdb may attach to us */
	prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
#endif
#if defined(__GLIBC__)
	backtrace(f, 2);	/* loads libgcc now, not in the handler */
#endif
	/* a stack of its own: a stack overflow is a crash too */
	ss.ss_sp = altstack;
	ss.ss_size = sizeof(altstack);
	ss.ss_flags = 0;
	sigaltstack(&ss, NULL);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = crashed;
	sa.sa_flags = SA_ONSTACK | SA_RESETHAND;
	sigemptyset(&sa.sa_mask);
	for (i = 0; i < sizeof(sigs) / sizeof(*sigs); i++)
		sigaction(sigs[i], &sa, NULL);
}
