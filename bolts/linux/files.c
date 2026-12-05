// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * files.c - read, write, writev and ioctl.  The standard streams go to the
 * console; standard input is empty.  Other descriptors belong to vfs.c.
 */
#include "linux.h"

/* struct iovec: base and length, both 64-bit */
struct lx_iovec {
	uint64_t base;
	uint64_t len;
};

long lx_read(long fd, long uaddr, long count)
{
	if (fd == 0)
		return 0;              /* standard input is empty: end of file */
	return lx_vfs_read(fd, uaddr, count);
}

long lx_write(long fd, long uaddr, long count)
{
	char chunk[128];
	long done = 0;

	if (fd != 1 && fd != 2)
		return -LX_EBADF;
	if (count < 0)
		return -LX_EINVAL;
	while (done < count) {
		size_t n = (size_t)(count - done) < sizeof(chunk)
			   ? (size_t)(count - done) : sizeof(chunk);

		if (ulx_user_copy_in(chunk, (uint64_t)uaddr + (uint64_t)done, n) < 0)
			return done ? done : -LX_EFAULT;
		ulx_console_write(chunk, n);
		done += (long)n;
	}
	return done;
}

long lx_writev(long fd, long uiov, long iovcnt)
{
	long total = 0;

	if (iovcnt < 0 || iovcnt > 1024)
		return -LX_EINVAL;
	for (long i = 0; i < iovcnt; i++) {
		struct lx_iovec v;
		long r;

		if (ulx_user_copy_in(&v, (uint64_t)uiov + (uint64_t)i * sizeof(v), sizeof(v)) < 0)
			return total ? total : -LX_EFAULT;
		if (v.len > (uint64_t)0x7fffffff)
			return -LX_EINVAL;
		r = lx_write(fd, (long)v.base, (long)v.len);
		if (r < 0)
			return total ? total : r;
		total += r;
		if ((uint64_t)r < v.len)
			break;
	}
	return total;
}

/* There are no terminals, so every terminal control request is refused. */
long lx_ioctl(long fd, long req, long arg)
{
	(void)fd; (void)req; (void)arg;
	return -LX_ENOTTY;
}
