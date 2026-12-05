// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * alloc.c - free-space allocator for one allocation group.
 *
 * Both indexes are kept sorted. Every change goes through pos_* and size_*
 * helpers so the two indexes always describe the same runs.
 */
#include <laxfs/port.h>
#include <laxfs/alloc.h>

static int size_less(struct laxfs_run a, struct laxfs_run b)
{
	if (a.len != b.len)
		return a.len < b.len;
	return a.start < b.start;
}

/* First index in by_pos whose start is >= start. */
static uint32_t pos_lower(const struct laxfs_ag *ag, uint64_t start)
{
	uint32_t lo = 0, hi = ag->n;

	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;

		if (ag->by_pos[mid].start < start)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/* First index in by_size whose key is >= key. */
static uint32_t size_lower(const struct laxfs_ag *ag, struct laxfs_run key)
{
	uint32_t lo = 0, hi = ag->n;

	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;

		if (size_less(ag->by_size[mid], key))
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/* Insert r into both indexes. The caller has checked there is room. */
static void runs_insert(struct laxfs_ag *ag, struct laxfs_run r)
{
	uint32_t i = pos_lower(ag, r.start);
	uint32_t j = size_lower(ag, r);

	memmove(&ag->by_pos[i + 1], &ag->by_pos[i], (ag->n - i) * sizeof(r));
	ag->by_pos[i] = r;
	memmove(&ag->by_size[j + 1], &ag->by_size[j], (ag->n - j) * sizeof(r));
	ag->by_size[j] = r;
	ag->n++;
}

/* Remove the run with this start (and its length) from both indexes. */
static void runs_remove(struct laxfs_ag *ag, struct laxfs_run r)
{
	uint32_t i = pos_lower(ag, r.start);
	uint32_t j = size_lower(ag, r);

	memmove(&ag->by_pos[i], &ag->by_pos[i + 1], (ag->n - i - 1) * sizeof(r));
	memmove(&ag->by_size[j], &ag->by_size[j + 1], (ag->n - j - 1) * sizeof(r));
	ag->n--;
}

int laxfs_ag_init(struct laxfs_ag *ag, uint64_t base, uint64_t nblocks,
		  struct laxfs_run *by_pos, struct laxfs_run *by_size, uint32_t cap)
{
	if (!ag || !by_pos || !by_size || nblocks == 0 || cap == 0)
		return LAXFS_EINVAL;
	if (base + nblocks < base)
		return LAXFS_EINVAL;
	ag->base = base;
	ag->nblocks = nblocks;
	ag->free_blocks = nblocks;
	ag->by_pos = by_pos;
	ag->by_size = by_size;
	ag->cap = cap;
	ag->n = 0;
	runs_insert(ag, (struct laxfs_run){ base, nblocks });
	return LAXFS_OK;
}

/* Take want blocks (at most) from the front of run r, which is in the indexes. */
static void take_front(struct laxfs_ag *ag, struct laxfs_run r, uint64_t want,
		       uint64_t *start, uint64_t *got)
{
	uint64_t take = want < r.len ? want : r.len;

	runs_remove(ag, r);
	if (r.len > take)
		runs_insert(ag, (struct laxfs_run){ r.start + take, r.len - take });
	*start = r.start;
	*got = take;
	ag->free_blocks -= take;
}

int laxfs_ag_alloc(struct laxfs_ag *ag, uint64_t want, uint64_t *start, uint64_t *got)
{
	uint32_t i;

	if (!ag || !start || !got || want == 0)
		return LAXFS_EINVAL;
	if (ag->n == 0)
		return LAXFS_ENOSPC;

	/* Smallest run with len >= want: the first one at or after (want, 0). */
	i = size_lower(ag, (struct laxfs_run){ 0, want });
	if (i == ag->n)
		i = ag->n - 1;		/* none big enough: take the largest */
	take_front(ag, ag->by_size[i], want, start, got);
	return LAXFS_OK;
}

int laxfs_ag_alloc_near(struct laxfs_ag *ag, uint64_t hint, uint64_t want,
			uint64_t *start, uint64_t *got)
{
	uint32_t i;

	if (!ag || !start || !got || want == 0)
		return LAXFS_EINVAL;
	for (i = pos_lower(ag, hint); i < ag->n; i++) {
		if (ag->by_pos[i].len >= want) {
			take_front(ag, ag->by_pos[i], want, start, got);
			return LAXFS_OK;
		}
	}
	return laxfs_ag_alloc(ag, want, start, got);
}

int laxfs_ag_free(struct laxfs_ag *ag, uint64_t start, uint64_t len)
{
	uint32_t i;
	int left, right;
	struct laxfs_run merged, prev = { 0, 0 }, next = { 0, 0 };

	if (!ag || len == 0)
		return LAXFS_EINVAL;
	if (start < ag->base || start - ag->base > ag->nblocks ||
	    len > ag->nblocks - (start - ag->base))
		return LAXFS_EINVAL;

	i = pos_lower(ag, start);
	/* The range must not touch free space: check both neighbours. */
	if (i > 0 && ag->by_pos[i - 1].start + ag->by_pos[i - 1].len > start)
		return LAXFS_EINVAL;
	if (i < ag->n && start + len > ag->by_pos[i].start)
		return LAXFS_EINVAL;

	left = i > 0 && ag->by_pos[i - 1].start + ag->by_pos[i - 1].len == start;
	right = i < ag->n && start + len == ag->by_pos[i].start;
	if (!left && !right && ag->n >= ag->cap)
		return LAXFS_ENOSPC;	/* no index room for one more run */

	merged = (struct laxfs_run){ start, len };
	/* Capture the neighbours before removing anything: removal shifts indexes. */
	if (left) {
		prev = ag->by_pos[i - 1];
		merged.start = prev.start;
		merged.len += prev.len;
	}
	if (right) {
		next = ag->by_pos[i];
		merged.len += next.len;
	}
	if (left)
		runs_remove(ag, prev);
	if (right)
		runs_remove(ag, next);
	runs_insert(ag, merged);
	ag->free_blocks += len;
	return LAXFS_OK;
}

int laxfs_ag_check(const struct laxfs_ag *ag)
{
	uint64_t total = 0;
	uint64_t prev_end = ag->base;

	if (!ag || ag->n > ag->cap)
		return LAXFS_EBADFMT;
	for (uint32_t i = 0; i < ag->n; i++) {
		struct laxfs_run r = ag->by_pos[i];

		if (r.len == 0 || r.start < prev_end)
			return LAXFS_EBADFMT;
		/* Adjacent runs must have been merged, so there is a real gap. */
		if (i > 0 && r.start == prev_end)
			return LAXFS_EBADFMT;
		if (r.start > ag->base + ag->nblocks || r.len > ag->base + ag->nblocks - r.start)
			return LAXFS_EBADFMT;
		prev_end = r.start + r.len;
		total += r.len;
	}
	if (total != ag->free_blocks)
		return LAXFS_EBADFMT;
	for (uint32_t i = 1; i < ag->n; i++) {
		if (!size_less(ag->by_size[i - 1], ag->by_size[i]))
			return LAXFS_EBADFMT;
	}
	/* Same set of runs: each size entry must appear in the position index. */
	for (uint32_t j = 0; j < ag->n; j++) {
		struct laxfs_run s = ag->by_size[j];
		uint32_t i = pos_lower(ag, s.start);

		if (i >= ag->n || ag->by_pos[i].start != s.start || ag->by_pos[i].len != s.len)
			return LAXFS_EBADFMT;
	}
	return LAXFS_OK;
}
