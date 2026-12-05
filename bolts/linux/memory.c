// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * memory.c - brk and mmap.
 *
 * brk grows one heap from BRK_BASE.  mmap hands out anonymous, zeroed pages
 * from MMAP_BASE upward, or at the address asked for with MAP_FIXED.  The
 * process's break and mmap cursor live in the mode's per-process state
 * (ulx_proc_state()), set up on first use.
 *
 * Protections are not enforced: mprotect succeeds, and every mapped page is
 * readable, writable and executable, as it is for native processes.
 */
#include "linux.h"

#define MAP_FIXED      0x10
#define MAP_ANONYMOUS  0x20

/* The address-space layout this mode chooses (it is not the Linux layout). */
#define BRK_BASE    0x0000010000000000ULL   /* heap starts here          */
#define MMAP_BASE   0x0000200000000000ULL   /* anonymous maps start here */
#define MMAP_LIMIT  0x00007e0000000000ULL   /* and must stay below this  */
#define MMAP_MAX    (1ULL << 32)            /* largest single mapping    */

/* indices into the mode's per-process state */
#define ST_BRK    0
#define ST_MMAP   1
#define ST_INIT   2

static void state_init(uint64_t *st)
{
	if (!st[ST_INIT]) {
		st[ST_BRK] = BRK_BASE;
		st[ST_MMAP] = MMAP_BASE;
		st[ST_INIT] = 1;
	}
}

long lx_brk(long req)
{
	uint64_t *st = ulx_proc_state();
	uint64_t cur;

	state_init(st);
	cur = st[ST_BRK];
	if (req == 0 || (uint64_t)req < BRK_BASE || (uint64_t)req >= MMAP_BASE)
		return (long)cur;
	if ((uint64_t)req > cur &&
	    ulx_user_map_zero(cur, (uint64_t)req - cur) < 0)
		return (long)cur;      /* could not grow: the old break stays */
	st[ST_BRK] = (uint64_t)req;
	return req;
}

long lx_mmap(long addr, long len, long prot, long flags, long fd, long off)
{
	uint64_t *st = ulx_proc_state();
	uint64_t va, size;

	(void)prot; (void)fd; (void)off;
	state_init(st);
	if (!(flags & MAP_ANONYMOUS))
		return -LX_ENODEV;     /* no files to map */
	if (len <= 0 || (uint64_t)len > MMAP_MAX)
		return -LX_EINVAL;
	size = ALIGN_UP((uint64_t)len, LX_PAGE);

	if (flags & MAP_FIXED) {
		if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)))
			return -LX_EINVAL;
		va = (uint64_t)addr;
		if (ulx_user_unmap(va, size) < 0)  /* replace what is there */
			return -LX_EINVAL;
	} else {
		va = st[ST_MMAP];
		if (va + size > MMAP_LIMIT)
			return -LX_ENOMEM;
		st[ST_MMAP] = va + size;
	}
	if (ulx_user_map_zero(va, size) < 0)
		return -LX_ENOMEM;
	return (long)va;
}

long lx_munmap(long addr, long len)
{
	if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)) || len <= 0)
		return -LX_EINVAL;
	if (ulx_user_unmap((uint64_t)addr, ALIGN_UP((uint64_t)len, LX_PAGE)) < 0)
		return -LX_EINVAL;
	return 0;
}

long lx_mprotect(long addr, long len, long prot)
{
	(void)addr; (void)len; (void)prot;
	return 0;
}
