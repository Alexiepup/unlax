/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * alloc.h - free-space allocator for one allocation group (DESIGN.md 6.7, 9).
 *
 * The group keeps its free runs in two indexes that always describe the
 * same runs: by position (sorted by start, for "near this hint") and by
 * size (sorted by length then start, for best fit). Storage is supplied by
 * the caller, so the core never allocates memory.
 *
 * This is the model the B-trees will follow. Here the indexes are sorted
 * arrays, which is simple to check; the on-disk trees replace them later.
 */
#ifndef LAXFS_ALLOC_H
#define LAXFS_ALLOC_H

#include <stdint.h>
#include <laxfs/format.h>

struct laxfs_run {
	uint64_t start;		/* first block */
	uint64_t len;		/* blocks, always > 0 in an index */
};

struct laxfs_ag {
	uint64_t base;		/* first block this group manages */
	uint64_t nblocks;	/* blocks it manages */
	uint64_t free_blocks;	/* sum of the free runs */
	struct laxfs_run *by_pos;   /* sorted by start */
	struct laxfs_run *by_size;  /* sorted by (len, start) */
	uint32_t cap;		/* room for this many runs in each index */
	uint32_t n;		/* runs in use */
};

/*
 * Start with one free run covering [base, base + nblocks). The two arrays
 * must each hold at least cap entries.
 */
int laxfs_ag_init(struct laxfs_ag *ag, uint64_t base, uint64_t nblocks,
		  struct laxfs_run *by_pos, struct laxfs_run *by_size, uint32_t cap);

/*
 * Best fit: take the smallest free run of at least want blocks, from its
 * front. If no run is that large, take the largest run whole, so *got may
 * be less than want. Returns LAXFS_ENOSPC if nothing is free.
 */
int laxfs_ag_alloc(struct laxfs_ag *ag, uint64_t want, uint64_t *start, uint64_t *got);

/*
 * Like laxfs_ag_alloc, but first look for a run of at least want blocks
 * that starts at or after hint (the file's last extent, say). Falls back to
 * best fit when there is none.
 */
int laxfs_ag_alloc_near(struct laxfs_ag *ag, uint64_t hint, uint64_t want,
			uint64_t *start, uint64_t *got);

/*
 * Return [start, start + len) to the free space, merging with neighbours.
 * The range must lie inside the group and must currently be allocated: a
 * range that overlaps free space is refused with LAXFS_EINVAL (a double
 * free).
 */
int laxfs_ag_free(struct laxfs_ag *ag, uint64_t start, uint64_t len);

/*
 * Check every invariant: runs sorted, non-empty, non-adjacent (merged),
 * inside the group, totals match, and both indexes hold the same runs.
 * Returns LAXFS_OK or LAXFS_EBADFMT.
 */
int laxfs_ag_check(const struct laxfs_ag *ag);

#endif
