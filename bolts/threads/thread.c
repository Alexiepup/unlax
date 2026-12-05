// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * thread.c - making, identifying and ending threads.
 *
 * A thread is a kernel process that shares its creator's address space
 * (ulx_proc_clone).  The calls here are the ones that make it and the ones
 * that end it.  Whatever must be the same for every thread of one process
 * is in the group block (thr_group), which every thread reaches through its
 * copied state.  What belongs to one thread alone is its clear-on-exit
 * address, kept in tids[] and indexed by pid.
 */
#include "threads.h"

#define CLONE_VM             0x00000100UL
#define CLONE_THREAD         0x00010000UL
#define CLONE_PIDFD          0x00001000UL
#define CLONE_SETTLS         0x00080000UL
#define CLONE_PARENT_SETTID  0x00100000UL
#define CLONE_CHILD_CLEARTID 0x00200000UL
#define CLONE_CHILD_SETTID   0x01000000UL
#define THREAD_FLAGS         (CLONE_VM | CLONE_THREAD)

#define MAX_TIDS 33                 /* pids run from 1 to MAX_PROCS (32) */

struct thr_tid {
	struct thr_group *group;        /* the process this entry belongs to */
	uint64_t clear_tid;             /* 0 if none: cleared on exit */
};
static struct thr_tid tids[MAX_TIDS];

struct thr_group *thr_group(void)
{
	uint64_t *st = ulx_proc_state();

	if (!st[ST_GROUP]) {
		struct thr_group *g = ulx_alloc_pages(1);

		if (!g)
			return NULL;
		g->tgid = ulx_current_pid();
		st[ST_GROUP] = (uint64_t)(uintptr_t)g;
	}
	return (struct thr_group *)(uintptr_t)st[ST_GROUP];
}

static struct thr_tid *my_tid(void)
{
	int pid = ulx_current_pid();

	return (pid >= 1 && pid < MAX_TIDS) ? &tids[pid] : NULL;
}

/* The address a thread registered is cleared when it exits, and waiters on
 * it woken, so a joiner can see the thread is gone.  The group check keeps
 * a dead process's entry from touching a new process that reuses its pid. */
static void clear_child_tid(void)
{
	struct thr_tid *t = my_tid();
	struct thr_group *g = thr_group();
	uint32_t zero = 0;
	uint64_t addr;

	if (!t || !g || t->group != g || !t->clear_tid)
		return;
	addr = t->clear_tid;
	t->clear_tid = 0;
	if (ulx_user_copy_out(addr, &zero, sizeof zero) == 0)
		ulx_proc_wake(addr, 0x7fffffff);
}

/* Can a word the kernel will write later be written now?  Checking first
 * means a clone does not fail halfway through. */
static int writable(uint64_t uaddr)
{
	uint32_t word;

	if (ulx_user_copy_in(&word, uaddr, sizeof word) < 0)
		return 0;
	return ulx_user_copy_out(uaddr, &word, sizeof word) == 0;
}

static long clone_thread(uint64_t flags, uint64_t child_sp, uint64_t ptid,
			 uint64_t ctid, uint64_t tls)
{
	struct thr_group *g = thr_group();
	struct thr_tid *t;
	uint32_t pid32;
	int pid;

	if (!g)
		return -THR_ENOMEM;
	/* Only thread creation.  Fork-style clones are not supported. */
	if ((flags & THREAD_FLAGS) != THREAD_FLAGS || (flags & CLONE_PIDFD))
		return -THR_ENOSYS;
	if (!child_sp)
		return -THR_EINVAL;
	if ((flags & CLONE_PARENT_SETTID) && !writable(ptid))
		return -THR_EFAULT;
	if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) && !writable(ctid))
		return -THR_EFAULT;

	pid = ulx_proc_clone(child_sp,
			     (flags & CLONE_SETTLS) ? tls : ulx_proc_fs_base());
	if (pid < 0)
		return -THR_ENOMEM;
	pid32 = (uint32_t)pid;

	if (flags & CLONE_PARENT_SETTID)
		ulx_user_copy_out(ptid, &pid32, sizeof pid32);
	if (flags & CLONE_CHILD_SETTID)
		ulx_user_copy_out(ctid, &pid32, sizeof pid32);
	if (pid < MAX_TIDS) {
		t = &tids[pid];
		t->group = g;
		t->clear_tid = (flags & CLONE_CHILD_CLEARTID) ? ctid : 0;
	}
	return pid;
}

/* clone(flags, stack, ptid, ctid, tls) */
THR_CALL(thr_clone)
{
	if (!a1)
		return -THR_EINVAL;
	return clone_thread((uint64_t)a0, (uint64_t)a1, (uint64_t)a2,
			    (uint64_t)a3, (uint64_t)a4);
}

/* clone3(struct clone_args *, size).  The first eight words of the struct
 * are flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size
 * and tls. */
THR_CALL(thr_clone3)
{
	uint64_t w[8];

	if (a1 < (long)sizeof w)
		return -THR_EINVAL;
	if (ulx_user_copy_in(w, (uint64_t)a0, sizeof w) < 0)
		return -THR_EFAULT;
	if (!w[5])
		return -THR_EINVAL;
	return clone_thread(w[0], w[5] + w[6], w[3], w[2], w[7]);
}

/* set_tid_address: the address cleared when this thread exits */
THR_CALL(thr_set_tid_address)
{
	struct thr_tid *t = my_tid();

	if (t) {
		t->group = thr_group();
		t->clear_tid = (uint64_t)a0;
	}
	return ulx_current_pid();
}

THR_CALL(thr_gettid)
{
	return ulx_current_pid();
}

/* getpid: every thread of a process reports the process's pid */
THR_CALL(thr_getpid)
{
	struct thr_group *g = thr_group();

	return g ? g->tgid : -THR_ENOMEM;
}

/* exit: this thread ends.  The process ends with its last thread. */
THR_CALL(thr_exit)
{
	clear_child_tid();
	ulx_proc_exit((int)a0);
}

/* exit_group: every thread of the process ends */
THR_CALL(thr_exit_group)
{
	ulx_proc_end_sharers((int)a0);
	clear_child_tid();
	ulx_proc_exit((int)a0);
}

/* Robust futexes are accepted and never used: a thread that dies holding a
 * lock does not release it. */
THR_CALL(thr_set_robust_list)
{
	return 0;
}

THR_CALL(thr_sched_yield)
{
	ulx_proc_yield();
	return 0;
}

/* One CPU: the mask has bit 0 set. */
THR_CALL(thr_sched_getaffinity)
{
	uint64_t mask = 1;

	if (a1 < (long)sizeof mask)
		return -THR_EINVAL;
	if (ulx_user_copy_out((uint64_t)a2, &mask, sizeof mask) < 0)
		return -THR_EFAULT;
	return (long)sizeof mask;
}
