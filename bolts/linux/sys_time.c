// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_time.c - clocks, sleeping, interval timers and POSIX timers.
 *
 * The one clock is the tick count since boot (ulx_ticks, 100 a second), shown
 * with 10 ms resolution.  Every clock id that reads at all reads it, as the
 * threads bolt's clock_gettime does.  Wall-clock time is not kept, so time
 * and gettimeofday count from boot, and the clock cannot be set.  No signal
 * is ever delivered, so no timer can fire: arming one is refused.
 */
#include "linux.h"

/* A system call handler: the six Linux arguments, any of them unused. */
#define U __attribute__((unused))
#define LX_CALL(fn) long fn(long a0 U, long a1 U, long a2 U, long a3 U, long a4 U, long a5 U)
#define REFUSE(fn, err) LX_CALL(fn) { return -(err); }

#define NS_PER_SEC    1000000000ULL
#define NS_PER_TICK   10000000ULL
#define MAX_SECS      (1ULL << 30)   /* longer waits are clamped to this */
#define TIMER_ABSTIME 1
/* A wait that nothing wakes; it ends at its deadline (see clock_nanosleep) */
#define SLEEP_KEY     1ULL

/* Clock ids that read the tick count: REALTIME, MONOTONIC, MONOTONIC_RAW,
 * REALTIME_COARSE, MONOTONIC_COARSE and BOOTTIME.  The CPU-time clocks
 * (2, 3) are not measured, and the others are not provided. */
#define READABLE_CLOCKS ((1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7))
#define CLOCK_REALTIME  0

static int clock_readable(long id)
{
	return id >= 0 && id < 32 && ((READABLE_CLOCKS >> id) & 1);
}

static int ts_valid(const int64_t ts[2])
{
	return ts[0] >= 0 && ts[1] >= 0 && ts[1] < (int64_t)NS_PER_SEC;
}

static uint64_t ns_of(const int64_t ts[2])
{
	uint64_t secs = (uint64_t)ts[0] > MAX_SECS ? MAX_SECS : (uint64_t)ts[0];

	return secs * NS_PER_SEC + (uint64_t)ts[1];
}

static uint64_t ticks_for(uint64_t ns)
{
	return (ns + NS_PER_TICK - 1) / NS_PER_TICK;
}

/* Sleep for ticks ticks; -1 means until something wakes us, which nothing
 * does, so never.  Zero returns at once. */
static void block_for(long ticks)
{
	if (ticks < 0)
		ulx_proc_wait(SLEEP_KEY, 0);
	else if (ticks > 0)
		ulx_proc_wait(SLEEP_KEY, ulx_ticks() + (uint64_t)ticks);
}

LX_CALL(lx_gettimeofday)
{
	uint64_t ns = ulx_ticks() * NS_PER_TICK;
	int64_t tv[2];
	int64_t tz[2] = { 0, 0 };   /* UTC: the mode keeps no time zone */

	tv[0] = (int64_t)(ns / NS_PER_SEC);
	tv[1] = (int64_t)((ns % NS_PER_SEC) / 1000);
	if (a0 && ulx_user_copy_out((uint64_t)a0, tv, sizeof tv) < 0)
		return -LX_EFAULT;
	if (a1 && ulx_user_copy_out((uint64_t)a1, tz, sizeof tz) < 0)
		return -LX_EFAULT;
	return 0;
}

LX_CALL(lx_time)
{
	int64_t secs = (int64_t)(ulx_ticks() / 100);

	if (a0 && ulx_user_copy_out((uint64_t)a0, &secs, sizeof secs) < 0)
		return -LX_EFAULT;
	return (long)secs;
}

/* The tick count is the clock_t value.  The CPU times in the buffer are
 * not measured, so a buffer is refused rather than filled with zeros. */
LX_CALL(lx_times)
{
	if (a0)
		return -LX_ENOSYS;
	return (long)ulx_ticks();
}

LX_CALL(lx_clock_getres)
{
	int64_t res[2] = { 0, (int64_t)NS_PER_TICK };

	if (!clock_readable(a0))
		return -LX_EINVAL;
	if (a1 && ulx_user_copy_out((uint64_t)a1, res, sizeof res) < 0)
		return -LX_EFAULT;
	return 0;
}

/* Only the realtime clock is ever settable, and nothing stores a settable
 * offset for it: that needs a wall-clock subsystem. */
LX_CALL(lx_clock_settime)
{
	int64_t ts[2];

	if (ulx_user_copy_in(ts, (uint64_t)a1, sizeof ts) < 0)
		return -LX_EFAULT;
	if (!clock_readable(a0))
		return -LX_EINVAL;
	return a0 == CLOCK_REALTIME ? -LX_ENOSYS : -LX_EINVAL;
}

REFUSE(lx_settimeofday, LX_ENOSYS)   /* needs a settable wall clock */

/* Clock discipline (NTP) is not kept, so there is no state to adjust. */
REFUSE(lx_adjtimex, LX_ENOSYS)

LX_CALL(lx_clock_adjtime)
{
	if (!clock_readable(a0))
		return -LX_EINVAL;
	return -LX_ENOSYS;
}

LX_CALL(lx_clock_nanosleep)
{
	int64_t ts[2];
	uint64_t now, ns, deadline;

	if (!clock_readable(a0))
		return -LX_EINVAL;
	if (a1 & ~(long)TIMER_ABSTIME)
		return -LX_EINVAL;
	if (ulx_user_copy_in(ts, (uint64_t)a2, sizeof ts) < 0)
		return -LX_EFAULT;
	if (!ts_valid(ts))
		return -LX_EINVAL;
	ns = ns_of(ts);
	now = ulx_ticks();
	deadline = (a1 & TIMER_ABSTIME) ? ticks_for(ns) : now + ticks_for(ns);
	if (deadline > now)
		ulx_proc_wait(SLEEP_KEY, deadline);
	return 0;                    /* nothing interrupts: rem is never set */
}

/* Interval timers.  Nothing is ever armed, since arming one needs SIGALRM
 * delivery, so the current value is always zero. */
LX_CALL(lx_getitimer)
{
	int64_t cur[4] = { 0, 0, 0, 0 };

	if (a0 < 0 || a0 > 2)
		return -LX_EINVAL;
	if (ulx_user_copy_out((uint64_t)a1, cur, sizeof cur) < 0)
		return -LX_EFAULT;
	return 0;
}

LX_CALL(lx_setitimer)
{
	int64_t nv[4];
	int64_t zero[4] = { 0, 0, 0, 0 };

	if (a0 < 0 || a0 > 2)
		return -LX_EINVAL;
	if (ulx_user_copy_in(nv, (uint64_t)a1, sizeof nv) < 0)
		return -LX_EFAULT;
	if (nv[3] < 0 || nv[3] >= (int64_t)NS_PER_SEC / 1000)
		return -LX_EINVAL;
	if (a2 && ulx_user_copy_out((uint64_t)a2, zero, sizeof zero) < 0)
		return -LX_EFAULT;
	if (nv[2] || nv[3])
		return -LX_ENOSYS;   /* arming needs signal delivery */
	return 0;                    /* disarming a timer that is never armed */
}

LX_CALL(lx_alarm)
{
	return a0 == 0 ? 0 : -LX_ENOSYS;   /* arming needs signal delivery */
}

/* POSIX timers: creating one needs signal (or thread) delivery.  No timer id
 * can ever be valid, so the calls on an id are EINVAL. */
LX_CALL(lx_timer_create)
{
	if (!clock_readable(a0))
		return -LX_EINVAL;
	return -LX_ENOSYS;
}

REFUSE(lx_timer_settime, LX_EINVAL)
REFUSE(lx_timer_gettime, LX_EINVAL)
REFUSE(lx_timer_getoverrun, LX_EINVAL)
REFUSE(lx_timer_delete, LX_EINVAL)

/* timerfd: a descriptor kind the fd table does not hold. */
LX_CALL(lx_timerfd_create)
{
	if (!clock_readable(a0))
		return -LX_EINVAL;
	return -LX_ENOSYS;
}

/* No descriptor can be a timerfd, since timerfd_create never succeeds. */
REFUSE(lx_timerfd_settime, LX_EINVAL)
REFUSE(lx_timerfd_gettime, LX_EINVAL)
