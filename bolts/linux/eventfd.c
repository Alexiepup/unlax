// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * eventfd.c - eventfd and timerfd descriptors, and the signalfd refusals.
 *
 * An eventfd holds a counter: a write adds to it, and a read takes it (or 1,
 * in semaphore mode) and waits while it is zero.
 *
 * A timerfd counts expirations.  Its clock is the kernel's tick count, at 100
 * ticks a second, since the kernel timer is the only clock there is.  Every
 * clock id that Linux names for a timer reads that same count.  A read waits
 * until the next expiration; the scheduler ends the wait at its deadline.
 *
 * signalfd is refused: no signal is ever delivered, so such a descriptor
 * could never become readable.
 */
#include "linux.h"

#define O_CLOEXEC        02000000
#define O_NONBLOCK       04000
#define EFD_SEMAPHORE    1
#define TFD_TIMER_ABSTIME 1
#define NS_PER_SEC       1000000000ULL
#define NS_PER_TICK      10000000ULL
#define MAX_SECS         (1ULL << 30)
#define EFD_LIMIT        0xfffffffffffffffeULL   /* the counter cannot exceed this */

struct lx_evfd {
	uint64_t count;
	uint64_t semaphore;
};

struct lx_tfd {
	uint64_t next;                  /* tick of the next expiration, if armed */
	uint64_t period;                /* ticks between expirations; 0: one shot */
	uint64_t count;                 /* expirations not yet read */
	uint64_t armed;
};
_Static_assert(sizeof(struct lx_evfd) <= LX_PAGE, "an eventfd is one page");
_Static_assert(sizeof(struct lx_tfd) <= LX_PAGE, "a timerfd is one page");

static struct lx_evfd *evfd_of(const struct lx_file *f)
{
	return (struct lx_evfd *)(uintptr_t)f->ref;
}

static struct lx_tfd *tfd_of(const struct lx_file *f)
{
	return (struct lx_tfd *)(uintptr_t)f->ref;
}

/* ---- eventfd ---- */

long lx_evfd_read(struct lx_file *f, long uaddr, long count)
{
	struct lx_evfd *e = evfd_of(f);

	if (count < 8)
		return -LX_EINVAL;
	for (;;) {
		uint64_t val;

		if (e->count) {
			val = e->semaphore ? 1 : e->count;
			e->count -= val;
			if (ulx_user_copy_out((uint64_t)uaddr, &val, sizeof val) < 0) {
				e->count += val;
				return -LX_EFAULT;
			}
			lx_wake(e);
			return 8;
		}
		if (f->nonblock)
			return -LX_EAGAIN;
		lx_wait(e, 0);
	}
}

long lx_evfd_write(struct lx_file *f, long uaddr, long count)
{
	struct lx_evfd *e = evfd_of(f);
	uint64_t val;

	if (count < 8)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&val, (uint64_t)uaddr, sizeof val) < 0)
		return -LX_EFAULT;
	if (val == ~0ULL)
		return -LX_EINVAL;
	for (;;) {
		if (val <= EFD_LIMIT - e->count) {
			e->count += val;
			lx_wake(e);
			return 8;
		}
		if (f->nonblock)
			return -LX_EAGAIN;
		lx_wait(e, 0);
	}
}

int lx_evfd_poll(const struct lx_file *f)
{
	struct lx_evfd *e = evfd_of(f);
	int m = 0;

	if (e->count)
		m |= LX_POLLIN;
	if (e->count < EFD_LIMIT)
		m |= LX_POLLOUT;
	return m;
}

void lx_evfd_free(uint64_t ref)
{
	ulx_free_pages((void *)(uintptr_t)ref, 1);
}

/* eventfd(initval, flags) and eventfd2: the flags are EFD_SEMAPHORE,
 * EFD_CLOEXEC and EFD_NONBLOCK. */
static long make_eventfd(long initval, long flags)
{
	struct lx_evfd *e;
	long fd;

	if (flags & ~(long)(EFD_SEMAPHORE | O_CLOEXEC | O_NONBLOCK))
		return -LX_EINVAL;
	e = ulx_alloc_pages(1);
	if (!e)
		return -LX_ENOMEM;
	e->count = (uint32_t)initval;
	e->semaphore = (flags & EFD_SEMAPHORE) != 0;
	fd = lx_fd_add(LXK_EVENTFD, (uint64_t)(uintptr_t)e, (flags & O_CLOEXEC) != 0);
	if (fd < 0) {
		ulx_free_pages(e, 1);
		return fd;
	}
	lx_fd_get(fd)->nonblock = (flags & O_NONBLOCK) != 0;
	return fd;
}

LX_SYS(eventfd)  { return make_eventfd(a0, 0); }
LX_SYS(eventfd2) { return make_eventfd(a0, a1); }

/* ---- timerfd ---- */

/* Nanoseconds from a timespec pair, clamped so the tick count cannot wrap. */
static uint64_t ns_of(int64_t sec, int64_t nsec)
{
	uint64_t s = (uint64_t)sec > MAX_SECS ? MAX_SECS : (uint64_t)sec;

	return s * NS_PER_SEC + (uint64_t)nsec;
}

static uint64_t ticks_of_ns(uint64_t ns)
{
	return (ns + NS_PER_TICK - 1) / NS_PER_TICK;
}

/* Count the expirations that have passed since the last look. */
static void tfd_expire(struct lx_tfd *t)
{
	uint64_t now = ulx_ticks();

	if (!t->armed || now < t->next)
		return;
	if (t->period) {
		uint64_t n = (now - t->next) / t->period + 1;

		t->count += n;
		t->next += n * t->period;
	} else {
		t->count++;
		t->armed = 0;
	}
}

long lx_tfd_read(struct lx_file *f, long uaddr, long count)
{
	struct lx_tfd *t = tfd_of(f);

	if (count < 8)
		return -LX_EINVAL;
	for (;;) {
		uint64_t val;

		tfd_expire(t);
		if (t->count) {
			val = t->count;
			t->count = 0;
			if (ulx_user_copy_out((uint64_t)uaddr, &val, sizeof val) < 0) {
				t->count = val;
				return -LX_EFAULT;
			}
			return 8;
		}
		if (f->nonblock)
			return -LX_EAGAIN;
		lx_wait(t, t->armed ? t->next : 0);
	}
}

int lx_tfd_poll(const struct lx_file *f)
{
	struct lx_tfd *t = tfd_of(f);

	tfd_expire(t);
	return t->count ? LX_POLLIN : 0;
}

void lx_tfd_free(uint64_t ref)
{
	ulx_free_pages((void *)(uintptr_t)ref, 1);
}

/* The clock ids timerfd_create accepts: REALTIME, MONOTONIC and BOOTTIME. */
static int timer_clock_ok(long clockid)
{
	return clockid == 0 || clockid == 1 || clockid == 7;
}

LX_SYS(timerfd_create)
{
	long clockid = a0, flags = a1;
	struct lx_tfd *t;
	long fd;

	if (!timer_clock_ok(clockid))
		return -LX_EINVAL;
	if (flags & ~(long)(O_CLOEXEC | O_NONBLOCK))
		return -LX_EINVAL;
	t = ulx_alloc_pages(1);
	if (!t)
		return -LX_ENOMEM;
	fd = lx_fd_add(LXK_TIMERFD, (uint64_t)(uintptr_t)t, (flags & O_CLOEXEC) != 0);
	if (fd < 0) {
		ulx_free_pages(t, 1);
		return fd;
	}
	lx_fd_get(fd)->nonblock = (flags & O_NONBLOCK) != 0;
	return fd;
}

/* Remaining time until the next expiration, in nanoseconds (0 if disarmed). */
static uint64_t tfd_remaining_ns(const struct lx_tfd *t)
{
	uint64_t now = ulx_ticks();

	if (!t->armed || t->next <= now)
		return 0;
	return (t->next - now) * NS_PER_TICK;
}

/* Write a struct itimerspec: the interval, then the value. */
static long put_itimerspec(uint64_t uaddr, uint64_t interval_ns, uint64_t value_ns)
{
	int64_t v[4];

	v[0] = (int64_t)(interval_ns / NS_PER_SEC);
	v[1] = (int64_t)(interval_ns % NS_PER_SEC);
	v[2] = (int64_t)(value_ns / NS_PER_SEC);
	v[3] = (int64_t)(value_ns % NS_PER_SEC);
	return ulx_user_copy_out(uaddr, v, sizeof v) < 0 ? -LX_EFAULT : 0;
}

LX_SYS(timerfd_settime)
{
	long fd = a0, flags = a1, unew = a2, uold = a3;
	struct lx_file *f = lx_fd_get_kind(fd, LXK_TIMERFD);
	struct lx_tfd *t;
	int64_t v[4];
	uint64_t now, value_ns, period_ns;

	if (!f)
		return lx_fd_get(fd) ? -LX_EINVAL : -LX_EBADF;
	if (flags & ~(long)TFD_TIMER_ABSTIME)
		return -LX_EINVAL;
	if (ulx_user_copy_in(v, (uint64_t)unew, sizeof v) < 0)
		return -LX_EFAULT;
	if (v[0] < 0 || v[1] < 0 || v[1] >= (int64_t)NS_PER_SEC ||
	    v[2] < 0 || v[3] < 0 || v[3] >= (int64_t)NS_PER_SEC)
		return -LX_EINVAL;
	t = tfd_of(f);
	if (uold && put_itimerspec((uint64_t)uold, t->period * NS_PER_TICK,
				   tfd_remaining_ns(t)) < 0)
		return -LX_EFAULT;
	now = ulx_ticks();
	period_ns = ns_of(v[0], v[1]);
	value_ns = ns_of(v[2], v[3]);
	t->count = 0;
	t->period = ticks_of_ns(period_ns);
	t->armed = value_ns != 0;
	if (t->armed) {
		uint64_t vt = ticks_of_ns(value_ns);

		t->next = (flags & TFD_TIMER_ABSTIME) ? vt : now + vt;
	}
	lx_wake(t);
	return 0;
}

LX_SYS(timerfd_gettime)
{
	struct lx_file *f = lx_fd_get_kind(a0, LXK_TIMERFD);
	struct lx_tfd *t;

	if (!f)
		return lx_fd_get(a0) ? -LX_EINVAL : -LX_EBADF;
	t = tfd_of(f);
	tfd_expire(t);
	return put_itimerspec((uint64_t)a1, t->period * NS_PER_TICK, tfd_remaining_ns(t));
}

/* ---- signalfd: refused, since no signal is ever delivered ---- */

LX_SYS(signalfd)  { return -LX_ENOSYS; }
LX_SYS(signalfd4) { return -LX_ENOSYS; }
