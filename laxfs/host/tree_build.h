/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * tree_build.h - build a read-only tree from sorted items. Host tools and
 * tests only; the kernel never writes trees.
 */
#ifndef LAXFS_HOST_TREE_BUILD_H
#define LAXFS_HOST_TREE_BUILD_H

#include <stddef.h>
#include <stdint.h>
#include <laxfs/tree.h>

struct laxfs_item_in {
	struct laxfs_key key;
	const uint8_t *val;
	uint16_t vlen;
};

/*
 * Where nodes go. alloc returns the address of len fresh bytes (0 when out
 * of space); write stores a node at addr. The builder never reads back.
 */
struct laxfs_builder {
	void *ctx;
	uint64_t (*alloc)(void *ctx, size_t len);
	int (*write)(void *ctx, uint64_t addr, const void *buf, size_t len);
	uint64_t tree_id;
	uint64_t generation;
	uint8_t fsid[LAXFS_FSID_LEN];
};

/*
 * Build a tree from n items sorted by key, with no duplicate keys. n may be
 * zero, which gives an empty leaf. On success *root is the root address.
 */
int laxfs_tree_build(const struct laxfs_builder *b,
		     const struct laxfs_item_in *items, size_t n, uint64_t *root);

#endif
