// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * clock.c - the clock and sleeping.
 *
 * The kernel counts timer ticks, 100 a second, since boot.  That is the only
 * clock there is: every clock id reads it, with 10 ms resolution.  A sleep
 * is a keyed wait that nothing wakes, so it ends at its deadline.
 */
#include "threads.h"

/* A wait that nothing wakes.  Futex words are 4-aligned, so an odd key
 * cannot collide with one. */
#define SLEEP_KEY 1ULL

uint64_t thr_now_ns(void)
{
	return ulx_ticks() * NS_PER_TICK;
}

/* Nanoseconds from a timespec, clamped so the tick count cannot wrap.  *ok
 * is 0 if the timespec is not valid. */
uint64_t thr_ns_of(const int64_t ts[2], int *ok)
{
	uint64_t secs;

	*ok = ts[0] >= 0 && ts[1] >= 0 && ts[1] < (int64_t)NS_PER_SEC;
	if (!*ok)
		return 0;
	secs = (uint64_t)ts[0] > MAX_SECS ? MAX_SECS : (uint64_t)ts[0];
	return secs * NS_PER_SEC + (uint64_t)ts[1];
}

uint64_t thr_ticks_for(uint64_t ns)
{
	return (ns + NS_PER_TICK - 1) / NS_PER_TICK;
}

THR_CALL(thr_clock_gettime)
{
	uint64_t ns = thr_now_ns();
	int64_t ts[2];

	ts[0] = (int64_t)(ns / NS_PER_SEC);
	ts[1] = (int64_t)(ns % NS_PER_SEC);
	if (ulx_user_copy_out((uint64_t)a1, ts, sizeof ts) < 0)
		return -THR_EFAULT;
	return 0;
}

/* rem is never written: nothing interrupts a sleep, since no signal is
 * ever delivered. */
THR_CALL(thr_nanosleep)
{
	int64_t ts[2];
	uint64_t ns;
	int ok;

	if (ulx_user_copy_in(ts, (uint64_t)a0, sizeof ts) < 0)
		return -THR_EFAULT;
	ns = thr_ns_of(ts, &ok);
	if (!ok)
		return -THR_EINVAL;
	if (ns)
		ulx_proc_wait(SLEEP_KEY, ulx_ticks() + thr_ticks_for(ns));
	return 0;
}
