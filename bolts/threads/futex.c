// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * futex.c - futexes: the waits that threads use to sleep on a word.
 *
 * A waiter checks the word and then waits on (address space, address) with
 * the kernel's keyed wait.  The kernel does not reschedule between the check
 * and the wait, so a wake that follows the word's change cannot be missed.
 * Timeouts are in ticks (see clock.c).
 */
#include "threads.h"

#define FUTEX_WAIT           0
#define FUTEX_WAKE           1
#define FUTEX_WAIT_BITSET    9
#define FUTEX_WAKE_BITSET    10
#define FUTEX_PRIVATE        128
#define FUTEX_CLOCK_REALTIME 256

#define INT_MAX_LX 0x7fffffffL

/* absolute: the timeout is a time on the clock, not a length of time */
static long wait_on(uint64_t uaddr, uint32_t val, uint64_t timeout, int absolute)
{
	uint32_t word;
	uint64_t deadline = 0;

	if (ulx_user_copy_in(&word, uaddr, sizeof word) < 0)
		return -THR_EFAULT;
	if (word != val)
		return -THR_EAGAIN;
	if (timeout) {
		int64_t ts[2];
		uint64_t now = thr_now_ns();
		uint64_t ns;
		int ok;

		if (ulx_user_copy_in(ts, timeout, sizeof ts) < 0)
			return -THR_EFAULT;
		ns = thr_ns_of(ts, &ok);
		if (!ok)
			return -THR_EINVAL;
		if (absolute) {
			if (ns <= now)
				return -THR_ETIMEDOUT;
			ns -= now;
		}
		if (!ns)
			return -THR_ETIMEDOUT;
		deadline = ulx_ticks() + thr_ticks_for(ns);
	}
	return ulx_proc_wait(uaddr, deadline) ? 0 : -THR_ETIMEDOUT;
}

/* futex(uaddr, op, val, timeout, uaddr2, val3).  The private and realtime
 * flags are accepted and have no effect.  The BITSET forms match every
 * waiter: their bitset must be nonzero, and is not otherwise used.  Requeue
 * operations are not supported. */
THR_CALL(thr_futex)
{
	long cmd = a1 & ~(FUTEX_PRIVATE | FUTEX_CLOCK_REALTIME);
	long uaddr = a0;

	if (uaddr < 0 || (uaddr & 3))
		return -THR_EINVAL;
	switch (cmd) {
	case FUTEX_WAIT:
		return wait_on((uint64_t)uaddr, (uint32_t)a2, (uint64_t)a3, 0);
	case FUTEX_WAIT_BITSET:
		if (!a5)
			return -THR_EINVAL;
		/* the timeout of a bitset wait is an absolute time */
		return wait_on((uint64_t)uaddr, (uint32_t)a2, (uint64_t)a3, 1);
	case FUTEX_WAKE:
	case FUTEX_WAKE_BITSET:
		if (cmd == FUTEX_WAKE_BITSET && !a5)
			return -THR_EINVAL;
		if (a2 < 0)
			return 0;
		return ulx_proc_wake((uint64_t)uaddr,
				     a2 > INT_MAX_LX ? (int)INT_MAX_LX : (int)a2);
	default:
		return -THR_ENOSYS;
	}
}
