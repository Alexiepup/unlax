// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * process.c - arch_prctl, uname, prctl and prlimit64.  The thread pointer is the process's
 * FS base; the kernel keeps it per process and reloads it on every switch.
 */
#include "linux.h"

#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003

#define UTS_FIELD 65                 /* struct utsname: six fields */
#define UTS_LEN   (6 * UTS_FIELD)

long lx_arch_prctl(long code, long addr)
{
	uint64_t fs;

	switch (code) {
	case ARCH_SET_FS:
		if (addr < 0 || ulx_proc_set_fs_base((uint64_t)addr) < 0)
			return -LX_EINVAL;
		return 0;
	case ARCH_GET_FS:
		fs = ulx_proc_fs_base();
		if (ulx_user_copy_out((uint64_t)addr, &fs, sizeof(fs)) < 0)
			return -LX_EFAULT;
		return 0;
	default:
		return -LX_EINVAL;
	}
}

long lx_uname(long uaddr)
{
	static const char *const fields[6] = {
		"Linux", "unlax", "6.0.0-unlax", "#1", "x86_64", "(none)",
	};
	char uts[UTS_LEN];

	memset(uts, 0, sizeof(uts));
	for (unsigned i = 0; i < 6; i++) {
		size_t n = strlen(fields[i]);

		if (n >= UTS_FIELD)
			n = UTS_FIELD - 1;
		memcpy(uts + i * UTS_FIELD, fields[i], n);
	}
	if (ulx_user_copy_out((uint64_t)uaddr, uts, sizeof(uts)) < 0)
		return -LX_EFAULT;
	return 0;
}

/* prctl: the options a program sets to name itself or to change process
 * flags this mode does not have.  Naming is accepted and ignored. */
#define PR_SET_DUMPABLE    4
#define PR_SET_NAME       15
#define PR_SET_NO_NEW_PRIVS 38

long lx_prctl(long option)
{
	switch (option) {
	case PR_SET_DUMPABLE:
	case PR_SET_NAME:
	case PR_SET_NO_NEW_PRIVS:
		return 0;
	default:
		return -LX_EINVAL;
	}
}

/* prlimit64: the limits are fixed.  A new limit is accepted and ignored; the
 * old limit reports the fixed value.  Unlisted resources are unlimited. */
#define RLIMIT_STACK   3
#define RLIMIT_NOFILE  7
#define RLIM_INFINITY  (~0ULL)

struct lx_rlimit64 {
	uint64_t cur;
	uint64_t max;
};

long lx_prlimit64(long resource, long uold)
{
	struct lx_rlimit64 lim = { RLIM_INFINITY, RLIM_INFINITY };

	if (resource == RLIMIT_STACK)
		lim.cur = lim.max = 8ULL << 20;
	else if (resource == RLIMIT_NOFILE)
		lim.cur = lim.max = 131;       /* 3 standard streams + FD_MAX */
	if (uold && ulx_user_copy_out((uint64_t)uold, &lim, sizeof(lim)) < 0)
		return -LX_EFAULT;
	return 0;
}

/* getrandom: bytes from the kernel's generator (sys/kern/random.c).  The
 * flags GRND_NONBLOCK and GRND_RANDOM have no effect: the generator never
 * blocks, and it does not distinguish a pool from a stream. */
#define GRND_NONBLOCK 0x1
#define GRND_RANDOM   0x2

long lx_getrandom(long uaddr, long len, long flags)
{
	uint8_t buf[256];
	long done = 0;

	if (len < 0 || (flags & ~(GRND_NONBLOCK | GRND_RANDOM)))
		return -LX_EINVAL;
	while (done < len) {
		size_t n = (size_t)(len - done) < sizeof(buf)
			   ? (size_t)(len - done) : sizeof(buf);

		ulx_random_bytes(buf, n);
		if (ulx_user_copy_out((uint64_t)uaddr + (uint64_t)done, buf, n) < 0)
			return done ? done : -LX_EFAULT;
		done += (long)n;
	}
	memset(buf, 0, sizeof(buf));
	return done;
}
