// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * tree_build.c - bottom-up B-tree builder (tree_build.h).
 *
 * Leaves are filled greedily with consecutive items. Each leaf's first key
 * and address then become one item of the level above, and so on until a
 * single node is left, which is the root.
 */
#include <stdlib.h>
#include <laxfs/port.h>
#include "tree_build.h"

/* Slots per node are capped so the local arrays below stay small. */
#define MAX_NODE_ITEMS 512

struct entry {
	struct laxfs_key key;
	uint64_t addr;
};

struct vec {
	struct entry *e;
	size_t n, cap;
};

static int vec_push(struct vec *v, const struct laxfs_key *key, uint64_t addr)
{
	if (v->n == v->cap) {
		size_t cap = v->cap ? v->cap * 2 : 64;
		struct entry *e = realloc(v->e, cap * sizeof(*e));

		if (!e)
			return LAXFS_ENOMEM;
		v->e = e;
		v->cap = cap;
	}
	v->e[v->n].key = *key;
	v->e[v->n].addr = addr;
	v->n++;
	return LAXFS_OK;
}

/* Write one node at level holding n items, and record it in out. */
static int flush(const struct laxfs_builder *b, int level,
		 const struct laxfs_key *keys, const uint8_t *const *vals,
		 const uint16_t *vlens, unsigned n, struct vec *out)
{
	uint8_t node[LAXFS_NODE_SIZE];
	struct laxfs_node_hdr h;
	struct laxfs_key first = { 0, 0, 0 };
	uint64_t addr;
	int ret;

	addr = b->alloc(b->ctx, LAXFS_NODE_SIZE);
	if (!addr)
		return LAXFS_ENOSPC;
	if (n)
		first = keys[0];

	memset(&h, 0, sizeof(h));
	h.generation = b->generation;
	h.logical_addr = addr;
	h.tree_id = b->tree_id;
	h.level = (uint16_t)level;
	memcpy(h.fsid, b->fsid, LAXFS_FSID_LEN);

	ret = laxfs_node_put(node, sizeof(node), &h, keys, vals, vlens, n);
	if (ret)
		return ret;
	ret = b->write(b->ctx, addr, node, sizeof(node));
	if (ret)
		return ret;
	return vec_push(out, &first, addr);
}

static int build_leaves(const struct laxfs_builder *b,
			const struct laxfs_item_in *items, size_t n,
			struct vec *out)
{
	struct laxfs_key keys[MAX_NODE_ITEMS];
	const uint8_t *vals[MAX_NODE_ITEMS];
	uint16_t vlens[MAX_NODE_ITEMS];
	unsigned cnt = 0;
	size_t vbytes = 0;
	int ret;

	for (size_t i = 0; i < n; i++) {
		size_t need = laxfs_node_used(cnt + 1, vbytes + items[i].vlen);

		if (laxfs_node_used(1, items[i].vlen) > LAXFS_NODE_SIZE)
			return LAXFS_ENOSPC;
		if (cnt && (need > LAXFS_NODE_SIZE || cnt == MAX_NODE_ITEMS)) {
			ret = flush(b, 0, keys, vals, vlens, cnt, out);
			if (ret)
				return ret;
			cnt = 0;
			vbytes = 0;
		}
		keys[cnt] = items[i].key;
		vals[cnt] = items[i].val;
		vlens[cnt] = items[i].vlen;
		vbytes += items[i].vlen;
		cnt++;
	}
	if (cnt || n == 0)
		return flush(b, 0, keys, vals, vlens, cnt, out);
	return LAXFS_OK;
}

static int build_level(const struct laxfs_builder *b, int level,
		       const struct vec *below, struct vec *out)
{
	struct laxfs_key keys[MAX_NODE_ITEMS];
	uint8_t child[MAX_NODE_ITEMS][LAXFS_CHILD_VAL_SIZE];
	const uint8_t *vals[MAX_NODE_ITEMS];
	uint16_t vlens[MAX_NODE_ITEMS];
	unsigned cnt = 0;
	int ret;

	for (size_t i = 0; i < below->n; i++) {
		size_t need = laxfs_node_used(cnt + 1, (cnt + 1) * LAXFS_CHILD_VAL_SIZE);

		if (cnt && (need > LAXFS_NODE_SIZE || cnt == MAX_NODE_ITEMS)) {
			ret = flush(b, level, keys, vals, vlens, cnt, out);
			if (ret)
				return ret;
			cnt = 0;
		}
		for (int k = 0; k < LAXFS_CHILD_VAL_SIZE; k++)
			child[cnt][k] = (uint8_t)(below->e[i].addr >> (8 * k));
		keys[cnt] = below->e[i].key;
		vals[cnt] = child[cnt];
		vlens[cnt] = LAXFS_CHILD_VAL_SIZE;
		cnt++;
	}
	if (cnt)
		return flush(b, level, keys, vals, vlens, cnt, out);
	return LAXFS_OK;
}

int laxfs_tree_build(const struct laxfs_builder *b,
		     const struct laxfs_item_in *items, size_t n, uint64_t *root)
{
	struct vec cur = { NULL, 0, 0 };
	int ret, level = 0;

	if (!b || !root || (n && !items))
		return LAXFS_EINVAL;

	ret = build_leaves(b, items, n, &cur);
	while (ret == LAXFS_OK && cur.n > 1) {
		struct vec next = { NULL, 0, 0 };

		level++;
		if (level >= LAXFS_MAX_DEPTH) {
			ret = LAXFS_ENOSPC;
			break;
		}
		ret = build_level(b, level, &cur, &next);
		free(cur.e);
		cur = next;
	}
	if (ret == LAXFS_OK)
		*root = cur.e[0].addr;
	free(cur.e);
	return ret;
}
