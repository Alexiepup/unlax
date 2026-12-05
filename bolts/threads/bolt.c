// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * bolt.c - the threads bolt's entry point.
 *
 * The bolt adds thread calls to the "linux" compatibility mode.  It must load
 * after the linux-compat bolt, which declares the mode: the registration fails
 * otherwise, and the bolt does not load.  Each extension replaces the mode's
 * own handler for that call, if it has one.
 */
#include "threads.h"

/* Linux x86_64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define NR_nanosleep           35
#define NR_sched_yield         24
#define NR_getpid              39
#define NR_clone               56
#define NR_exit                60
#define NR_gettid             186
#define NR_futex              202
#define NR_sched_getaffinity  204
#define NR_set_tid_address    218
#define NR_clock_gettime      228
#define NR_exit_group         231
#define NR_set_robust_list    273
#define NR_clone3             435

static const struct {
	long nr;
	ulx_compat_ext_fn fn;
} extensions[] = {
	{ NR_clone,              thr_clone },
	{ NR_clone3,             thr_clone3 },
	{ NR_set_tid_address,    thr_set_tid_address },
	{ NR_gettid,             thr_gettid },
	{ NR_getpid,             thr_getpid },
	{ NR_futex,              thr_futex },
	{ NR_sched_yield,        thr_sched_yield },
	{ NR_sched_getaffinity,  thr_sched_getaffinity },
	{ NR_set_robust_list,    thr_set_robust_list },
	{ NR_nanosleep,          thr_nanosleep },
	{ NR_clock_gettime,      thr_clock_gettime },
	{ NR_exit,               thr_exit },
	{ NR_exit_group,         thr_exit_group },
};

static int threads_init(void)
{
	for (unsigned i = 0; i < sizeof extensions / sizeof extensions[0]; i++) {
		if (ulx_compat_extend(THR_MODE, extensions[i].nr, extensions[i].fn) < 0) {
			kprintf("threads: cannot extend mode '%s' (is linux-compat loaded?)\n",
				THR_MODE);
			return -1;
		}
	}
	kprintf("threads: extended mode '%s' with %u calls\n", THR_MODE,
		(unsigned)(sizeof extensions / sizeof extensions[0]));
	return 0;
}

ULX_MODULE(ULX_BOLT, "threads", threads_init, NULL);
