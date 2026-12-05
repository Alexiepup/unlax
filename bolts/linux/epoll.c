// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * epoll.c - epoll instances: epoll_create, epoll_ctl and the waits.
 *
 * An instance holds up to EP_MAX items.  An item names a descriptor by number,
 * and also by the kind and object it had when added, so an item whose
 * descriptor was closed is dropped the next time the instance is scanned.
 *
 * Readiness is level-triggered.  EPOLLET and EPOLLONESHOT are accepted and
 * have no effect.  An epoll descriptor cannot be added to an epoll instance.
 *
 * A wait sleeps on the event key, which every change to a watched object
 * wakes, and then scans again, so a wait is only as precise as the scan.
 */
#include "linux.h"

#define O_CLOEXEC   02000000
#define EP_MAX      64
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

/* struct epoll_event on x86_64: packed, twelve bytes. */
struct __attribute__((packed)) lx_epev {
	uint32_t events;
	uint64_t data;
};
_Static_assert(sizeof(struct lx_epev) == 12, "epoll_event is 12 bytes on x86_64");

struct lx_epi {
	uint64_t ref;                   /* the object, as the target had it */
	uint64_t data;
	uint32_t events;
	int32_t  fd;
	uint8_t  kind;
	uint8_t  used;
};

struct lx_epoll {
	struct lx_epi items[EP_MAX];
};
_Static_assert(sizeof(struct lx_epoll) <= LX_PAGE, "an epoll instance is one page");

static struct lx_epoll *epoll_of(const struct lx_file *f)
{
	return (struct lx_epoll *)(uintptr_t)f->ref;
}

/* The descriptor an item names, if it still is the one added. */
static struct lx_file *item_target(const struct lx_epi *it)
{
	struct lx_file *t = lx_fd_get(it->fd);

	return t && t->kind == it->kind && t->ref == it->ref ? t : NULL;
}

/* Fill out[] with the items that are ready, up to max of them. */
static int collect(struct lx_epoll *ep, struct lx_epev *out, int max)
{
	int n = 0;

	for (int i = 0; i < EP_MAX; i++) {
		struct lx_epi *it = &ep->items[i];
		struct lx_file *t;
		uint32_t got;

		if (!it->used)
			continue;
		t = item_target(it);
		if (!t) {
			it->used = 0;
			continue;
		}
		got = (uint32_t)lx_fd_poll(t) & (it->events | LX_POLLERR | LX_POLLHUP);
		if (!got || n == max)
			continue;
		out[n].events = got;
		out[n].data = it->data;
		n++;
	}
	return n;
}

/* Wait for ready items: ticks < 0 waits forever, 0 does not wait at all. */
static long wait_out(struct lx_epoll *ep, uint64_t uevents, long max, long ticks)
{
	struct lx_epev buf[EP_MAX];
	uint64_t deadline = ticks < 0 ? 0 : ulx_ticks() + (uint64_t)ticks;
	int n;

	if (max <= 0)
		return -LX_EINVAL;
	if (max > EP_MAX)
		max = EP_MAX;
	for (;;) {
		n = collect(ep, buf, max);
		if (n || ticks == 0)
			break;
		if (deadline && ulx_ticks() >= deadline)
			break;
		lx_wait_events(deadline);
	}
	if (n && ulx_user_copy_out(uevents, buf, (size_t)n * sizeof buf[0]) < 0)
		return -LX_EFAULT;
	return n;
}

/* Ticks (10 ms each) for a timeout in milliseconds, rounded up. */
static long ticks_of_ms(long ms)
{
	return ms <= 0 ? 0 : (ms + 9) / 10;
}

/* Ticks for a timespec, rounded up.  NULL is no timeout (-1). */
static long ticks_of_timespec(uint64_t uts, int *err)
{
	int64_t ts[2];
	uint64_t ns;

	*err = 0;
	if (!uts)
		return -1;
	if (ulx_user_copy_in(ts, uts, sizeof ts) < 0) {
		*err = -LX_EFAULT;
		return 0;
	}
	if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000LL) {
		*err = -LX_EINVAL;
		return 0;
	}
	ns = (uint64_t)ts[0] * 1000000000ULL + (uint64_t)ts[1];
	return (long)((ns + 9999999ULL) / 10000000ULL);
}

int lx_epoll_poll(const struct lx_file *f)
{
	(void)f;
	return 0;                       /* an epoll descriptor cannot be watched */
}

void lx_epoll_free(uint64_t ref)
{
	ulx_free_pages((void *)(uintptr_t)ref, 1);
}

static long make_epoll(long flags)
{
	struct lx_epoll *ep;
	long fd;

	if (flags & ~(long)O_CLOEXEC)
		return -LX_EINVAL;
	ep = ulx_alloc_pages(1);
	if (!ep)
		return -LX_ENOMEM;
	fd = lx_fd_add(LXK_EPOLL, (uint64_t)(uintptr_t)ep, (flags & O_CLOEXEC) != 0);
	if (fd < 0)
		ulx_free_pages(ep, 1);
	return fd;
}

LX_SYS(epoll_create)  { return a0 <= 0 ? -LX_EINVAL : make_epoll(0); }
LX_SYS(epoll_create1) { return make_epoll(a0); }

/* Find the item for fd, or -1. */
static int item_index(struct lx_epoll *ep, long fd)
{
	for (int i = 0; i < EP_MAX; i++) {
		if (ep->items[i].used && ep->items[i].fd == (int32_t)fd)
			return i;
	}
	return -1;
}

static long ctl_add(struct lx_epoll *ep, const struct lx_file *t, long fd, struct lx_epev *ev)
{
	struct lx_epi *it;

	if (item_index(ep, fd) >= 0)
		return -LX_EEXIST;
	for (int i = 0; i < EP_MAX; i++) {
		if (!ep->items[i].used) {
			it = &ep->items[i];
			it->used = 1;
			it->fd = (int32_t)fd;
			it->kind = t->kind;
			it->ref = t->ref;
			it->events = ev->events;
			it->data = ev->data;
			return 0;
		}
	}
	return -LX_ENOSPC;
}

LX_SYS(epoll_ctl)
{
	long epfd = a0, op = a1, fd = a2;
	uint64_t uev = (uint64_t)a3;
	struct lx_file *ef = lx_fd_get_kind(epfd, LXK_EPOLL);
	struct lx_file *tf = lx_fd_get(fd);
	struct lx_epev ev = { 0, 0 };
	struct lx_epoll *ep;
	int i;

	if (!ef)
		return lx_fd_get(epfd) ? -LX_EINVAL : -LX_EBADF;
	if (!tf)
		return -LX_EBADF;
	if (tf->kind == LXK_EPOLL || fd == epfd)
		return -LX_EINVAL;
	if (op != EPOLL_CTL_ADD && op != EPOLL_CTL_DEL && op != EPOLL_CTL_MOD)
		return -LX_EINVAL;
	if (op != EPOLL_CTL_DEL && ulx_user_copy_in(&ev, uev, sizeof ev) < 0)
		return -LX_EFAULT;
	ep = epoll_of(ef);
	if (op == EPOLL_CTL_ADD)
		return ctl_add(ep, tf, fd, &ev);
	i = item_index(ep, fd);
	if (i < 0)
		return -LX_ENOENT;
	if (op == EPOLL_CTL_DEL) {
		ep->items[i].used = 0;
		return 0;
	}
	ep->items[i].events = ev.events;
	ep->items[i].data = ev.data;
	return 0;
}

LX_SYS(epoll_wait)
{
	struct lx_file *f = lx_fd_get_kind(a0, LXK_EPOLL);

	if (!f)
		return lx_fd_get(a0) ? -LX_EINVAL : -LX_EBADF;
	return wait_out(epoll_of(f), (uint64_t)a1, a2, a3 < 0 ? -1 : ticks_of_ms(a3));
}

/* The signal mask is not applied: no signal is ever delivered. */
LX_SYS(epoll_pwait)
{
	return lx_epoll_wait(a0, a1, a2, a3, a4, a5);
}

LX_SYS(epoll_pwait2)
{
	struct lx_file *f = lx_fd_get_kind(a0, LXK_EPOLL);
	long ticks;
	int err;

	if (!f)
		return lx_fd_get(a0) ? -LX_EINVAL : -LX_EBADF;
	ticks = ticks_of_timespec((uint64_t)a3, &err);
	if (err)
		return err;
	return wait_out(epoll_of(f), (uint64_t)a1, a2, ticks);
}

/* The legacy numbers 214 and 215 are not calls in Linux either. */
LX_SYS(epoll_ctl_old)  { return -LX_ENOSYS; }
LX_SYS(epoll_wait_old) { return -LX_ENOSYS; }
