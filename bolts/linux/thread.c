// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * thread.c - threads, futexes, sleeping and the clock they use.
 *
 * A Linux thread is a kernel process that shares its creator's address
 * space (ulx_proc_clone).  Whatever must be the same for every thread of one
 * process - memory and open files - lives in the block lx_mm() returns, which
 * every thread reaches through its copied state.  What belongs to one thread
 * alone - the address the kernel clears when the thread exits - is kept in
 * tids[], indexed by pid.
 *
 * A futex is a wait on (address space, address), done by the kernel's keyed
 * wait (ulx_proc_wait) and woken by ulx_proc_wake.  Timeouts are counted in
 * timer ticks, so they are accurate to 10 milliseconds.  The clock is the
 * tick count since boot: CLOCK_REALTIME and CLOCK_MONOTONIC both read it.
 */
#include "linux.h"

#define CLONE_VM             0x00000100UL
#define CLONE_THREAD         0x00010000UL
#define CLONE_PIDFD          0x00001000UL
#define CLONE_SETTLS         0x00080000UL
#define CLONE_PARENT_SETTID  0x00100000UL
#define CLONE_CHILD_CLEARTID 0x00200000UL
#define CLONE_CHILD_SETTID   0x01000000UL
#define THREAD_FLAGS         (CLONE_VM | CLONE_THREAD)

#define FUTEX_WAIT           0
#define FUTEX_WAKE           1
#define FUTEX_WAIT_BITSET    9
#define FUTEX_WAKE_BITSET    10
#define FUTEX_PRIVATE        128
#define FUTEX_CLOCK_REALTIME 256

#define NS_PER_SEC   1000000000ULL
#define NS_PER_TICK  10000000ULL     /* 100 Hz */
#define MAX_SECS     (1ULL << 30)    /* longer waits are clamped to this */
#define INT_MAX_LX   0x7fffffffL

/* A wait that nothing wakes: the key is odd, and futex words are 4-aligned. */
#define SLEEP_KEY    1ULL

#define MAX_TIDS     33              /* pids run from 1 to MAX_PROCS (32) */

struct lx_tid {
	struct lx_mm *mm;               /* the process this entry belongs to */
	uint64_t clear_tid;             /* 0 if none: cleared on exit */
};
static struct lx_tid tids[MAX_TIDS];

static struct lx_tid *my_tid(void)
{
	int pid = ulx_current_pid();

	return (pid >= 1 && pid < MAX_TIDS) ? &tids[pid] : NULL;
}

/* The address a thread has registered is cleared, and waiters on it woken,
 * when the thread exits.  The mm check keeps a dead process's entry from
 * touching the memory of a new process that reuses its pid. */
static void clear_child_tid(void)
{
	struct lx_tid *t = my_tid();
	struct lx_mm *mm = lx_mm();
	uint32_t zero = 0;
	uint64_t addr;

	if (!t || !mm || t->mm != mm || !t->clear_tid)
		return;
	addr = t->clear_tid;
	t->clear_tid = 0;
	if (ulx_user_copy_out(addr, &zero, sizeof zero) == 0)
		ulx_proc_wake(addr, (int)INT_MAX_LX);
}

/* Check that a word the kernel will write later can be written now, so a
 * clone does not fail halfway through. */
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
	struct lx_mm *mm = lx_mm();
	struct lx_tid *t;
	uint32_t pid32;
	int pid;

	if (!mm)
		return -LX_ENOMEM;
	/* Only thread creation.  Fork-style clones are not supported. */
	if ((flags & THREAD_FLAGS) != THREAD_FLAGS || (flags & CLONE_PIDFD))
		return -LX_ENOSYS;
	if (!child_sp)
		return -LX_EINVAL;
	if ((flags & CLONE_PARENT_SETTID) && !writable(ptid))
		return -LX_EFAULT;
	if ((flags & CLONE_CHILD_SETTID) && !writable(ctid))
		return -LX_EFAULT;
	if ((flags & CLONE_CHILD_CLEARTID) && !writable(ctid))
		return -LX_EFAULT;

	pid = ulx_proc_clone(child_sp,
			     (flags & CLONE_SETTLS) ? tls : ulx_proc_fs_base());
	if (pid < 0)
		return -LX_ENOMEM;
	pid32 = (uint32_t)pid;

	if (flags & CLONE_PARENT_SETTID)
		ulx_user_copy_out(ptid, &pid32, sizeof pid32);
	if (flags & CLONE_CHILD_SETTID)
		ulx_user_copy_out(ctid, &pid32, sizeof pid32);
	if (pid < MAX_TIDS) {
		t = &tids[pid];
		t->mm = mm;
		t->clear_tid = (flags & CLONE_CHILD_CLEARTID) ? ctid : 0;
	}
	return pid;
}

/* clone(flags, stack, ptid, ctid, tls) */
long lx_clone(long flags, long stack, long ptid, long ctid, long tls)
{
	if (!stack)
		return -LX_EINVAL;
	return clone_thread((uint64_t)flags, (uint64_t)stack, (uint64_t)ptid,
			    (uint64_t)ctid, (uint64_t)tls);
}

/* clone3(struct clone_args *, size): the first eight words of the struct
 * are flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size
 * and tls. */
long lx_clone3(long uargs, long size)
{
	uint64_t a[8];
	uint64_t top;

	if (size < (long)sizeof a)
		return -LX_EINVAL;
	if (ulx_user_copy_in(a, (uint64_t)uargs, sizeof a) < 0)
		return -LX_EFAULT;
	if (!a[5])
		return -LX_EINVAL;
	top = a[5] + a[6];
	return clone_thread(a[0], top, a[3], a[2], a[7]);
}

/* getpid: every thread of a process reports the process's pid */
long lx_getpid(void)
{
	struct lx_mm *m = lx_mm();

	return m ? m->tgid : -LX_ENOMEM;
}

/* set_tid_address: the calling thread's address to clear on exit */
long lx_set_tid_address(long addr)
{
	struct lx_tid *t = my_tid();
	int pid = ulx_current_pid();

	if (t) {
		t->mm = lx_mm();
		t->clear_tid = (uint64_t)addr;
	}
	return pid;
}

/* ---- time ---- */

/* Nanoseconds from a timespec, clamped so that the tick count cannot wrap.
 * Returns 0 and sets *ok to 0 if the timespec is not valid. */
static uint64_t ns_of(const int64_t ts[2], int *ok)
{
	uint64_t secs;

	*ok = ts[0] >= 0 && ts[1] >= 0 && ts[1] < (int64_t)NS_PER_SEC;
	if (!*ok)
		return 0;
	secs = (uint64_t)ts[0] > MAX_SECS ? MAX_SECS : (uint64_t)ts[0];
	return secs * NS_PER_SEC + (uint64_t)ts[1];
}

static uint64_t ticks_for(uint64_t ns)
{
	return (ns + NS_PER_TICK - 1) / NS_PER_TICK;
}

long lx_clock_gettime(long clock, long uaddr)
{
	uint64_t ns = ulx_ticks() * NS_PER_TICK;
	int64_t ts[2];

	(void)clock;
	ts[0] = (int64_t)(ns / NS_PER_SEC);
	ts[1] = (int64_t)(ns % NS_PER_SEC);
	if (ulx_user_copy_out((uint64_t)uaddr, ts, sizeof ts) < 0)
		return -LX_EFAULT;
	return 0;
}

/* nanosleep(req, rem): rem is never written, because nothing interrupts a
 * sleep (no signal is ever delivered). */
long lx_nanosleep(long req, long rem)
{
	int64_t ts[2];
	uint64_t ns;
	int ok;

	(void)rem;
	if (ulx_user_copy_in(ts, (uint64_t)req, sizeof ts) < 0)
		return -LX_EFAULT;
	ns = ns_of(ts, &ok);
	if (!ok)
		return -LX_EINVAL;
	if (ns)
		ulx_proc_wait(SLEEP_KEY, ulx_ticks() + ticks_for(ns));
	return 0;
}

/* ---- futexes ---- */

static long futex_wait(uint64_t uaddr, uint32_t val, uint64_t timeout,
		       int absolute)
{
	uint32_t word;
	uint64_t deadline = 0;

	if (ulx_user_copy_in(&word, uaddr, sizeof word) < 0)
		return -LX_EFAULT;
	if (word != val)
		return -LX_EAGAIN;
	if (timeout) {
		int64_t ts[2];
		uint64_t now = ulx_ticks() * NS_PER_TICK;
		uint64_t ns, wait;
		int ok;

		if (ulx_user_copy_in(ts, timeout, sizeof ts) < 0)
			return -LX_EFAULT;
		ns = ns_of(ts, &ok);
		if (!ok)
			return -LX_EINVAL;
		if (absolute) {
			if (ns <= now)
				return -LX_ETIMEDOUT;
			ns -= now;
		}
		if (!ns)
			return -LX_ETIMEDOUT;
		wait = ticks_for(ns);
		deadline = ulx_ticks() + wait;
	}
	return ulx_proc_wait(uaddr, deadline) ? 0 : -LX_ETIMEDOUT;
}

/* futex(uaddr, op, val, timeout, uaddr2, val3).  The private and realtime
 * flags are accepted and have no effect.  The bitset forms match every
 * waiter: the bitset is checked to be nonzero, and not otherwise used.
 * Requeue operations are not supported. */
long lx_futex(long uaddr, long op, long val, long timeout, long uaddr2, long val3)
{
	long cmd = op & ~(FUTEX_PRIVATE | FUTEX_CLOCK_REALTIME);

	(void)uaddr2;
	if (uaddr < 0 || (uaddr & 3))
		return -LX_EINVAL;
	switch (cmd) {
	case FUTEX_WAIT:
		return futex_wait((uint64_t)uaddr, (uint32_t)val,
				  (uint64_t)timeout, 0);
	case FUTEX_WAIT_BITSET:
		if (!val3)
			return -LX_EINVAL;
		return futex_wait((uint64_t)uaddr, (uint32_t)val,
				  (uint64_t)timeout, 1);
	case FUTEX_WAKE:
	case FUTEX_WAKE_BITSET:
		if (cmd == FUTEX_WAKE_BITSET && !val3)
			return -LX_EINVAL;
		if (val < 0)
			return 0;
		return ulx_proc_wake((uint64_t)uaddr,
				     val > INT_MAX_LX ? (int)INT_MAX_LX : (int)val);
	default:
		return -LX_ENOSYS;
	}
}

/* ---- scheduling and exit ---- */

long lx_sched_yield(void)
{
	ulx_proc_yield();
	return 0;
}

/* One CPU: the mask has bit 0 set. */
long lx_sched_getaffinity(long pid, long len, long uaddr)
{
	uint64_t mask = 1;

	(void)pid;
	if (len < (long)sizeof mask)
		return -LX_EINVAL;
	if (ulx_user_copy_out((uint64_t)uaddr, &mask, sizeof mask) < 0)
		return -LX_EFAULT;
	return (long)sizeof mask;
}

/* Robust futexes are accepted and never used: a thread that dies holding
 * a lock does not release it. */
long lx_set_robust_list(long head, long len)
{
	(void)head; (void)len;
	return 0;
}

long lx_exit(long status)
{
	clear_child_tid();
	ulx_proc_exit((int)status);
}

long lx_exit_group(long status)
{
	ulx_proc_end_sharers((int)status);
	clear_child_tid();
	ulx_proc_exit((int)status);
}
