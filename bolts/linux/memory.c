// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * memory.c - brk and mmap.
 *
 * brk grows one heap from BRK_BASE.  mmap hands out anonymous, zeroed pages
 * from MMAP_BASE upward, or at the address asked for with MAP_FIXED.  The
 * process's break and mmap cursor live in the block every thread of the
 * process shares (lx_mm()), set up on first use.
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

static void state_init(struct lx_mm *m)
{
	if (!m->init) {
		m->brk = BRK_BASE;
		m->mmap = MMAP_BASE;
		m->init = 1;
	}
}

long lx_brk(long req)
{
	struct lx_mm *m = lx_mm();
	uint64_t cur;

	if (!m)
		return -LX_ENOMEM;
	state_init(m);
	cur = m->brk;
	if (req == 0 || (uint64_t)req < BRK_BASE || (uint64_t)req >= MMAP_BASE)
		return (long)cur;
	if ((uint64_t)req > cur &&
	    ulx_user_map_zero(cur, (uint64_t)req - cur) < 0)
		return (long)cur;      /* could not grow: the old break stays */
	m->brk = (uint64_t)req;
	return req;
}

long lx_mmap(long addr, long len, long prot, long flags, long fd, long off)
{
	struct lx_mm *m = lx_mm();
	uint64_t va, size;
	int anon = (flags & MAP_ANONYMOUS) != 0;
	long rc;

	(void)prot;
	if (!m)
		return -LX_ENOMEM;
	state_init(m);
	if (len <= 0 || (uint64_t)len > MMAP_MAX)
		return -LX_EINVAL;
	/* A file mapping is private: its pages are a copy of the file, read
	 * from the volume at once, and page-aligned in the file. */
	if (!anon && (fd < 0 || off < 0 || (off & (LX_PAGE - 1))))
		return -LX_EINVAL;
	size = ALIGN_UP((uint64_t)len, LX_PAGE);

	if (flags & MAP_FIXED) {
		if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)))
			return -LX_EINVAL;
		va = (uint64_t)addr;
		if (ulx_user_unmap(va, size) < 0)  /* replace what is there */
			return -LX_EINVAL;
	} else {
		va = m->mmap;
		if (va + size > MMAP_LIMIT)
			return -LX_ENOMEM;
		m->mmap = va + size;
	}
	if (ulx_user_map_zero(va, size) < 0)
		return -LX_ENOMEM;
	if (anon)
		return (long)va;

	/* Bytes past the end of the file stay zero. */
	rc = lx_vfs_pread(fd, (long)va, (long)len, off);
	if (rc < 0) {
		ulx_user_unmap(va, size);
		return rc;
	}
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

/* Advice about paging is accepted and ignored: pages are never swapped, and
 * the zeroed pages of an anonymous map are not reclaimed early. */
long lx_madvise(long addr, long len, long advice)
{
	(void)len; (void)advice;
	if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)))
		return -LX_EINVAL;
	return 0;
}
