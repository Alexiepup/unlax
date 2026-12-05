// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_mem.c - memory calls beyond brk, mmap and mprotect (memory.c).
 *
 * A mapping is resident from the moment it exists and is never paged out,
 * so locking pages changes nothing and succeeds.  A file mapping is a private
 * copy, and the volume is read-only, so nothing can be written back to a file.
 */
#include "linux.h"

#define U __attribute__((unused))
#define LX_CALL(fn) long fn(long a0 U, long a1 U, long a2 U, long a3 U, long a4 U, long a5 U)
#define REFUSE(fn, err) LX_CALL(fn) { return -(err); }

#define PROT_RW       3
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED   2
#define MREMAP_DONTUNMAP 4
#define MS_ASYNC      1
#define MS_INVALIDATE 2
#define MS_SYNC       4
#define MLOCK_ONFAULT 1
#define MCL_CURRENT   1
#define MCL_FUTURE    2
#define MCL_ONFAULT   4

static uint8_t page_buf[LX_PAGE];   /* one page at a time: the kernel runs one call */

/* Whether the page at va is mapped, by reading one byte of it. */
static int page_mapped(uint64_t va)
{
	uint8_t b;

	return ulx_user_copy_in(&b, va, 1) == 0;
}

/* Whether every page of [va, va + len) is mapped. va is page-aligned. */
static int range_mapped(uint64_t va, uint64_t len)
{
	for (uint64_t off = 0; off < len; off += LX_PAGE)
		if (!page_mapped(va + off))
			return 0;
	return 1;
}

static int page_aligned(long addr)
{
	return addr >= 0 && ((uint64_t)addr & (LX_PAGE - 1)) == 0;
}

/* Copy len bytes (page-aligned) from one mapped range to another. */
static int copy_range(uint64_t from, uint64_t to, uint64_t len)
{
	for (uint64_t off = 0; off < len; off += LX_PAGE) {
		if (ulx_user_copy_in(page_buf, from + off, LX_PAGE) < 0)
			return -1;
		if (ulx_user_copy_out(to + off, page_buf, LX_PAGE) < 0)
			return -1;
	}
	return 0;
}

static int ranges_overlap(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
	return a < b + blen && b < a + alen;
}

/* Shrink in place: unmap the tail.  Grow in a new place, copying the old
 * contents, and unmap the old range. */
LX_CALL(lx_mremap)
{
	uint64_t old = (uint64_t)a0, oldsz, newsz;
	long flags = a3, rc;

	if (!page_aligned(a0) || a2 <= 0 || flags & ~(long)(MREMAP_MAYMOVE | MREMAP_FIXED))
		return flags & MREMAP_DONTUNMAP ? -LX_ENOSYS : -LX_EINVAL;
	if ((flags & MREMAP_FIXED) && (!(flags & MREMAP_MAYMOVE) || !page_aligned(a4)))
		return -LX_EINVAL;
	oldsz = ALIGN_UP((uint64_t)a1, LX_PAGE);
	newsz = ALIGN_UP((uint64_t)a2, LX_PAGE);
	if (!range_mapped(old, oldsz))
		return -LX_EFAULT;
	if (!(flags & MREMAP_FIXED) && newsz <= oldsz) {
		if (newsz < oldsz && lx_munmap((long)(old + newsz), (long)(oldsz - newsz)) < 0)
			return -LX_EINVAL;
		return a0;
	}
	if (!(flags & MREMAP_MAYMOVE))
		return -LX_ENOMEM;       /* growing in place is not possible */
	if ((flags & MREMAP_FIXED) && ranges_overlap(old, oldsz, (uint64_t)a4, newsz))
		return -LX_EINVAL;
	rc = lx_mmap((flags & MREMAP_FIXED) ? a4 : 0, (long)newsz, PROT_RW,
		     MAP_PRIVATE | MAP_ANONYMOUS | ((flags & MREMAP_FIXED) ? MAP_FIXED : 0), -1, 0);
	if (rc < 0)
		return rc;
	if (copy_range(old, (uint64_t)rc, oldsz) < 0) {
		lx_munmap(rc, (long)newsz);
		return -LX_EFAULT;
	}
	lx_munmap(a0, (long)oldsz);
	return rc;
}

/* The mapping is private, so there is nothing to write back: a write to the
 * file would change the volume, which is read-only. */
LX_CALL(lx_msync)
{
	if (!page_aligned(a0) || a1 < 0 || (a2 & ~(long)(MS_ASYNC | MS_INVALIDATE | MS_SYNC)))
		return -LX_EINVAL;
	if ((a2 & MS_ASYNC) && (a2 & MS_SYNC))
		return -LX_EINVAL;
	if (!range_mapped((uint64_t)a0, ALIGN_UP((uint64_t)a1, LX_PAGE)))
		return -LX_ENOMEM;
	return -LX_EROFS;
}

/* Every mapped page is resident, so each byte of the vector is 1. */
LX_CALL(lx_mincore)
{
	uint64_t pages, i;
	uint8_t one[64];

	if (!page_aligned(a0) || a1 <= 0)
		return -LX_EINVAL;
	pages = ALIGN_UP((uint64_t)a1, LX_PAGE) / LX_PAGE;
	if (!range_mapped((uint64_t)a0, pages * LX_PAGE))
		return -LX_ENOMEM;
	for (i = 0; i < sizeof one; i++)
		one[i] = 1;
	for (i = 0; i < pages; i += sizeof one) {
		uint64_t n = pages - i < sizeof one ? pages - i : sizeof one;

		if (ulx_user_copy_out((uint64_t)a2 + i, one, n) < 0)
			return -LX_EFAULT;
	}
	return 0;
}

/* Locking succeeds because nothing is paged out: a locked page is one that
 * is already resident. */
static long lock_range(long addr, long len)
{
	if (!page_aligned(addr) || len < 0)
		return -LX_EINVAL;
	if (!range_mapped((uint64_t)addr, ALIGN_UP((uint64_t)len, LX_PAGE)))
		return -LX_ENOMEM;
	return 0;
}

LX_CALL(lx_mlock)
{
	return lock_range(a0, a1);
}

LX_CALL(lx_munlock)
{
	return lock_range(a0, a1);
}

LX_CALL(lx_mlock2)
{
	if (a2 & ~(long)MLOCK_ONFAULT)
		return -LX_EINVAL;
	return lock_range(a0, a1);
}

LX_CALL(lx_mlockall)
{
	if (a0 <= 0 || (a0 & ~(long)(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT)))
		return -LX_EINVAL;
	if (a0 & MCL_ONFAULT && !(a0 & (MCL_CURRENT | MCL_FUTURE)))
		return -LX_EINVAL;
	return 0;
}

LX_CALL(lx_munlockall)
{
	return 0;
}

/* Needs the file each mapping came from, which the mode does not record. */
REFUSE(lx_remap_file_pages, LX_ENOSYS)

/* Memory-backed files need a descriptor kind the fd table does not hold. */
REFUSE(lx_memfd_create, LX_ENOSYS)
REFUSE(lx_memfd_secret, LX_ENOSYS)

/* Sealing and shadow stacks need per-mapping state and CET support. */
REFUSE(lx_mseal, LX_ENOSYS)
REFUSE(lx_map_shadow_stack, LX_ENOSYS)
