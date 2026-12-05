// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * pipe.c - pipes: one page of ring buffer, a read end and a write end.
 *
 * A reader waits while the pipe is empty and a writer exists; a writer waits
 * while it is full and a reader exists.  When the last writer goes, a reader
 * gets end of file; when the last reader goes, a write fails with -EPIPE.  No
 * signal is sent.  An end with O_NONBLOCK returns -EAGAIN instead of waiting.
 *
 * The ends are counted by the descriptor table (lx_fd_refs), not here, so a
 * pipe has no reference count of its own.
 */
#include "linux.h"

#define O_CLOEXEC  02000000
#define O_NONBLOCK 04000
#define PIPE_CAP   (LX_PAGE - 8)

struct lx_pipe {
	uint32_t head, used;            /* the ring: used bytes from head */
	uint8_t  buf[PIPE_CAP];
};
_Static_assert(sizeof(struct lx_pipe) <= LX_PAGE, "a pipe is one page");

static struct lx_pipe *pipe_of(const struct lx_file *f)
{
	return (struct lx_pipe *)(uintptr_t)f->ref;
}

/* Copy n bytes from user memory into the ring, which has room for them. */
static int ring_put(struct lx_pipe *p, uint64_t uaddr, size_t n)
{
	size_t tail = (p->head + p->used) % PIPE_CAP;
	size_t first = n < PIPE_CAP - tail ? n : PIPE_CAP - tail;

	if (ulx_user_copy_in(p->buf + tail, uaddr, first) < 0)
		return -1;
	if (n > first && ulx_user_copy_in(p->buf, uaddr + first, n - first) < 0)
		return -1;
	p->used += (uint32_t)n;
	return 0;
}

/* Copy n bytes (n <= used) out of the ring to user memory. */
static int ring_get(struct lx_pipe *p, uint64_t uaddr, size_t n)
{
	size_t first = n < PIPE_CAP - p->head ? n : PIPE_CAP - p->head;

	if (ulx_user_copy_out(uaddr, p->buf + p->head, first) < 0)
		return -1;
	if (n > first && ulx_user_copy_out(uaddr + first, p->buf, n - first) < 0)
		return -1;
	p->head = (uint32_t)((p->head + n) % PIPE_CAP);
	p->used -= (uint32_t)n;
	return 0;
}

long lx_pipe_read(struct lx_file *f, long uaddr, long count)
{
	struct lx_pipe *p = pipe_of(f);

	if (count < 0)
		return -LX_EINVAL;
	if (count == 0)
		return 0;
	for (;;) {
		if (p->used) {
			size_t n = (size_t)count < p->used ? (size_t)count : p->used;

			if (ring_get(p, (uint64_t)uaddr, n) < 0)
				return -LX_EFAULT;
			lx_wake(p);
			return (long)n;
		}
		if (!lx_fd_refs(LXK_PIPE_W, f->ref))
			return 0;                       /* end of file */
		if (f->nonblock)
			return -LX_EAGAIN;
		lx_wait(p, 0);
	}
}

/* A write waits for all of its bytes, as Linux does for a blocking pipe. */
long lx_pipe_write(struct lx_file *f, long uaddr, long count)
{
	struct lx_pipe *p = pipe_of(f);
	long done = 0;

	if (count < 0)
		return -LX_EINVAL;
	for (;;) {
		size_t room = PIPE_CAP - p->used;

		if (!lx_fd_refs(LXK_PIPE_R, f->ref))
			return done ? done : -LX_EPIPE;
		if (done == count)
			return done;
		if (room) {
			size_t n = (size_t)(count - done) < room ? (size_t)(count - done) : room;

			if (ring_put(p, (uint64_t)uaddr + (uint64_t)done, n) < 0)
				return done ? done : -LX_EFAULT;
			done += (long)n;
			lx_wake(p);
			continue;
		}
		if (f->nonblock)
			return done ? done : -LX_EAGAIN;
		lx_wait(p, 0);
	}
}

int lx_pipe_poll(const struct lx_file *f)
{
	struct lx_pipe *p = pipe_of(f);
	int readers = lx_fd_refs(LXK_PIPE_R, f->ref) > 0;
	int writers = lx_fd_refs(LXK_PIPE_W, f->ref) > 0;
	int m = 0;

	if (f->kind == LXK_PIPE_R) {
		if (p->used || !writers)
			m |= LX_POLLIN;
		if (!writers)
			m |= LX_POLLHUP;
		return m;
	}
	if (PIPE_CAP - p->used || !readers)
		m |= LX_POLLOUT;
	if (!readers)
		m |= LX_POLLERR;
	return m;
}

void lx_pipe_free(uint64_t ref)
{
	ulx_free_pages((void *)(uintptr_t)ref, 1);
}

/* Make the two ends and store their descriptors at uv.  Either end's flags
 * apply to both ends. */
static long make_pipe(long uv, long flags)
{
	struct lx_pipe *p;
	int cloexec = (flags & O_CLOEXEC) != 0;
	int32_t fds[2];
	long rfd, wfd;

	if (flags & ~(long)(O_CLOEXEC | O_NONBLOCK))
		return -LX_EINVAL;
	p = ulx_alloc_pages(1);
	if (!p)
		return -LX_ENOMEM;
	rfd = lx_fd_add(LXK_PIPE_R, (uint64_t)(uintptr_t)p, cloexec);
	if (rfd < 0) {
		ulx_free_pages(p, 1);
		return rfd;
	}
	wfd = lx_fd_add(LXK_PIPE_W, (uint64_t)(uintptr_t)p, cloexec);
	if (wfd < 0) {
		lx_close(rfd);                 /* the last entry: frees the pipe */
		return wfd;
	}
	lx_fd_get(rfd)->nonblock = (flags & O_NONBLOCK) != 0;
	lx_fd_get(wfd)->nonblock = (flags & O_NONBLOCK) != 0;
	fds[0] = (int32_t)rfd;
	fds[1] = (int32_t)wfd;
	if (ulx_user_copy_out((uint64_t)uv, fds, sizeof fds) < 0) {
		lx_close(rfd);
		lx_close(wfd);
		return -LX_EFAULT;
	}
	return 0;
}

LX_SYS(pipe)  { return make_pipe(a0, 0); }
LX_SYS(pipe2) { return make_pipe(a0, a1); }
