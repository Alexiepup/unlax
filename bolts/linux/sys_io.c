// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_io.c - vectored and positional I/O, sendfile, poll and select, and the
 * calls that need descriptor kinds other than files.
 *
 * Descriptors 0, 1 and 2 are the console (0 is empty).  Every other
 * descriptor is a volume file, which is read-only, so a write to it is
 * -EROFS.  Pipes, eventfd, epoll and the like need a descriptor kind the fd
 * table in vfs.c does not hold, so those calls are refused.
 */
#include "linux.h"

#define U __attribute__((unused))
#define LX_CALL(fn) long fn(long a0 U, long a1 U, long a2 U, long a3 U, long a4 U, long a5 U)
#define REFUSE(fn, err) LX_CALL(fn) { return -(err); }

#ifndef LX_ESPIPE
#define LX_ESPIPE 29
#endif

#define PROT_RW       3
#define MAP_PRIVATE   0x02
#define MAP_ANONYMOUS 0x20
#define F_GETFD       1
#define IOV_MAX       1024
#define FD_LIMIT      1024
#define NS_PER_SEC    1000000000ULL
#define NS_PER_TICK   10000000ULL
#define MAX_SECS      (1ULL << 30)
#define SLEEP_KEY     1ULL
#define POLLIN        0x001
#define POLLOUT       0x004
#define POLLNVAL      0x020
#define FDSET_WORDS   (FD_LIMIT / 64)
#define CLOSE_RANGE_UNSHARE 2
#define CLOSE_RANGE_CLOEXEC 4

/* struct iovec and struct pollfd on x86_64 */
struct iov {
	uint64_t base;
	uint64_t len;
};
struct pfd {
	int32_t fd;
	int16_t events;
	int16_t revents;
};

static uint8_t chunk[LX_PAGE];          /* one page at a time: one call runs at once */
static struct pfd pfds[IOV_MAX];
static uint64_t rset[FDSET_WORDS], wset[FDSET_WORDS], eset[FDSET_WORDS];

/* Whether fd is an open descriptor: F_GETFD answers for every open one. */
static int fd_open(long fd)
{
	return lx_fcntl(fd, F_GETFD, 0) == 0;
}

/* Sleep for ticks ticks; -1 never returns, since nothing wakes a wait. */
static void block_for(long ticks)
{
	if (ticks < 0)
		ulx_proc_wait(SLEEP_KEY, 0);
	else if (ticks > 0)
		ulx_proc_wait(SLEEP_KEY, ulx_ticks() + (uint64_t)ticks);
}

static uint64_t ticks_for_ns(uint64_t secs, uint64_t ns)
{
	uint64_t total = (secs > MAX_SECS ? MAX_SECS : secs) * NS_PER_SEC + ns;

	return (total + NS_PER_TICK - 1) / NS_PER_TICK;
}

/* A scratch page of user memory, for the calls that must go through user
 * copies.  Returns 0 if none is left. */
static uint64_t scratch_map(void)
{
	long va = lx_mmap(0, (long)LX_PAGE, PROT_RW, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	return va < 0 ? 0 : (uint64_t)va;
}

/* A write to fd: the console takes none of these, and a file is read-only. */
static long write_refused(long fd)
{
	if (fd == 1 || fd == 2)
		return -LX_ESPIPE;     /* positioned writes to the console */
	if (fd == 0 || !fd_open(fd))
		return -LX_EBADF;
	return -LX_EROFS;
}

/* readv (at == 0) or preadv at pos.  Each vector is one read; a short read
 * ends the call. */
static long read_vec(long fd, long uiov, long iovcnt, int at, long pos)
{
	long total = 0;

	if (iovcnt < 0 || iovcnt > IOV_MAX)
		return -LX_EINVAL;
	for (long i = 0; i < iovcnt; i++) {
		struct iov v;
		long r;

		if (ulx_user_copy_in(&v, (uint64_t)uiov + (uint64_t)i * sizeof v, sizeof v) < 0)
			return total ? total : -LX_EFAULT;
		if (v.len > 0x7fffffffULL)
			return -LX_EINVAL;
		r = at ? lx_vfs_pread(fd, (long)v.base, (long)v.len, pos + total)
		       : lx_read(fd, (long)v.base, (long)v.len);
		if (r < 0)
			return total ? total : r;
		total += r;
		if ((uint64_t)r < v.len)
			break;
	}
	return total;
}

LX_CALL(lx_readv)
{
	return read_vec(a0, a1, a2, 0, 0);
}

/* The position is two halves: pos_l in a3, pos_h in a4. */
static long vec_position(long lo, long hi)
{
	return (long)((uint64_t)(uint32_t)lo | ((uint64_t)(uint32_t)hi << 32));
}

LX_CALL(lx_preadv)
{
	long pos = vec_position(a3, a4);

	if (pos < 0)
		return -LX_EINVAL;
	return read_vec(a0, a1, a2, 1, pos);
}

/* A position of -1 means the file's own offset, as in readv. */
LX_CALL(lx_preadv2)
{
	long pos = vec_position(a3, a4);

	if (pos == -1)
		return read_vec(a0, a1, a2, 0, 0);
	if (pos < 0)
		return -LX_EINVAL;
	return read_vec(a0, a1, a2, 1, pos);
}

LX_CALL(lx_pwrite64)
{
	return write_refused(a0);
}

LX_CALL(lx_pwritev)
{
	return write_refused(a0);
}

LX_CALL(lx_pwritev2)
{
	return write_refused(a0);
}

/* The source is read through a scratch page and the bytes go to the console.
 * Only a console descriptor can be the destination. */
LX_CALL(lx_sendfile)
{
	int64_t off = 0;
	uint64_t va;
	long total = 0;

	if (a0 != 1 && a0 != 2)
		return -LX_EBADF;      /* the destination must be writable: the console */
	if (!fd_open(a1))
		return -LX_EBADF;
	if (a1 == 0 || a3 < 0)
		return -LX_EINVAL;
	if (a2 && ulx_user_copy_in(&off, (uint64_t)a2, sizeof off) < 0)
		return -LX_EFAULT;
	va = scratch_map();
	if (!va)
		return -LX_ENOMEM;
	while (total < a3) {
		long want = a3 - total < (long)LX_PAGE ? a3 - total : (long)LX_PAGE;
		long r = a2 ? lx_vfs_pread(a1, (long)va, want, off + total)
			    : lx_read(a1, (long)va, want);

		if (r <= 0) {
			if (r < 0 && total == 0) {
				lx_munmap((long)va, (long)LX_PAGE);
				return r;
			}
			break;
		}
		if (ulx_user_copy_in(chunk, va, (size_t)r) < 0)
			break;
		ulx_console_write(chunk, (size_t)r);
		total += r;
	}
	lx_munmap((long)va, (long)LX_PAGE);
	off += total;
	if (a2 && ulx_user_copy_out((uint64_t)a2, &off, sizeof off) < 0)
		return -LX_EFAULT;
	return total;
}

/* The destination must be open for writing, and no file is. */
REFUSE(lx_copy_file_range, LX_EBADF)

/* Neither end is a pipe, since there are no pipes. */
REFUSE(lx_splice, LX_EINVAL)
REFUSE(lx_tee, LX_EINVAL)
REFUSE(lx_vmsplice, LX_EBADF)

/* Pipes are a descriptor kind the fd table does not hold. */
REFUSE(lx_pipe, LX_ENOSYS)
REFUSE(lx_pipe2, LX_ENOSYS)

/* Readiness: stdin is always at end of file (readable), stdout and stderr
 * always take output, and an open file is readable.  Nothing is ever
 * writable on the volume. */
static int readable(long fd)
{
	return fd == 0 || (fd > 2 && fd_open(fd));
}

static int writable(long fd)
{
	return fd == 1 || fd == 2;
}

/* Sleep until something is ready, if the call waits at all.  ticks: -1 is
 * forever, 0 is not at all. */
static long wait_or_return(long count, long ticks)
{
	if (count == 0)
		block_for(ticks);
	return count;
}

static short poll_mask(long fd, short events)
{
	short m = 0;

	if (fd < 0)
		return 0;
	if (fd > 2 && !fd_open(fd))
		return POLLNVAL;
	if ((events & POLLIN) && readable(fd))
		m |= POLLIN;
	if ((events & POLLOUT) && writable(fd))
		m |= POLLOUT;
	return m;
}

static long poll_fds(uint64_t ufds, long n, long ticks)
{
	long count = 0;

	if (n < 0 || n > IOV_MAX)
		return -LX_EINVAL;
	if (n && ulx_user_copy_in(pfds, ufds, (size_t)n * sizeof pfds[0]) < 0)
		return -LX_EFAULT;
	for (long i = 0; i < n; i++) {
		pfds[i].revents = poll_mask(pfds[i].fd, pfds[i].events);
		if (pfds[i].revents)
			count++;
	}
	if (n && ulx_user_copy_out(ufds, pfds, (size_t)n * sizeof pfds[0]) < 0)
		return -LX_EFAULT;
	return wait_or_return(count, ticks);
}

/* poll: timeout in milliseconds, negative for forever. */
LX_CALL(lx_poll)
{
	long ticks = a2 < 0 ? -1 : (long)(((uint64_t)a2 + 9) / 10);

	return poll_fds((uint64_t)a0, a1, ticks);
}

LX_CALL(lx_ppoll)
{
	int64_t ts[2];
	long ticks = -1;

	if (a2) {
		if (ulx_user_copy_in(ts, (uint64_t)a2, sizeof ts) < 0)
			return -LX_EFAULT;
		if (ts[0] < 0 || ts[1] < 0 || ts[1] >= (int64_t)NS_PER_SEC)
			return -LX_EINVAL;
		ticks = (long)ticks_for_ns((uint64_t)ts[0], (uint64_t)ts[1]);
	}
	return poll_fds((uint64_t)a0, a1, ticks);
}

/* Read a select timeout (struct timeval if usec, else timespec) into ticks. */
static long timeout_ticks(uint64_t uaddr, int usec, long *ticks)
{
	int64_t t[2];

	*ticks = -1;
	if (!uaddr)
		return 0;
	if (ulx_user_copy_in(t, uaddr, sizeof t) < 0)
		return -LX_EFAULT;
	if (t[0] < 0 || t[1] < 0)
		return -LX_EINVAL;
	if (usec ? t[1] >= 1000000 : t[1] >= (int64_t)NS_PER_SEC)
		return -LX_EINVAL;
	*ticks = (long)ticks_for_ns((uint64_t)t[0], (uint64_t)(usec ? t[1] * 1000 : t[1]));
	return 0;
}

static int fdset_get(const uint64_t *set, long fd)
{
	return (set[fd / 64] >> (fd % 64)) & 1;
}

static void fdset_put(uint64_t *set, long fd, int on)
{
	if (on)
		set[fd / 64] |= 1ULL << (fd % 64);
	else
		set[fd / 64] &= ~(1ULL << (fd % 64));
}

/* Copy one set in (if the pointer is not NULL), and back out after. */
static int fdset_in(uint64_t uaddr, uint64_t *set, size_t words)
{
	return uaddr == 0 || ulx_user_copy_in(set, uaddr, words * 8) == 0;
}

static int fdset_out(uint64_t uaddr, const uint64_t *set, size_t words)
{
	return uaddr == 0 || ulx_user_copy_out(uaddr, set, words * 8) == 0;
}

static long select_fds(long n, uint64_t ur, uint64_t uw, uint64_t ue, long ticks)
{
	size_t words = (size_t)(n + 63) / 64;
	long count = 0;

	if (n < 0 || n > FD_LIMIT)
		return -LX_EINVAL;
	if (!fdset_in(ur, rset, words) || !fdset_in(uw, wset, words) || !fdset_in(ue, eset, words))
		return -LX_EFAULT;
	for (long fd = 0; fd < n; fd++) {
		int r = ur && fdset_get(rset, fd), w = uw && fdset_get(wset, fd);
		long ready_r, ready_w;

		if (!r && !w && !(ue && fdset_get(eset, fd)))
			continue;
		if (fd > 2 && !fd_open(fd))
			return -LX_EBADF;
		ready_r = r && readable(fd);
		ready_w = w && writable(fd);
		if (ur)
			fdset_put(rset, fd, ready_r);
		if (uw)
			fdset_put(wset, fd, ready_w);
		if (ue)
			fdset_put(eset, fd, 0);
		count += ready_r + ready_w;
	}
	if (!fdset_out(ur, rset, words) || !fdset_out(uw, wset, words) || !fdset_out(ue, eset, words))
		return -LX_EFAULT;
	return wait_or_return(count, ticks);
}

LX_CALL(lx_select)
{
	long ticks;
	long err = timeout_ticks((uint64_t)a4, 1, &ticks);

	if (err)
		return err;
	return select_fds(a0, (uint64_t)a1, (uint64_t)a2, (uint64_t)a3, ticks);
}

/* The signal mask is not applied: no signal is ever delivered. */
LX_CALL(lx_pselect6)
{
	long ticks;
	long err = timeout_ticks((uint64_t)a4, 0, &ticks);

	if (err)
		return err;
	return select_fds(a0, (uint64_t)a1, (uint64_t)a2, (uint64_t)a3, ticks);
}

/* close_range: closes each open descriptor in the range.  The unshare and
 * close-on-exec options need the fd table to be private, which it is not. */
LX_CALL(lx_close_range)
{
	uint32_t first = (uint32_t)a0, last = (uint32_t)a1;

	if (a2 & ~(long)(CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC))
		return -LX_EINVAL;
	if (first > last)
		return -LX_EINVAL;
	if (a2)
		return -LX_ENOSYS;
	for (uint64_t fd = first; fd <= last && fd < FD_LIMIT; fd++)
		lx_close((long)fd);
	return 0;
}

/* Advice: accepted for an open file, and it changes nothing. */
LX_CALL(lx_fadvise64)
{
	if (!fd_open(a0))
		return -LX_EBADF;
	if (a3 < 0 || a3 > 5)
		return -LX_EINVAL;
	return 0;
}

LX_CALL(lx_readahead)
{
	if (a0 <= 2)
		return -LX_EINVAL;     /* not a regular file */
	if (!fd_open(a0))
		return -LX_EBADF;
	return 0;
}

/* Asynchronous I/O: no context can be created, so no context is valid. */
REFUSE(lx_io_setup, LX_ENOSYS)
REFUSE(lx_io_destroy, LX_EINVAL)
REFUSE(lx_io_getevents, LX_EINVAL)
REFUSE(lx_io_pgetevents, LX_EINVAL)
REFUSE(lx_io_submit, LX_EINVAL)
REFUSE(lx_io_cancel, LX_EINVAL)

/* epoll, eventfd and signalfd: descriptor kinds the fd table does not hold. */
REFUSE(lx_epoll_create, LX_ENOSYS)
REFUSE(lx_epoll_ctl, LX_ENOSYS)
REFUSE(lx_epoll_ctl_old, LX_ENOSYS)
REFUSE(lx_epoll_wait, LX_ENOSYS)
REFUSE(lx_epoll_wait_old, LX_ENOSYS)
REFUSE(lx_epoll_pwait, LX_ENOSYS)
REFUSE(lx_epoll_pwait2, LX_ENOSYS)
REFUSE(lx_eventfd, LX_ENOSYS)
REFUSE(lx_eventfd2, LX_ENOSYS)
REFUSE(lx_signalfd, LX_ENOSYS)
REFUSE(lx_signalfd4, LX_ENOSYS)

/* dup and dup2 need the fd table in vfs.c to copy an entry, and it has no
 * such helper, so they are refused. */
REFUSE(lx_dup, LX_ENOSYS)
REFUSE(lx_dup2, LX_ENOSYS)
REFUSE(lx_dup3, LX_ENOSYS)
