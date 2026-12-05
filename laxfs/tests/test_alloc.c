// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * test_alloc.c - the allocation group against a bitmap model.
 *
 * A random sequence of allocations, near-hint allocations, frees, and bad
 * frees runs against both the allocator and a plain bitmap. After every
 * step the allocator must pass its own invariant check, its free runs must
 * match the bitmap exactly, and each allocation must pick the run that the
 * allocation policy says it should.
 */
#include <laxfs/alloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) do { \
	if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); \
		if (failures > 20) exit(1); } \
} while (0)

#define NB     1024u
#define BASE   100u

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint64_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return rng_state;
}

/* ---- the bitmap model ---- */

static unsigned char used[NB];	/* 1 = allocated */

static uint64_t model_free_blocks(void)
{
	uint64_t n = 0;

	for (unsigned i = 0; i < NB; i++)
		n += !used[i];
	return n;
}

/* The model's free runs, in position order. Returns how many. */
static uint32_t model_runs(struct laxfs_run *out)
{
	uint32_t n = 0;

	for (unsigned i = 0; i < NB; ) {
		if (used[i]) { i++; continue; }
		unsigned j = i;
		while (j < NB && !used[j])
			j++;
		out[n].start = BASE + i;
		out[n].len = j - i;
		n++;
		i = j;
	}
	return n;
}

static int run_less(struct laxfs_run a, struct laxfs_run b)
{
	if (a.len != b.len)
		return a.len < b.len;
	return a.start < b.start;
}

/* What the policy says a best-fit allocation of want must take. */
static struct laxfs_run expect_best(struct laxfs_run *runs, uint32_t n, uint64_t want)
{
	struct laxfs_run pick = { 0, 0 };
	int have = 0;

	/* Smallest run with len >= want; ties go to the lower start. */
	for (uint32_t i = 0; i < n; i++) {
		if (runs[i].len < want)
			continue;
		if (!have || run_less(runs[i], pick)) {
			pick = runs[i];
			have = 1;
		}
	}
	if (have)
		return pick;
	/* Nothing big enough: the largest run, ties to the higher start. */
	for (uint32_t i = 0; i < n; i++) {
		if (!have || run_less(pick, runs[i])) {
			pick = runs[i];
			have = 1;
		}
	}
	return pick;
}

/* Near-hint policy: first run starting at or after hint that fits, else best fit. */
static struct laxfs_run expect_near(struct laxfs_run *runs, uint32_t n,
				    uint64_t hint, uint64_t want, int *from_pos)
{
	for (uint32_t i = 0; i < n; i++) {
		if (runs[i].start >= hint && runs[i].len >= want) {
			*from_pos = 1;
			return runs[i];
		}
	}
	*from_pos = 0;
	return expect_best(runs, n, want);
}

static void check_model(struct laxfs_ag *ag)
{
	static struct laxfs_run mruns[NB];
	uint32_t mn = model_runs(mruns);

	CHECK(laxfs_ag_check(ag) == LAXFS_OK, "allocator invariant check failed");
	CHECK(ag->free_blocks == model_free_blocks(), "free count %llu, model %llu",
	      (unsigned long long)ag->free_blocks, (unsigned long long)model_free_blocks());
	CHECK(ag->n == mn, "run count %u, model %u", ag->n, mn);
	if (ag->n == mn) {
		for (uint32_t i = 0; i < mn; i++) {
			CHECK(ag->by_pos[i].start == mruns[i].start && ag->by_pos[i].len == mruns[i].len,
			      "run %u differs from model", i);
		}
	}
}

/* ---- allocations we are holding, as runs, for frees ---- */

#define MAX_HELD 4096
static struct laxfs_run held[MAX_HELD];
static uint32_t nheld;

static void hold(uint64_t start, uint64_t len)
{
	CHECK(nheld < MAX_HELD, "too many held runs");
	if (nheld < MAX_HELD)
		held[nheld++] = (struct laxfs_run){ start, len };
}

static void mark(uint64_t start, uint64_t len, int value)
{
	for (uint64_t b = start; b < start + len; b++)
		used[b - BASE] = (unsigned char)value;
}

static int all_marked(uint64_t start, uint64_t len, int value)
{
	for (uint64_t b = start; b < start + len; b++)
		if (used[b - BASE] != value)
			return 0;
	return 1;
}

static int any_marked(uint64_t start, uint64_t len, int value)
{
	for (uint64_t b = start; b < start + len; b++)
		if (used[b - BASE] == value)
			return 1;
	return 0;
}

/* ---- random walk ---- */

static void random_walk(struct laxfs_ag *ag, unsigned steps)
{
	static struct laxfs_run runs[NB];

	for (unsigned s = 0; s < steps; s++) {
		unsigned op = rnd() % 10;

		if (op < 4) {
			/* Best-fit allocation. */
			uint64_t want = 1 + rnd() % 96, start = 0, got = 0;
			uint32_t n = model_runs(runs);
			struct laxfs_run e = expect_best(runs, n, want);
			int rc = laxfs_ag_alloc(ag, want, &start, &got);

			if (n == 0) {
				CHECK(rc == LAXFS_ENOSPC, "full group returned %d", rc);
			} else {
				CHECK(rc == LAXFS_OK, "alloc rc=%d", rc);
				CHECK(start == e.start && got == (want < e.len ? want : e.len),
				      "best fit took [%llu,+%llu), expected [%llu,+%llu) for want %llu",
				      (unsigned long long)start, (unsigned long long)got,
				      (unsigned long long)e.start, (unsigned long long)e.len,
				      (unsigned long long)want);
				CHECK(all_marked(start, got, 0), "allocated busy blocks");
				mark(start, got, 1);
				hold(start, got);
			}
		} else if (op < 6) {
			/* Near-hint allocation. */
			uint64_t want = 1 + rnd() % 64, hint = BASE + rnd() % NB, start = 0, got = 0;
			uint32_t n = model_runs(runs);
			int from_pos = 0;
			struct laxfs_run e = expect_near(runs, n, hint, want, &from_pos);
			int rc = laxfs_ag_alloc_near(ag, hint, want, &start, &got);

			if (n == 0) {
				CHECK(rc == LAXFS_ENOSPC, "full group returned %d", rc);
			} else {
				CHECK(rc == LAXFS_OK, "near alloc rc=%d", rc);
				CHECK(start == e.start && got == (want < e.len ? want : e.len),
				      "near alloc took [%llu,+%llu), expected [%llu,+%llu)",
				      (unsigned long long)start, (unsigned long long)got,
				      (unsigned long long)e.start, (unsigned long long)e.len);
				if (from_pos)
					CHECK(start >= hint, "near alloc ignored its hint");
				CHECK(all_marked(start, got, 0), "allocated busy blocks");
				mark(start, got, 1);
				hold(start, got);
			}
		} else if (op < 9) {
			/* Free a random part of something we hold. */
			if (nheld == 0)
				continue;
			uint32_t k = rnd() % nheld;
			struct laxfs_run h = held[k];
			uint64_t off = rnd() % h.len;
			uint64_t l = 1 + rnd() % (h.len - off);
			uint64_t s = h.start + off;
			int rc;

			CHECK(all_marked(s, l, 1), "held range is not marked allocated");
			rc = laxfs_ag_free(ag, s, l);
			CHECK(rc == LAXFS_OK, "free rc=%d", rc);
			mark(s, l, 0);

			/* Replace the held run with whatever is left of it. */
			held[k] = held[--nheld];
			if (off > 0)
				hold(h.start, off);
			if (off + l < h.len)
				hold(s + l, h.len - off - l);
		} else {
			/* A bad free: any range touching free space must be refused. */
			uint64_t s = BASE + rnd() % NB;
			uint64_t l = 1 + rnd() % 40;
			unsigned before_n = ag->n;

			if (s - BASE + l > NB)
				l = NB - (s - BASE);
			if (any_marked(s, l, 0)) {
				int rc = laxfs_ag_free(ag, s, l);
				CHECK(rc == LAXFS_EINVAL, "free over free space accepted (rc=%d)", rc);
				CHECK(ag->n == before_n, "refused free changed the group");
			}
		}
		check_model(ag);
	}
}

/* ---- fixed cases ---- */

static void test_bad_ranges(void)
{
	static struct laxfs_run p[8], s[8];
	struct laxfs_ag ag;
	uint64_t start, got;

	CHECK(laxfs_ag_init(&ag, 50, 64, p, s, 8) == LAXFS_OK, "init");
	CHECK(laxfs_ag_alloc(&ag, 16, &start, &got) == LAXFS_OK, "alloc");
	CHECK(laxfs_ag_free(&ag, 50, 0) == LAXFS_EINVAL, "zero length");
	CHECK(laxfs_ag_free(&ag, 49, 4) == LAXFS_EINVAL, "starts before the group");
	CHECK(laxfs_ag_free(&ag, 100, 20) == LAXFS_EINVAL, "runs past the group");
	CHECK(laxfs_ag_free(&ag, 50, 16) == LAXFS_OK, "free a whole allocation");
	CHECK(laxfs_ag_free(&ag, 50, 16) == LAXFS_EINVAL, "double free accepted");
	CHECK(laxfs_ag_free(&ag, 66, 8) == LAXFS_EINVAL, "overlap with free space accepted");
	CHECK(laxfs_ag_check(&ag) == LAXFS_OK, "invariants after refused frees");
}

static void test_index_full(void)
{
	/* With room for two runs, a free that cannot merge must fail cleanly. */
	static struct laxfs_run p[2], s[2];
	struct laxfs_ag ag;
	uint64_t st, gt;

	CHECK(laxfs_ag_init(&ag, 0, 40, p, s, 2) == LAXFS_OK, "init");
	for (int i = 0; i < 4; i++)
		CHECK(laxfs_ag_alloc(&ag, 5, &st, &gt) == LAXFS_OK && gt == 5, "alloc %d", i);
	CHECK(laxfs_ag_free(&ag, 0, 5) == LAXFS_OK, "free first");
	CHECK(laxfs_ag_free(&ag, 10, 5) == LAXFS_ENOSPC, "no index room, expected ENOSPC");
	CHECK(laxfs_ag_check(&ag) == LAXFS_OK, "invariants after ENOSPC");
	CHECK(ag.free_blocks == 25, "ENOSPC changed the free count");
}

static void test_exhaust(void)
{
	static struct laxfs_run p[4], s[4];
	struct laxfs_ag ag;
	uint64_t st, gt;

	CHECK(laxfs_ag_init(&ag, 0, 10, p, s, 4) == LAXFS_OK, "init");
	CHECK(laxfs_ag_alloc(&ag, 10, &st, &gt) == LAXFS_OK && st == 0 && gt == 10, "take all");
	CHECK(laxfs_ag_alloc(&ag, 1, &st, &gt) == LAXFS_ENOSPC, "empty group not ENOSPC");
	CHECK(laxfs_ag_alloc(&ag, 0, &st, &gt) == LAXFS_EINVAL, "zero-length alloc accepted");
}

int main(void)
{
	static struct laxfs_run pos[NB + 8], size[NB + 8];
	struct laxfs_ag ag;

	test_bad_ranges();
	test_index_full();
	test_exhaust();

	for (int round = 0; round < 3; round++) {
		memset(used, 0, sizeof(used));
		nheld = 0;
		CHECK(laxfs_ag_init(&ag, BASE, NB, pos, size, NB + 8) == LAXFS_OK, "init");
		check_model(&ag);
		random_walk(&ag, 10000);
	}

	if (failures) {
		fprintf(stderr, "alloc: %d failure(s)\n", failures);
		return 1;
	}
	printf("alloc: ok\n");
	return 0;
}
